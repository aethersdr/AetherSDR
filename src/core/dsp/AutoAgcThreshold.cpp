#include "core/dsp/AutoAgcThreshold.h"

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

// Of the last seconds, this share is taken to be between words. Low, because a
// talker leaves few gaps; not the minimum, which one dropout would set.
constexpr double kQuietShare = 0.10;
constexpr float kSilence = 1.0e-7f;  // -140 dBFS
constexpr int kRecoverPieces = 5;    // after transmitting
// Slow, so that the gain never seems to move. Slower up than down: what raises
// the quietest moments is often a station that doesn't pause.
constexpr double kUpDbPerSec = 0.5;
constexpr double kDownDbPerSec = 2.0;
// Until the first seconds are full: they may have begun in the middle of a word.
constexpr double kStartingDownDbPerSec = 40.0;

}  // namespace

void AutoAgcThreshold::setMarginDb(double db)
{
    if (!std::isfinite(db)) {
        return;
    }
    db = std::clamp(db, 0.0, 30.0);
    if (m_thresholdDb) {
        *m_thresholdDb += db - m_marginDb;  // the operator hears it at once
    }
    m_marginDb = db;
}

void AutoAgcThreshold::setHolding(bool holding)
{
    if (m_holding == holding) {
        return;
    }
    if (!holding) {
        m_skip = kRecoverPieces;
    }
    m_holding = holding;
    m_frames = 0;
    m_peak = 0.0f;
}

void AutoAgcThreshold::restart(std::optional<double> startDb)
{
    m_count = m_next = m_frames = m_skip = 0;
    m_peak = 0.0f;
    m_noiseDb.reset();
    m_thresholdDb = startDb && std::isfinite(*startDb) ? startDb : std::nullopt;
}

void AutoAgcThreshold::shift(double db)
{
    if (!std::isfinite(db)) {
        return;
    }
    for (float& level : m_levels) {
        level += static_cast<float>(db);
    }
    if (m_noiseDb) { *m_noiseDb += db; }
    if (m_thresholdDb) { *m_thresholdDb += db; }
}

void AutoAgcThreshold::feed(const float* stereo, int frames, int sampleRate)
{
    if (m_holding || !stereo || sampleRate <= 0) {
        return;
    }
    if (sampleRate != m_rate) {
        m_rate = sampleRate;
        m_frames = 0;
        m_peak = 0.0f;
    }
    const int piece = std::max(1, static_cast<int>(sampleRate * kPieceSec));
    for (int i = 0; i < frames; ++i) {
        const float level = std::max(std::abs(stereo[2 * i]), std::abs(stereo[2 * i + 1]));
        if (std::isfinite(level)) {
            m_peak = std::max(m_peak, level);
        }
        if (++m_frames >= piece) {
            endPiece();
            m_frames = 0;
            m_peak = 0.0f;
        }
    }
}

void AutoAgcThreshold::endPiece()
{
    if (m_skip > 0) {
        --m_skip;
        return;
    }
    if (m_peak < kSilence) {
        return;
    }
    m_levels[static_cast<std::size_t>(m_next)] = 20.0f * std::log10(m_peak);
    m_next = (m_next + 1) % kPieces;
    m_count = std::min(m_count + 1, kPieces);
    if (m_count < kLeastPieces) {
        return;
    }
    std::array<float, kPieces> sorted = m_levels;
    const auto end = sorted.begin() + m_count;
    const auto quiet = sorted.begin() + static_cast<int>(m_count * kQuietShare);
    std::nth_element(sorted.begin(), quiet, end);
    m_noiseDb = *quiet;

    const double wanted = *m_noiseDb + m_marginDb;
    const double down = m_count < kPieces ? kStartingDownDbPerSec : kDownDbPerSec;
    m_thresholdDb = m_thresholdDb
        ? *m_thresholdDb + std::clamp(wanted - *m_thresholdDb, -down * kPieceSec,
                                      kUpDbPerSec * kPieceSec)
        : wanted;
}

}  // namespace AetherSDR
