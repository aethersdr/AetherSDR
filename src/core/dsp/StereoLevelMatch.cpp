#include "StereoLevelMatch.h"

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {
float factor(double db) { return static_cast<float>(std::pow(10.0, db / 20.0)); }
}  // namespace

void StereoLevelMatch::setEnabled(bool on)
{
    if (on == m_enabled) { return; }
    m_enabled = on;
    m_wantedDb = on ? m_nowDb : 0.0;
    restart();
}

bool StereoLevelMatch::process(float* stereo, int frames, int sampleRate, bool transmitting)
{
    if (!isNeeded() || frames <= 0 || sampleRate <= 0) { return false; }
    const double seconds = static_cast<double>(frames) / sampleRate;
    if (m_enabled && !transmitting) {
        double left = 0.0;
        double right = 0.0;
        for (int i = 0; i < frames; ++i) {
            left += static_cast<double>(stereo[2 * i]) * stereo[2 * i];
            right += static_cast<double>(stereo[2 * i + 1]) * stereo[2 * i + 1];
        }
        left /= frames;
        right /= frames;
        static const double kSilent = std::pow(10.0, kSilentDb / 10.0);
        // NaN compares false, so a broken block teaches nothing either.
        if (left > kSilent && right > kSilent && std::isfinite(left) && std::isfinite(right)) {
            // A plain average at first, so the first words already count.
            m_heardS = std::min(m_heardS + seconds, kAverageS);
            const double share = std::min(1.0, seconds / m_heardS);
            m_loudest = std::max(left + right, m_loudest * std::pow(10.0, -kForgetDbPerS * seconds / 10.0));
            m_left += share * (left / m_loudest - m_left);
            m_right += share * (right / m_loudest - m_right);
            m_wantedDb = std::clamp(-5.0 * std::log10(m_left / m_right), -kMostDb, kMostDb);
        }
    }
    const double from = m_nowDb;
    const double most = kMoveDbPerS * seconds;
    m_nowDb += std::clamp((transmitting ? 0.0 : m_wantedDb) - m_nowDb, -most, most);
    m_shownDb.store(static_cast<float>(m_nowDb), std::memory_order_relaxed);
    float left = factor(from);
    float right = factor(-from);
    const float leftStep = (factor(m_nowDb) - left) / static_cast<float>(frames);
    const float rightStep = (factor(-m_nowDb) - right) / static_cast<float>(frames);
    for (int i = 0; i < frames; ++i) {
        left += leftStep;
        right += rightStep;
        stereo[2 * i] *= left;
        stereo[2 * i + 1] *= right;
    }
    return true;
}

}  // namespace AetherSDR
