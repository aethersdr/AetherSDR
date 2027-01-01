#include "NrTap.h"

#include <algorithm>

namespace AetherSDR {

void NrTap::feed(const void* source, NrMethod method, int rate, int delayFrames,
                 const float* before, int beforeFrames,
                 const float* after, int afterFrames, std::int64_t nowMs) noexcept
{
    if (!isWatched() || rate <= 0) {
        return;
    }
    if (source != m_source && nowMs - m_fedMs < kQuietMs) {
        return;
    }
    if (source != m_source || method != m_next.method
        || static_cast<std::uint32_t>(rate) != m_next.rate || nowMs - m_fedMs >= kQuietMs) {
        // Another stream, method or rate, or a gap: nothing of what came
        // before belongs in the same picture.
        m_before.fill(0.0f);
        m_after.fill(0.0f);
        m_beforeCount = m_afterCount = 0;
        m_sincePublish = 0;
        m_source = source;
        m_next.method = method;
        m_next.rate = static_cast<std::uint32_t>(rate);
    }
    m_fedMs = nowMs;

    const auto keep = [](auto& ring, std::uint32_t& count, const float* in, int frames) {
        const auto size = static_cast<std::uint32_t>(ring.size());
        for (int f = std::max(0, frames - static_cast<int>(size)); f < frames; ++f) {
            ring[(count + static_cast<std::uint32_t>(f)) % size] = 0.5f * (in[2 * f] + in[2 * f + 1]);
        }
        count += static_cast<std::uint32_t>(std::max(0, frames));
    };
    keep(m_before, m_beforeCount, before, beforeFrames);
    keep(m_after, m_afterCount, after, afterFrames);

    m_sincePublish += beforeFrames;
    if (m_sincePublish < rate / 50) {
        return;
    }
    m_sincePublish = 0;
    const auto delay = static_cast<std::uint32_t>(
        std::clamp(delayFrames, 0, kBefore - NrLive::kSamples));
    for (std::uint32_t i = 0; i < NrLive::kSamples; ++i) {
        // Unsigned, so before the first full window this reads the zeros the
        // rings start with.
        m_next.before[i] = m_before[(m_beforeCount - delay - NrLive::kSamples + i) % kBefore];
        m_next.after[i] = m_after[(m_afterCount - NrLive::kSamples + i) % NrLive::kSamples];
    }
    ++m_next.blocks;
    m_live.publish(m_next);
}

int nrDelayFrames(NrMethod method, int rate) noexcept
{
    // Measured at 48 kHz by correlating output with input. At 24 kHz the
    // methods that work at 48 kHz add their two resamplers. BNR uses an
    // estimated one-block delay until measured on an NVIDIA GPU.
    constexpr double kResamplersMs = 141.2;
    double ms = 0.0;
    bool resampled = false;
    switch (method) {
    case NrMethod::Nr2:  ms = 42.7; break;
    case NrMethod::Nr4:  ms = 40.0; break;
    case NrMethod::Mnr:  return rate == 48000 ? 1024 : 512;  // MacNRFilter prefills one FFT window.
    case NrMethod::Dfnr: ms = 30.0; resampled = true; break;
    case NrMethod::Rn2:  ms = 20.0; resampled = true; break;
    case NrMethod::Bnr:  ms = 10.0; resampled = true; break;
    case NrMethod::Nnr:  ms = 51.2; resampled = true; break;
    case NrMethod::None: break;
    }
    if (resampled && rate == 24000) {
        ms += kResamplersMs;
    }
    return static_cast<int>(ms * rate / 1000.0);
}

}  // namespace AetherSDR
