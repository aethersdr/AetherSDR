#include "DssRenderer.h"

#include <QPainter>
#include <QPolygonF>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace {

// CPU-only tunables. The perspective geometry (back-width / depth-span /
// front-ridge / haze) lives in DssRenderer.h as shared constants so the GPU
// mesh uses the same values; these are extra CPU-render touches the GPU frag
// doesn't replicate (depth dimming floor, smoothing, slope shading).
constexpr double kMinDim        = 0.50;  // depth dimming never falls below this
constexpr float  kTemporalAlpha = 0.60f; // temporal IIR: fraction of the new row
constexpr double kSlopeGain     = 0.55;  // slope shading strength
constexpr double kShadeLo       = 0.68;
constexpr double kShadeHi       = 1.32;
// The invariant dss_mesh.vert's Nearest height sampler depends on: at the widest
// span the on-screen mesh columns must still number at least one per texel.
static_assert(DssRenderer::meshColumns(DssRenderer::kCols)
              >= DssRenderer::kCols * DssRenderer::kMaxRowSpanFactor);
static_assert(DssRenderer::meshColumns(DssRenderer::kDetailCols)
              >= DssRenderer::kDetailCols * DssRenderer::kMaxRowSpanFactor);

using CoverageRow = std::array<quint8, DssRenderer::kMaxCols>;

struct ReprojectedRow {
    std::array<float, DssRenderer::kMaxCols> values;
    CoverageRow coverage;
};

inline int chan(double v) { return static_cast<int>(std::clamp(v, 0.0, 255.0)); }

inline float median3(float a, float b, float c)
{
    return std::max(std::min(a, b), std::min(std::max(a, b), c));
}

inline QColor scaled(const QColor& c, double f)
{
    f = std::max(0.0, f);
    return QColor(chan(c.red() * f), chan(c.green() * f), chan(c.blue() * f));
}

// Linear blend c -> t by f in [0,1].
inline QColor lerpColor(const QColor& c, const QColor& t, double f)
{
    f = std::clamp(f, 0.0, 1.0);
    return QColor(chan(c.red()   + (t.red()   - c.red())   * f),
                  chan(c.green() + (t.green() - c.green()) * f),
                  chan(c.blue()  + (t.blue()  - c.blue())  * f));
}

bool frequencyFramesMatch(double firstCenterMhz, double firstBandwidthMhz,
                          double secondCenterMhz, double secondBandwidthMhz)
{
    const auto nearlyEqual = [](double first, double second) {
        const double scale =
            std::max({1.0, std::abs(first), std::abs(second)});
        return std::abs(first - second) <= scale * 1.0e-9;
    };
    return nearlyEqual(firstCenterMhz, secondCenterMhz)
        && nearlyEqual(firstBandwidthMhz, secondBandwidthMhz);
}

float rowSample(const std::array<float, DssRenderer::kMaxCols>& row,
                const CoverageRow* coverage, int cols,
                double srcLeft, double srcRight, double srcCenter,
                float fallback, bool& sampledCoverage)
{
    sampledCoverage = false;
    if (srcRight <= 0.0 || srcLeft >= cols) {
        return fallback;
    }

    const double clampedLeft =
        std::clamp(srcLeft, 0.0, static_cast<double>(cols));
    const double clampedRight =
        std::clamp(srcRight, 0.0, static_cast<double>(cols));
    if (clampedRight <= clampedLeft) {
        return fallback;
    }

    if (clampedRight - clampedLeft <= 1.0) {
        const double clampedCenter =
            std::clamp(srcCenter, 0.0, static_cast<double>(cols - 1));
        const int left = std::clamp(static_cast<int>(std::floor(clampedCenter)),
                                    0, cols - 1);
        const int right = std::min(left + 1, cols - 1);
        const float frac = static_cast<float>(clampedCenter - left);
        double weightedSum = 0.0;
        double totalWeight = 0.0;
        const auto add = [&](int index, double weight) {
            if (weight <= 0.0
                || (coverage != nullptr && (*coverage)[index] == 0)
                || !std::isfinite(row[index])) {
                return;
            }
            weightedSum += row[index] * weight;
            totalWeight += weight;
        };
        add(left, 1.0 - frac);
        add(right, frac);
        sampledCoverage = totalWeight > 0.0;
        return sampledCoverage
            ? static_cast<float>(weightedSum / totalWeight)
            : fallback;
    }

    const int first = std::clamp(static_cast<int>(std::floor(clampedLeft)),
                                 0, cols - 1);
    const int last = std::clamp(static_cast<int>(std::ceil(clampedRight)) - 1,
                                0, cols - 1);
    double weightedSum = 0.0;
    double totalWeight = 0.0;
    for (int i = first; i <= last; ++i) {
        if ((coverage != nullptr && (*coverage)[i] == 0)
            || !std::isfinite(row[i])) {
            continue;
        }
        const double binLeft = static_cast<double>(i);
        const double binRight = binLeft + 1.0;
        const double weight =
            std::max(0.0, std::min(clampedRight, binRight)
                - std::max(clampedLeft, binLeft));
        if (weight <= 0.0) {
            continue;
        }
        weightedSum += row[i] * weight;
        totalWeight += weight;
    }
    sampledCoverage = totalWeight > 0.0;
    return sampledCoverage
        ? static_cast<float>(weightedSum / totalWeight)
        : fallback;
}

ReprojectedRow reprojectRow(
    const std::array<float, DssRenderer::kMaxCols>& row,
    const CoverageRow* sourceCoverage,
    int cols,
    double oldCenterMhz,
    double oldBandwidthMhz,
    double newCenterMhz,
    double newBandwidthMhz,
    float fallback)
{
    ReprojectedRow remapped;
    remapped.values.fill(fallback);
    remapped.coverage.fill(0);
    if (oldBandwidthMhz <= 0.0 || newBandwidthMhz <= 0.0) {
        return remapped;
    }

    const double oldStartMhz = oldCenterMhz - oldBandwidthMhz * 0.5;
    const double oldEndMhz = oldCenterMhz + oldBandwidthMhz * 0.5;
    const double newStartMhz = newCenterMhz - newBandwidthMhz * 0.5;
    const double srcWidthBins = newBandwidthMhz / oldBandwidthMhz;
    for (int dst = 0; dst < cols; ++dst) {
        const double dstFrac =
            (static_cast<double>(dst) + 0.5) / cols;
        const double freqMhz = newStartMhz + dstFrac * newBandwidthMhz;
        if (freqMhz < oldStartMhz || freqMhz > oldEndMhz) {
            continue;
        }

        const double srcCenter =
            ((freqMhz - oldStartMhz) / oldBandwidthMhz)
                * cols - 0.5;
        if (srcCenter < -0.5
            || srcCenter > static_cast<double>(cols) - 0.5) {
            continue;
        }
        bool sampledCoverage = false;
        remapped.values[dst] = rowSample(
            row,
            sourceCoverage,
            cols,
            srcCenter - srcWidthBins * 0.5,
            srcCenter + srcWidthBins * 0.5,
            srcCenter,
            fallback,
            sampledCoverage);
        remapped.coverage[dst] = sampledCoverage ? quint8(1) : quint8(0);
    }
    return remapped;
}

std::array<float, DssRenderer::kMaxCols> resampledRawRow(
    const QVector<float>& binsDbm,
    float fallback, int cols, bool keepDetail)
{
    std::array<float, DssRenderer::kMaxCols> row;
    const int n = binsDbm.size();
    if (n <= 0) {
        row.fill(fallback);
        return row;
    }

    if (n == cols) {
        for (int c = 0; c < cols; ++c) {
            row[c] = std::isfinite(binsDbm[c]) ? binsDbm[c] : fallback;
        }
    } else if (keepDetail) {
        const auto level = [&](int i) {
            return std::isfinite(binsDbm[i]) ? binsDbm[i] : fallback;
        };
        if (n > cols) {
            // Each bin counts in one column, so a signal is not widened.
            row.fill(fallback);
            int previousColumn = -1;
            for (int i = 0; i < n; ++i) {
                const int c = static_cast<int>(static_cast<qint64>(i) * cols / n);
                row[c] = c == previousColumn ? std::max(row[c], level(i)) : level(i);
                previousColumn = c;
            }
        } else {
            // Fewer bins than columns: join them with straight lines instead
            // of repeating them, and keep every bin's exact level.
            const double step = static_cast<double>(n) / cols;
            for (int c = 0; c < cols; ++c) {
                const double at = std::clamp((c + 0.5) * step - 0.5, 0.0, n - 1.0);
                const int left = static_cast<int>(at);
                const int right = std::min(left + 1, n - 1);
                const float t = static_cast<float>(at - left);
                row[c] = level(left) + t * (level(right) - level(left));
            }
            for (int i = 0; i < n; ++i) {
                row[std::min(static_cast<int>((i + 0.5) / step), cols - 1)] = level(i);
            }
        }
    } else {
        const double step = static_cast<double>(n) / cols;
        for (int c = 0; c < cols; ++c) {
            int i0 = static_cast<int>(std::floor(c * step));
            int i1 = static_cast<int>(std::ceil((c + 1) * step));
            i0 = std::clamp(i0, 0, n - 1);
            i1 = std::clamp(i1, i0 + 1, n);
            float mx = std::isfinite(binsDbm[i0]) ? binsDbm[i0] : fallback;
            for (int i = i0 + 1; i < i1; ++i) {
                if (std::isfinite(binsDbm[i])) {
                    mx = std::max(mx, binsDbm[i]);
                }
            }
            row[c] = mx;
        }
    }

    return row;
}

std::array<float, DssRenderer::kMaxCols> smoothDssRow(
    const std::array<float, DssRenderer::kMaxCols>& raw,
    std::array<float, DssRenderer::kMaxCols>& rawPrev1,
    std::array<float, DssRenderer::kMaxCols>& rawPrev2,
    int& rawHistCount, int cols, bool keepDetail,
    const std::array<float, DssRenderer::kMaxCols>* previousSmoothed)
{
    std::array<float, DssRenderer::kMaxCols> row = raw;
    if (rawHistCount >= 2) {
        for (int c = 0; c < cols; ++c) {
            row[c] = median3(raw[c], rawPrev1[c], rawPrev2[c]);
        }
    }

    rawPrev2 = rawPrev1;
    rawPrev1 = raw;
    rawHistCount = std::min(rawHistCount + 1, 2);

    std::array<float, DssRenderer::kMaxCols> smoothed = row;
    for (int c = 0; c < cols && !keepDetail; ++c) {
        const float a = row[std::max(0, c - 1)];
        const float b = row[c];
        const float d = row[std::min(cols - 1, c + 1)];
        smoothed[c] = 0.25f * a + 0.5f * b + 0.25f * d;
    }
    if (previousSmoothed != nullptr) {
        for (int c = 0; c < cols; ++c) {
            smoothed[c] = kTemporalAlpha * smoothed[c]
                + (1.0f - kTemporalAlpha) * (*previousSmoothed)[c];
        }
    }
    return smoothed;
}

} // namespace

int DssRenderer::historyChunkCount(int capacityRows)
{
    return capacityRows > 0
        ? (capacityRows + kHistoryChunkRows - 1) / kHistoryChunkRows
        : 0;
}

int DssRenderer::historyChunkRowCount(int chunkIndex) const
{
    const int startRow = chunkIndex * kHistoryChunkRows;
    return std::clamp(m_historyCapacityRows - startRow, 0, kHistoryChunkRows);
}

DssRenderer::LiveStorage& DssRenderer::ensureLive()
{
    LiveStorage& live = m_live.ensure();
    if (live.rows.size() != static_cast<size_t>(m_rows)) {
        live.forEachRing([this](auto& ring) { ring.resize(m_rows); });
    }
    return live;
}

DssRenderer::HistorySmoothingState& DssRenderer::ensureHistorySmoothing()
{
    return m_historySmoothing.ensure();
}

const float* DssRenderer::rowDataRing(int ringIndex) const
{
    static const std::array<float, kMaxCols> kEmptyRow = [] {
        std::array<float, kMaxCols> r;
        r.fill(-200.0f);
        return r;
    }();
    return m_live ? m_live->rows[ringIndex].data() : kEmptyRow.data();
}

const quint8* DssRenderer::rowCoverageRing(int ringIndex) const
{
    static const std::array<quint8, kMaxCols> kEmptyCoverage{};
    return m_live ? m_live->rowCoverage[ringIndex].data() : kEmptyCoverage.data();
}

const float* DssRenderer::rowSupplementalDataRing(int ringIndex) const
{
    static const std::array<float, kMaxCols> kEmptyRow = [] {
        std::array<float, kMaxCols> r;
        r.fill(-200.0f);
        return r;
    }();
    return m_live ? m_live->rowSupplemental[ringIndex].data() : kEmptyRow.data();
}

const quint8* DssRenderer::rowSupplementalCoverageRing(int ringIndex) const
{
    static const std::array<quint8, kMaxCols> kEmptyCoverage{};
    return m_live
        ? m_live->rowSupplementalCoverage[ringIndex].data()
        : kEmptyCoverage.data();
}

void DssRenderer::resetInputSmoothing()
{
    m_rawHistCount = 0;
    m_supplementalRawHistCount = 0;
    // Also break the temporal IIR blend for the next row of each path. Zeroing
    // the median-of-3 counters alone does not forget the previous *smoothed*
    // row that pushRow/appendHistoryRow blend the new row against — that row was
    // decoded under the old scale, so without this the first post-reset row is
    // contaminated by it.
    m_skipLiveTemporalBlendOnce = true;
    m_skipSupplementalTemporalBlendOnce = true;
    m_skipHistoryTemporalBlendOnce = true;
    resetHistorySmoothing();
}

void DssRenderer::clear()
{
    m_head  = 0;
    m_count = 0;
    m_live.reset();
    m_cache = QImage();
    m_cacheSize = QSize();
    m_cacheScaleStrip = -1;
    m_dirty = true;
    m_historyWriteRow = 0;
    m_historyRowCount = 0;
    resetInputSmoothing();
}

quint64 DssRenderer::fixedStorageBytes() const
{
    quint64 bytes = 0;
    if (m_live) {
        bytes += sizeof(LiveStorage);
        m_live->forEachRing([&bytes](const auto& ring) {
            bytes += static_cast<quint64>(ring.capacity()) * sizeof(ring[0]);
        });
    }
    if (m_historySmoothing) {
        bytes += sizeof(HistorySmoothingState);
    }
    return bytes;
}

quint64 DssRenderer::historyStorageBytes() const
{
    quint64 bytes = 0;
    const auto addChunks = [&bytes](const QVector<HistoryChunk>& chunks) {
        for (const HistoryChunk& chunk : chunks) {
            bytes += static_cast<quint64>(chunk.rows.capacity()) * sizeof(qfloat16)
                + static_cast<quint64>(chunk.centerMhz.capacity()) * sizeof(double)
                + static_cast<quint64>(chunk.bandwidthMhz.capacity()) * sizeof(double);
        }
    };
    addChunks(m_historyChunks);
    addChunks(m_historySupplementalChunks);
    return bytes;
}

quint64 DssRenderer::cacheStorageBytes() const
{
    return m_cache.isNull() ? 0 : static_cast<quint64>(m_cache.sizeInBytes());
}

quint64 DssRenderer::allocatedBytes() const
{
    return fixedStorageBytes() + historyStorageBytes() + cacheStorageBytes();
}

const std::array<float, DssRenderer::kMaxCols>&
DssRenderer::rowAt(int age) const
{
    static const std::array<float, kMaxCols> kEmptyRow = [] {
        std::array<float, kMaxCols> r;
        r.fill(-200.0f);
        return r;
    }();
    if (!m_live) {
        return kEmptyRow;
    }
    const int idx = (m_head + age) % m_rows;
    return m_live->rows[idx];
}

double DssRenderer::newestSupplementalBandwidthMhz(
    double targetBandwidthMhz) const
{
    if (!std::isfinite(targetBandwidthMhz) || targetBandwidthMhz <= 0.0) {
        return 0.0;
    }
    const int rows = visibleRowCount();
    for (int age = 0; age < rows; ++age) {
        const double candidate = rowSupplementalBandwidthMhzAtAge(age);
        if (std::isfinite(candidate) && candidate > targetBandwidthMhz) {
            return candidate;
        }
    }
    return 0.0;
}

DssRenderer::RowStats DssRenderer::rowStats(int age, float epsilonDb) const
{
    RowStats stats;
    if (age < 0 || age >= m_count) {
        return stats;
    }

    const auto& row = rowAt(age);
    stats.minDbm = std::numeric_limits<float>::infinity();
    stats.maxDbm = -std::numeric_limits<float>::infinity();
    for (int c = 0; c < m_cols; ++c) {
        const float value = row[c];
        if (!std::isfinite(value)) {
            continue;
        }
        stats.minDbm = std::min(stats.minDbm, value);
        stats.maxDbm = std::max(stats.maxDbm, value);
        ++stats.finiteBins;
    }
    if (stats.finiteBins == 0) {
        stats.minDbm = 0.0f;
        stats.maxDbm = 0.0f;
        return stats;
    }

    epsilonDb = std::max(0.0f, epsilonDb);
    int currentRun = 0;
    float previous = 0.0f;
    bool havePrevious = false;
    for (int c = 0; c < m_cols; ++c) {
        const float value = row[c];
        if (!std::isfinite(value)) {
            currentRun = 0;
            havePrevious = false;
            continue;
        }
        if (std::abs(value - stats.minDbm) <= epsilonDb) {
            ++stats.minValueBins;
        }
        if (havePrevious && std::abs(value - previous) <= epsilonDb) {
            ++currentRun;
        } else {
            currentRun = 1;
        }
        stats.longestFlatRunBins =
            std::max(stats.longestFlatRunBins, currentRun);
        previous = value;
        havePrevious = true;
    }
    return stats;
}

void DssRenderer::pushRow(const QVector<float>& binsDbm,
                          double centerMhz,
                          double bandwidthMhz)
{
    pushRowWithSupplemental(
        binsDbm, centerMhz, bandwidthMhz,
        QVector<float>{}, 0.0, 0.0);
}

void DssRenderer::pushRowWithSupplemental(
    const QVector<float>& binsDbm,
    double centerMhz,
    double bandwidthMhz,
    const QVector<float>& supplementalBinsDbm,
    double supplementalCenterMhz,
    double supplementalBandwidthMhz, bool preserveInput)
{
    LiveStorage& live = ensureLive();
    const std::array<float, kMaxCols> raw = resampledRawRow(
        binsDbm, -200.0f, m_cols, m_smoothSurface);
    const bool sameFrameAsPrevious =
        m_count > 0
        && frequencyFramesMatch(
            live.rowCenterMhz[m_head], live.rowBandwidthMhz[m_head],
            centerMhz, bandwidthMhz);
    if (m_count > 0 && !sameFrameAsPrevious) {
        // Adjacent bin indices no longer represent the same frequencies.
        // Blending them would smear a signal in the direction of the pan.
        m_rawHistCount = 0;
    }
    const std::array<float, kMaxCols>* previous =
        (sameFrameAsPrevious && !m_skipLiveTemporalBlendOnce)
            ? &live.rows[m_head]
            : nullptr;
    m_skipLiveTemporalBlendOnce = false;
    const std::array<float, kMaxCols> nr = preserveInput ? raw
        : smoothDssRow(raw, live.rawPrev1, live.rawPrev2, m_rawHistCount,
                       m_cols, m_smoothSurface, previous);
    if (preserveInput) {
        m_rawHistCount = 0;
        m_skipLiveTemporalBlendOnce = true;
    }

    m_head = (m_head - 1 + m_rows) % m_rows;
    live.rows[m_head] = nr;
    live.rowCoverage[m_head].fill(1);
    live.rowCenterMhz[m_head] = centerMhz;
    live.rowBandwidthMhz[m_head] = bandwidthMhz;
    const bool supplementalValid =
        !supplementalBinsDbm.isEmpty()
        && std::isfinite(supplementalCenterMhz)
        && std::isfinite(supplementalBandwidthMhz)
        && supplementalCenterMhz > 0.0
        && supplementalBandwidthMhz > 0.0;
    if (supplementalValid) {
        const std::array<float, kMaxCols> supplementalRaw =
            resampledRawRow(
                supplementalBinsDbm, -200.0f, m_cols, m_smoothSurface);
        const int previousRing = (m_head + 1) % m_rows;
        const bool sameSupplementalFrameAsPrevious =
            m_count > 0
            && frequencyFramesMatch(
                live.rowSupplementalCenterMhz[previousRing],
                live.rowSupplementalBandwidthMhz[previousRing],
                supplementalCenterMhz, supplementalBandwidthMhz);
        if (m_count > 0 && !sameSupplementalFrameAsPrevious) {
            m_supplementalRawHistCount = 0;
        }
        const std::array<float, kMaxCols>* supplementalPrevious =
            (sameSupplementalFrameAsPrevious
             && !m_skipSupplementalTemporalBlendOnce)
                ? &live.rowSupplemental[previousRing]
                : nullptr;
        m_skipSupplementalTemporalBlendOnce = false;
        live.rowSupplemental[m_head] = preserveInput ? supplementalRaw : smoothDssRow(
            supplementalRaw,
            live.supplementalRawPrev1,
            live.supplementalRawPrev2,
            m_supplementalRawHistCount, m_cols, m_smoothSurface,
            supplementalPrevious);
        if (preserveInput) {
            m_supplementalRawHistCount = 0;
            m_skipSupplementalTemporalBlendOnce = true;
        }
        live.rowSupplementalCoverage[m_head].fill(1);
        live.rowSupplementalCenterMhz[m_head] = supplementalCenterMhz;
        live.rowSupplementalBandwidthMhz[m_head] =
            supplementalBandwidthMhz;
    } else {
        live.rowSupplemental[m_head].fill(-200.0f);
        live.rowSupplementalCoverage[m_head].fill(0);
        live.rowSupplementalCenterMhz[m_head] = 0.0;
        live.rowSupplementalBandwidthMhz[m_head] = 0.0;
        m_supplementalRawHistCount = 0;
    }
    live.preserveSupplementalFrame[m_head] = preserveInput && supplementalValid;
    m_count = std::min(m_count + 1, m_rows);
    m_dirty = true;
    ++m_rowGeneration;
}

void DssRenderer::setHistoryCapacityRows(int rows)
{
    rows = std::max(0, rows);
    if (rows == m_historyCapacityRows && historyStorageMatchesCapacity()) {
        return;
    }

    m_historyCapacityRows = rows;
    const int chunkCount = historyChunkCount(rows);
    m_historyChunks = QVector<HistoryChunk>(chunkCount);
    QVector<HistoryChunk>().swap(m_historySupplementalChunks);
    m_historyWriteRow = 0;
    m_historyRowCount = 0;
    if (rows == 0) {
        m_historySmoothing.reset();
    }
    resetHistorySmoothing();
}

bool DssRenderer::historyStorageMatchesCapacity() const
{
    const int expectedChunks = historyChunkCount(m_historyCapacityRows);
    return m_historyChunks.size() == expectedChunks
        && (m_historySupplementalChunks.isEmpty()
            || m_historySupplementalChunks.size() == expectedChunks);
}

void DssRenderer::resetHistorySmoothing()
{
    if (m_historySmoothing) {
        m_historySmoothing->rawPrev1 = {};
        m_historySmoothing->rawPrev2 = {};
    }
    m_historyRawHistCount = 0;
}

void DssRenderer::appendHistoryRow(const QVector<float>& binsDbm,
                                   double centerMhz, double bandwidthMhz,
                                   float fallbackDbm,
                                   const QVector<float>& supplementalBinsDbm,
                                   double supplementalCenterMhz,
                                   double supplementalBandwidthMhz,
                                   bool preserveInput)
{
    if (m_historyCapacityRows <= 0) {
        return;
    }
    if (!historyStorageMatchesCapacity()) {
        setHistoryCapacityRows(m_historyCapacityRows);
    }

    const std::array<float, kMaxCols> raw = resampledRawRow(
        binsDbm, fallbackDbm, m_cols, m_smoothSurface);
    std::array<float, kMaxCols> previousRow;
    const std::array<float, kMaxCols>* previous = nullptr;
    if (m_historyRowCount > 0 && !m_skipHistoryTemporalBlendOnce) {
        const int prevChunkIdx = m_historyWriteRow / kHistoryChunkRows;
        const int prevRowInChunk = m_historyWriteRow % kHistoryChunkRows;
        const HistoryChunk& prevChunk = m_historyChunks[prevChunkIdx];
        if (prevChunk.isAllocated()) {
            const double previousCenterMhz = prevChunk.centerMhz.value(prevRowInChunk, 0.0);
            const double previousBandwidthMhz = prevChunk.bandwidthMhz.value(prevRowInChunk, 0.0);
            if (frequencyFramesMatch(
                    previousCenterMhz, previousBandwidthMhz,
                    centerMhz, bandwidthMhz)) {
                const qfloat16* src =
                    prevChunk.rows.constData() + prevRowInChunk * m_cols;
                for (int c = 0; c < m_cols; ++c) {
                    previousRow[c] = static_cast<float>(src[c]);
                }
                previous = &previousRow;
            } else {
                // Adjacent bin indices represent different frequencies across a
                // zoom or band change. Blending them creates a synthetic low row at
                // the frame boundary that later appears to rise from the floor.
                resetHistorySmoothing();
            }
        }
    }
    m_skipHistoryTemporalBlendOnce = false;
    std::array<float, kMaxCols> row;
    if (preserveInput) {
        row = raw;
        resetHistorySmoothing();
        m_skipHistoryTemporalBlendOnce = true;
    } else {
        HistorySmoothingState& smooth = ensureHistorySmoothing();
        row = smoothDssRow(raw, smooth.rawPrev1, smooth.rawPrev2,
                           m_historyRawHistCount, m_cols, m_smoothSurface, previous);
    }
    m_historyWriteRow =
        (m_historyWriteRow - 1 + m_historyCapacityRows) % m_historyCapacityRows;
    const int chunkIdx = m_historyWriteRow / kHistoryChunkRows;
    const int rowInChunk = m_historyWriteRow % kHistoryChunkRows;
    HistoryChunk& chunk = m_historyChunks[chunkIdx];
    if (!chunk.isAllocated()) {
        const int rowsInChunk = historyChunkRowCount(chunkIdx);
        chunk.rows = QVector<qfloat16>(rowsInChunk * m_cols);
        chunk.centerMhz = QVector<double>(rowsInChunk, 0.0);
        chunk.bandwidthMhz = QVector<double>(rowsInChunk, 0.0);
    }
    qfloat16* dst = chunk.rows.data() + rowInChunk * m_cols;
    for (int c = 0; c < m_cols; ++c) {
        dst[c] = qfloat16(row[c]);
    }
    chunk.centerMhz[rowInChunk] = centerMhz;
    chunk.bandwidthMhz[rowInChunk] = bandwidthMhz;
    const bool haveSupplemental = !supplementalBinsDbm.isEmpty()
        && std::isfinite(supplementalCenterMhz) && supplementalCenterMhz > 0
        && std::isfinite(supplementalBandwidthMhz) && supplementalBandwidthMhz > 0;
    if (haveSupplemental) {
        if (m_historySupplementalChunks.isEmpty()) {
            m_historySupplementalChunks = QVector<HistoryChunk>(m_historyChunks.size());
        }
        HistoryChunk& suppChunk = m_historySupplementalChunks[chunkIdx];
        if (!suppChunk.isAllocated()) {
            const int rowsInChunk = historyChunkRowCount(chunkIdx);
            suppChunk.rows = QVector<qfloat16>(rowsInChunk * m_cols);
            suppChunk.centerMhz = QVector<double>(rowsInChunk, 0.0);
            suppChunk.bandwidthMhz = QVector<double>(rowsInChunk, 0.0);
        }
        const std::array<float, kMaxCols> supplemental = resampledRawRow(
            supplementalBinsDbm, fallbackDbm, m_cols, m_smoothSurface);
        qfloat16* supplementalDst = suppChunk.rows.data() + rowInChunk * m_cols;
        for (int c = 0; c < m_cols; ++c) {
            supplementalDst[c] = qfloat16(supplemental[c]);
        }
        suppChunk.centerMhz[rowInChunk] = supplementalCenterMhz;
        suppChunk.bandwidthMhz[rowInChunk] = supplementalBandwidthMhz;
    } else if (chunkIdx < m_historySupplementalChunks.size()
               && m_historySupplementalChunks[chunkIdx].isAllocated()) {
        // A recycled ring slot must not advertise an older capture's data.
        m_historySupplementalChunks[chunkIdx].centerMhz[rowInChunk] = 0.0;
        m_historySupplementalChunks[chunkIdx].bandwidthMhz[rowInChunk] = 0.0;
    }
    m_historyRowCount = std::min(m_historyRowCount + 1, m_historyCapacityRows);
}

void DssRenderer::restoreHistorySupplemental(int historyRing, int visibleRing)
{
    LiveStorage& live = ensureLive();
    const int chunkIdx = historyRing / kHistoryChunkRows;
    const int rowInChunk = historyRing % kHistoryChunkRows;
    double center = 0.0;
    double bandwidth = 0.0;
    const qfloat16* source = nullptr;
    if (chunkIdx < m_historySupplementalChunks.size()
        && m_historySupplementalChunks[chunkIdx].isAllocated()) {
        const HistoryChunk& suppChunk = m_historySupplementalChunks[chunkIdx];
        center = suppChunk.centerMhz.value(rowInChunk, 0.0);
        bandwidth = suppChunk.bandwidthMhz.value(rowInChunk, 0.0);
        if (center > 0.0 && bandwidth > 0.0) {
            source = suppChunk.rows.constData() + rowInChunk * m_cols;
        }
    }
    const bool present = (source != nullptr);
    live.preserveSupplementalFrame[visibleRing] = present;
    live.rowSupplementalCenterMhz[visibleRing] = present ? center : 0.0;
    live.rowSupplementalBandwidthMhz[visibleRing] = present ? bandwidth : 0.0;
    live.rowSupplementalCoverage[visibleRing].fill(present ? 1 : 0);
    if (present) {
        for (int c = 0; c < m_cols; ++c) {
            live.rowSupplemental[visibleRing][c] = float(source[c]);
        }
    } else {
        live.rowSupplemental[visibleRing].fill(-200.0f);
    }
}

void DssRenderer::rebuildVisibleFromHistory(int offsetRows,
                                            double centerMhz,
                                            double bandwidthMhz,
                                            float fallbackDbm)
{
    if (m_historyCapacityRows <= 0
        || m_historyRowCount <= 0
        || !historyStorageMatchesCapacity()) {
        if (m_historyCapacityRows > 0 && !historyStorageMatchesCapacity()) {
            setHistoryCapacityRows(m_historyCapacityRows);
        }
        m_head = 0;
        m_count = 0;
        m_dirty = true;
        m_rawHistCount = 0;
        ++m_rowGeneration;
        return;
    }

    LiveStorage& live = ensureLive();
    offsetRows = std::clamp(offsetRows, 0, m_historyRowCount - 1);
    const int rowsToCopy = std::min(m_rows, m_historyRowCount - offsetRows);
    m_head = 0;
    m_count = rowsToCopy;

    for (int age = 0; age < rowsToCopy; ++age) {
        const int historyAge = offsetRows + age;
        const int historyRing =
            (m_historyWriteRow + historyAge) % m_historyCapacityRows;
        const int chunkIdx = historyRing / kHistoryChunkRows;
        const int rowInChunk = historyRing % kHistoryChunkRows;
        const HistoryChunk& chunk = m_historyChunks[chunkIdx];
        std::array<float, kMaxCols> row;
        CoverageRow coverage;
        double rowCenterMhz = 0.0;
        double rowBandwidthMhz = 0.0;
        if (chunk.isAllocated()) {
            const qfloat16* src = chunk.rows.constData() + rowInChunk * m_cols;
            coverage.fill(1);
            for (int c = 0; c < m_cols; ++c) {
                row[c] = static_cast<float>(src[c]);
            }
            rowCenterMhz = chunk.centerMhz.value(rowInChunk, 0.0);
            rowBandwidthMhz = chunk.bandwidthMhz.value(rowInChunk, 0.0);
        } else {
            row.fill(fallbackDbm);
            coverage.fill(0);
        }

        if (rowCenterMhz > 0.0 && rowBandwidthMhz > 0.0
            && centerMhz > 0.0 && bandwidthMhz > 0.0
            && (rowCenterMhz != centerMhz || rowBandwidthMhz != bandwidthMhz)) {
            const ReprojectedRow remapped = reprojectRow(
                row,
                nullptr,
                m_cols,
                rowCenterMhz, rowBandwidthMhz,
                centerMhz, bandwidthMhz,
                fallbackDbm);
            row = remapped.values;
            coverage = remapped.coverage;
        }

        live.rows[age] = row;
        live.rowCoverage[age] = coverage;
        live.rowCenterMhz[age] = centerMhz;
        live.rowBandwidthMhz[age] = bandwidthMhz;
        restoreHistorySupplemental(historyRing, age);
    }

    m_dirty = true;
    m_rawHistCount = 0;
    ++m_rowGeneration;
}

void DssRenderer::reprojectFrequencyFrame(double oldCenterMhz,
                                          double oldBandwidthMhz,
                                          double newCenterMhz,
                                          double newBandwidthMhz,
                                          float fallbackDbm,
                                          bool refreshFromRetainedHistory)
{
    if (!m_live || m_count <= 0) {
        return;
    }
    LiveStorage& live = *m_live;
    // The compact visible ring is already resampled to m_cols. Reprojecting it
    // repeatedly across large zoom changes compounds that loss: zooming far
    // out can collapse a signal into one column, and zooming back in expands
    // that column into a false ridge while uncovered bins become flat floor
    // segments. Refresh each existing ring slot from its frame-stamped retained
    // source instead. This preserves the head, row count, and scroll phase, so
    // the timeline remains continuously populated throughout the zoom.
    if (refreshFromRetainedHistory
        && m_count > 0 && m_historyRowCount >= m_count
        && historyStorageMatchesCapacity()) {
        for (int age = 0; age < m_count; ++age) {
            const int historyRing =
                (m_historyWriteRow + age) % m_historyCapacityRows;
            const int chunkIdx = historyRing / kHistoryChunkRows;
            const int rowInChunk = historyRing % kHistoryChunkRows;
            const HistoryChunk& chunk = m_historyChunks[chunkIdx];
            std::array<float, kMaxCols> row;
            CoverageRow coverage;
            double rowCenterMhz = 0.0;
            double rowBandwidthMhz = 0.0;
            if (chunk.isAllocated()) {
                const qfloat16* src =
                    chunk.rows.constData() + rowInChunk * m_cols;
                coverage.fill(1);
                for (int c = 0; c < m_cols; ++c) {
                    row[c] = static_cast<float>(src[c]);
                }
                rowCenterMhz = chunk.centerMhz.value(rowInChunk, 0.0);
                rowBandwidthMhz = chunk.bandwidthMhz.value(rowInChunk, 0.0);
            } else {
                row.fill(fallbackDbm);
                coverage.fill(0);
            }
            if (rowCenterMhz > 0.0 && rowBandwidthMhz > 0.0
                && newCenterMhz > 0.0 && newBandwidthMhz > 0.0
                && (rowCenterMhz != newCenterMhz
                    || rowBandwidthMhz != newBandwidthMhz)) {
                const ReprojectedRow remapped = reprojectRow(
                    row,
                    nullptr,
                    m_cols,
                    rowCenterMhz, rowBandwidthMhz,
                    newCenterMhz, newBandwidthMhz,
                    fallbackDbm);
                row = remapped.values;
                coverage = remapped.coverage;
            }

            const int visibleRing = (m_head + age) % m_rows;
            live.rows[visibleRing] = row;
            live.rowCoverage[visibleRing] = coverage;
            live.rowCenterMhz[visibleRing] = newCenterMhz;
            live.rowBandwidthMhz[visibleRing] = newBandwidthMhz;
            restoreHistorySupplemental(historyRing, visibleRing);
        }
        m_dirty = true;
        // The previous live row was just replaced from retained history.
        // Its bin coordinates are not valid temporal-filter inputs for the
        // first newly decoded target-frame row.
        resetInputSmoothing();
        ++m_rowGeneration;
        return;
    }

    if (m_count <= 0 || oldBandwidthMhz <= 0.0 || newBandwidthMhz <= 0.0) {
        return;
    }

    for (int age = 0; age < m_count; ++age) {
        const int ring = (m_head + age) % m_rows;
        const ReprojectedRow remapped = reprojectRow(
            live.rows[ring],
            &live.rowCoverage[ring],
            m_cols,
            live.preserveSupplementalFrame[ring] ? live.rowCenterMhz[ring] : oldCenterMhz,
            live.preserveSupplementalFrame[ring] ? live.rowBandwidthMhz[ring] : oldBandwidthMhz,
            newCenterMhz, newBandwidthMhz,
            fallbackDbm);
        live.rows[ring] = remapped.values;
        live.rowCoverage[ring] = remapped.coverage;
        live.rowCenterMhz[ring] = newCenterMhz;
        live.rowBandwidthMhz[ring] = newBandwidthMhz;
        if (!live.preserveSupplementalFrame[ring]) {
            live.rowSupplemental[ring].fill(-200.0f);
            live.rowSupplementalCoverage[ring].fill(0);
            live.rowSupplementalCenterMhz[ring] = 0.0;
            live.rowSupplementalBandwidthMhz[ring] = 0.0;
        }
    }
    m_dirty = true;
    // Even when retained history is unavailable, the first target-frame row
    // must stand on its own. Carrying old-frame filter inputs forward would
    // blend fallback floor into newly covered frequencies.
    resetInputSmoothing();
    ++m_rowGeneration;
}

double DssRenderer::rowCenterMhzAtAge(int age) const
{
    if (!m_live || age < 0 || age >= m_count) {
        return 0.0;
    }
    return m_live->rowCenterMhz[(m_head + age) % m_rows];
}

double DssRenderer::rowBandwidthMhzAtAge(int age) const
{
    if (!m_live || age < 0 || age >= m_count) {
        return 0.0;
    }
    return m_live->rowBandwidthMhz[(m_head + age) % m_rows];
}

double DssRenderer::rowSupplementalCenterMhzAtAge(int age) const
{
    if (!m_live || age < 0 || age >= m_count) {
        return 0.0;
    }
    return m_live->rowSupplementalCenterMhz[(m_head + age) % m_rows];
}

double DssRenderer::rowSupplementalBandwidthMhzAtAge(int age) const
{
    if (!m_live || age < 0 || age >= m_count) {
        return 0.0;
    }
    return m_live->rowSupplementalBandwidthMhz[(m_head + age) % m_rows];
}

void DssRenderer::setSmoothSurface(bool on)
{
    if (on != m_smoothSurface) {
        m_smoothSurface = on;
        m_dirty = true;
    }
}

void DssRenderer::setDepthSpan(float depthSpan)
{
    if (depthSpan != m_depthSpan) {
        m_depthSpan = depthSpan;
        m_dirty = true;
    }
}

void DssRenderer::setColumns(int columns)
{
    columns = std::clamp(columns, 2, kMaxCols);
    if (columns == m_cols) {
        return;
    }
    // Keep the rows on screen: repeat columns when growing, keep the strongest
    // when shrinking.
    const int from = std::exchange(m_cols, columns);
    const auto convert = [from, columns](auto& row) {
        const auto old = row;
        for (int c = 0; c < columns; ++c) {
            const int first = static_cast<int>(static_cast<qint64>(c) * from / columns);
            const int end = std::max(
                first + 1, static_cast<int>(static_cast<qint64>(c + 1) * from / columns));
            row[c] = *std::max_element(old.begin() + first, old.begin() + end);
        }
    };
    if (m_live) {
        for (int ring = 0; ring < m_rows; ++ring) {
            convert(m_live->rows[ring]);
            convert(m_live->rowCoverage[ring]);
            convert(m_live->rowSupplemental[ring]);
            convert(m_live->rowSupplementalCoverage[ring]);
        }
    }
    if (m_historyCapacityRows > 0) {
        // Retained rows are packed at the old width.
        const int rows = std::exchange(m_historyCapacityRows, 0);
        setHistoryCapacityRows(rows);
    }
    resetInputSmoothing();
    m_dirty = true;
    m_rowGeneration += kMaxRows;  // every row changed, not only the newest
}

void DssRenderer::setVisibleRows(int visibleRows)
{
    visibleRows = std::clamp(visibleRows, kVisibleRows, kMaxVisibleRows);
    if (visibleRows == m_visibleRows) {
        return;
    }
    m_visibleRows = visibleRows;
    m_rows = visibleRows + kTransitionRows;
    if (m_live) {
        // Newest row first, then drop the oldest or leave room for new ones.
        m_live->forEachRing([this](auto& ring) {
            std::rotate(ring.begin(), ring.begin() + m_head, ring.end());
            ring.resize(m_rows);
        });
    }
    m_head = 0;
    m_count = std::min(m_count, m_rows);
    m_dirty = true;
    m_rowGeneration += kMaxRows;  // every row moved
}

void DssRenderer::softenedRow(int age, float* out, bool supplemental) const
{
    if (!m_live || age < 0 || age >= m_count) {
        return;
    }
    // Differences well below kSoftenDb are noise and average away; larger ones
    // are signal and lose their weight. Nearly all the averaging runs along
    // time: noise differs from row to row while a weak steady signal does not.
    // Averaging across bins would flatten a one-bin signal into the floor.
    constexpr float kSoftenDb = 2.5f;
    constexpr int kOlderRows = 4;
    constexpr int kReach = 1;
    constexpr std::array<float, kOlderRows + 1> kRowWeight{
        1.0f, 1.0f, 0.95f, 0.85f, 0.75f};
    constexpr std::array<float, kReach + 1> kColWeight{1.0f, 0.15f};

    const LiveStorage& live = *m_live;
    const auto& values = supplemental ? live.rowSupplemental : live.rows;
    const auto& coverage =
        supplemental ? live.rowSupplementalCoverage : live.rowCoverage;
    const auto& centers =
        supplemental ? live.rowSupplementalCenterMhz : live.rowCenterMhz;
    const auto& bandwidths =
        supplemental ? live.rowSupplementalBandwidthMhz : live.rowBandwidthMhz;

    const int ring = (m_head + age) % m_rows;
    std::array<int, kOlderRows + 1> rings{};
    int rowsUsed = 0;
    for (int n = 0; n <= kOlderRows && age + n < m_count; ++n) {
        const int other = (m_head + age + n) % m_rows;
        // Bins of a row from another frequency frame are other frequencies.
        if (n > 0 && (centers[other] != centers[ring]
                      || bandwidths[other] != bandwidths[ring])) {
            break;
        }
        rings[rowsUsed++] = other;
    }

    // One pass over the whole row per neighbor, on padded copies: the compiler
    // can then work on many bins at once.
    const int cols = m_cols;
    static_assert(kReach == 1, "the padded copies hold one bin on each side");
    const std::array<float, kMaxCols>& own = values[ring];
    std::array<float, kMaxCols> sum{};
    std::array<float, kMaxCols> total{};
    std::array<float, kMaxCols + 2> other;
    std::array<float, kMaxCols + 2> covered;
    for (int n = 0; n < rowsUsed; ++n) {
        const auto& row = values[rings[n]];
        const auto& rowCovered = coverage[rings[n]];
        other.front() = 0.0f;
        other[cols + 1] = 0.0f;
        covered.front() = 0.0f;
        covered[cols + 1] = 0.0f;
        for (int c = 0; c < cols; ++c) {
            other[c + 1] = row[c];
            covered[c + 1] = rowCovered[c] != 0 ? 1.0f : 0.0f;
        }
        for (int shift = 0; shift <= 2 * kReach; ++shift) {
            const float weight =
                kRowWeight[n] * kColWeight[std::abs(shift - kReach)];
            for (int c = 0; c < cols; ++c) {
                const float d = other[c + shift] - own[c];
                const float r = d * (1.0f / kSoftenDb);
                const float r2 = r * r;
                const float w = weight * covered[c + shift] / (1.0f + r2 * r2);
                sum[c] += w * d;
                total[c] += w;
            }
        }
    }
    for (int c = 0; c < cols; ++c) {
        out[c] = coverage[ring][c] != 0 && total[c] > 0.0f
            ? own[c] + sum[c] / total[c] : own[c];
    }
}

const QImage& DssRenderer::image(const QSize& px, int scaleStripPx,
                                 float floorDbm, float rangeDb, float zCurve,
                                 const PaletteFn& palette,
                                 quint64 paletteToken,
                                 const QColor& bgFill)
{
    const bool changed = m_dirty
        || px != m_cacheSize
        || scaleStripPx != m_cacheScaleStrip
        || floorDbm != m_cacheFloor
        || rangeDb != m_cacheRange
        || zCurve != m_cacheZCurve
        || paletteToken != m_cachePaletteToken;

    if (changed) {
        rebuild(px, scaleStripPx, floorDbm, rangeDb, zCurve, palette, bgFill);
        ++m_generation;
        m_cacheSize         = px;
        m_cacheScaleStrip   = scaleStripPx;
        m_cacheFloor        = floorDbm;
        m_cacheRange        = rangeDb;
        m_cacheZCurve       = zCurve;
        m_cachePaletteToken = paletteToken;
        m_dirty             = false;
    }
    return m_cache;
}

void DssRenderer::rebuild(const QSize& px, int scaleStripPx, float floorDbm,
                          float rangeDb, float zCurve, const PaletteFn& palette,
                          const QColor& bgFill)
{
    const int W = px.width();
    const int Htot = px.height();
    if (W <= 0 || Htot <= 0) {
        m_cache = QImage();
        return;
    }

    if (m_cache.size() != px || m_cache.format() != QImage::Format_RGBA8888_Premultiplied) {
        m_cache = QImage(px, QImage::Format_RGBA8888_Premultiplied);
    }
    m_cache.fill(Qt::transparent);

    // Plot region is everything above the (transparent) scale strip.
    const double H = std::max(1, Htot - std::max(0, scaleStripPx));

    QPainter p(&m_cache);
    p.fillRect(QRectF(0, 0, W, H), bgFill);

    if (!m_live || m_count <= 0 || !palette || rangeDb <= 0.0f) {
        return;
    }

    const double zc            = std::max(0.05, static_cast<double>(zCurve));
    const double bottomY       = H;                       // plot floor
    const double depthSpan     = H * m_depthSpan;
    const double frontMaxRidge = H * maxRidgeFrac(m_depthSpan);
    // Match dss_mesh.vert's depth parametrization exactly (v = rr / rows), so
    // the CPU fallback and the GPU mesh place rows at the same depth.
    const double denom         = m_visibleRows;

    std::array<QPointF, kMaxCols> pts;
    std::array<QColor, kMaxCols>  cols;   // depth/slope-shaded fill colour per column

    QPolygonF poly;                    // reused (clear keeps capacity → no realloc)
    poly.reserve(4);
    QPen ridgePen;
    ridgePen.setCosmetic(true);
    ridgePen.setCapStyle(Qt::RoundCap);
    ridgePen.setJoinStyle(Qt::RoundJoin);

    // Back (oldest) → front (newest): painter's algorithm. Nearer traces are
    // wider, sit lower, and fill to the floor, so they occlude farther ones.
    for (int age = visibleRowCount() - 1; age >= 0; --age) {
        const double depthFrac    = age / denom;
        const double rowWidthFrac = 1.0 - depthFrac * (1.0 - kBackWidthFrac);
        const double inset        = W * (1.0 - rowWidthFrac) * 0.5;
        const double rowW         = W - 2.0 * inset;
        const double baselineY    = bottomY - depthFrac * depthSpan;
        const double maxRidge     = frontMaxRidge * rowWidthFrac;
        const double dim          = kMinDim + (1.0 - kMinDim) * (1.0 - depthFrac);

        std::array<float, kMaxCols> softened;
        if (m_smoothSurface) {
            softenedRow(age, softened.data());
        }
        const auto& row = m_smoothSurface ? softened : rowAt(age);
        const int ring = (m_head + age) % m_rows;
        const auto& coverage = m_live->rowCoverage[ring];
        // Pass 1: geometry — noise-floor-anchored ridge heights, with the same
        // pow(s, zCurve) floor-lift the GPU shader applies.
        for (int c = 0; c < m_cols; ++c) {
            const double x = inset + (m_cols > 1 ? double(c) / (m_cols - 1) : 0.0) * rowW;
            const float dbm = coverage[c] != 0 ? row[c] : floorDbm;
            double strength = std::clamp(
                (dbm - floorDbm) / rangeDb, 0.0f, 1.0f);
            strength = std::pow(strength, zc);
            pts[c] = QPointF(x, baselineY - strength * maxRidge);
        }
        // Pass 2: colour — palette by amplitude, hazed by depth, lit by slope.
        const double slopeScale = (maxRidge > 1.0) ? maxRidge : 1.0;
        for (int c = 0; c < m_cols; ++c) {
            const int cl = std::max(0, c - 1);
            const int cr = std::min(m_cols - 1, c + 1);
            const double slope = (pts[cl].y() - pts[cr].y()) / slopeScale; // +: rises to right
            const double shade = std::clamp(1.0 + kSlopeGain * slope, kShadeLo, kShadeHi);
            const float dbm = coverage[c] != 0 ? row[c] : floorDbm;
            QColor base = QColor(palette(dbm));
            base = lerpColor(base, bgFill, depthFrac * kHaze);
            cols[c] = scaled(base, dim * shade);
        }

        // Fill — flat per-column trapezoid to the floor. AA off so adjacent
        // columns tile without seams; the AA ridge line on top hides the
        // jagged upper edge. No per-column gradient → no per-column allocs.
        p.setRenderHint(QPainter::Antialiasing, false);
        p.setPen(Qt::NoPen);
        for (int c = 0; c < m_cols - 1; ++c) {
            poly.clear();
            poly << pts[c] << pts[c + 1]
                 << QPointF(pts[c + 1].x(), bottomY)
                 << QPointF(pts[c].x(), bottomY);
            p.setBrush(cols[c]);
            p.drawPolygon(poly);
        }

        // Ridge line — bright per-amplitude rim, AA on for a crisp crest. The
        // smooth style keeps the fill color, so it only softens the edge.
        p.setRenderHint(QPainter::Antialiasing, true);
        ridgePen.setWidthF(age == 0 && !m_smoothSurface ? 1.6 : 1.0);
        if (m_smoothSurface) {
            for (int c = 0; c < m_cols - 1; ++c) {
                ridgePen.setColor(cols[c]);
                p.setPen(ridgePen);
                p.drawLine(pts[c], pts[c + 1]);
            }
            continue;
        }
        for (int c = 0; c < m_cols - 1; ++c) {
            const float dbm = coverage[c] != 0 ? row[c] : floorDbm;
            QColor rc = QColor(palette(dbm)).lighter(165);
            rc = lerpColor(rc, bgFill, depthFrac * kHaze);
            ridgePen.setColor(scaled(rc, dim));
            p.setPen(ridgePen);
            p.drawLine(pts[c], pts[c + 1]);
        }
    }
}

QVector<bool> dssDepthVisibleSegments(const QVector<qreal>& yFrontToBack)
{
    if (yFrontToBack.size() < 2) {
        return {};
    }
    QVector<bool> visible(yFrontToBack.size() - 1, true);
    qreal silhouetteY = std::numeric_limits<qreal>::max();
    for (qsizetype i = 1; i < yFrontToBack.size(); ++i) {
        visible[i - 1] = yFrontToBack.at(i - 1) <= silhouetteY + 0.5
            || yFrontToBack.at(i) <= silhouetteY + 0.5;
        silhouetteY = std::min(silhouetteY, yFrontToBack.at(i - 1));
    }
    return visible;
}
