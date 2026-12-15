#include "core/backends/hl2/Hl2CodecMic.h"

#include "core/Resampler.h"

#include <QByteArray>

#include <algorithm>
#include <cmath>

namespace AetherSDR::hl2 {

void CodecMicDecimator::setRxRate(int rxRateHz) noexcept
{
    const int next = codecMicDecimation(rxRateHz);
    if (next != m_factor) {
        m_factor = next;
        m_phase = 0;
    }
}

void CodecMicDecimator::push(std::span<const std::int16_t> perRound, std::vector<float>& out48)
{
    constexpr float kScale = 1.0f / 32768.0f;
    for (const std::int16_t sample : perRound) {
        if (m_phase == 0) {
            out48.push_back(static_cast<float>(sample) * kScale);
        }
        m_phase = (m_phase + 1) % m_factor;
    }
}

CodecMicResampler::CodecMicResampler()
    : m_resampler(std::make_unique<Resampler>(kCodecMicRateHz, kCodecMicTxRateHz))
{
}

CodecMicResampler::~CodecMicResampler() = default;

std::vector<float> CodecMicResampler::process(std::span<const float> mono48, double gain)
{
    if (mono48.empty()) {
        return {};
    }
    QByteArray bytes;
    const int produced =
        m_resampler->process(mono48.data(), static_cast<int>(mono48.size()), bytes);
    const std::size_t count = std::min(static_cast<std::size_t>(std::max(0, produced)),
                                       static_cast<std::size_t>(bytes.size()) / sizeof(float));
    std::vector<float> out(count);
    const auto* src = reinterpret_cast<const float*>(bytes.constData());
    const float g = static_cast<float>(gain);
    for (std::size_t n = 0; n < count; ++n) {
        const float v = src[n] * g;
        out[n] = std::isfinite(v) ? v : 0.0f;
    }
    return out;
}

void CodecMicResampler::reset()
{
    m_resampler->reset();
}

}
