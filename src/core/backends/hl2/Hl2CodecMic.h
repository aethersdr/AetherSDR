#pragma once

#include "core/backends/TxAudioSource.h"

#include <QStringList>
#include <QStringView>
#include <QtGlobal>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace AetherSDR {
class Resampler;
}

namespace AetherSDR::hl2 {

enum class MicSource { Pc, Codec };

inline constexpr int kCodecMicRateHz = 48000;
inline constexpr int kCodecMicTxRateHz = 24000;
inline constexpr std::size_t kCodecMicEmitSamples = 240;
inline constexpr qint64 kCodecMicYieldMs = 200;

[[nodiscard]] inline QStringList micInputNames(bool codecMic)
{
    return codecMic ? QStringList{QStringLiteral("PC"), QStringLiteral("MIC")}
                    : QStringList{QStringLiteral("PC")};
}

[[nodiscard]] inline std::optional<MicSource> micSourceFor(QStringView name, bool codecMic)
{
    if (name.compare(u"PC", Qt::CaseInsensitive) == 0) {
        return MicSource::Pc;
    }
    if (codecMic && name.compare(u"MIC", Qt::CaseInsensitive) == 0) {
        return MicSource::Codec;
    }
    return std::nullopt;
}

[[nodiscard]] constexpr bool hostBlockPasses(MicSource source, TxAudioSource origin,
                                             bool passesStrip) noexcept
{
    return source == MicSource::Pc || origin != TxAudioSource::Microphone || !passesStrip;
}

[[nodiscard]] constexpr bool codecMicFeeds(MicSource source, bool keyed, bool hostMicHeld,
                                           qint64 nowMs, qint64 lastOtherSourceMs) noexcept
{
    if (source != MicSource::Codec || !keyed || hostMicHeld) {
        return false;
    }
    return lastOtherSourceMs < 0 || nowMs - lastOtherSourceMs >= kCodecMicYieldMs;
}

[[nodiscard]] constexpr double codecMicGain(int micLevelPercent) noexcept
{
    const int clamped = micLevelPercent < 0 ? 0 : (micLevelPercent > 100 ? 100 : micLevelPercent);
    return static_cast<double>(clamped) / 100.0;
}

[[nodiscard]] constexpr int codecMicDecimation(int rxRateHz) noexcept
{
    return rxRateHz > kCodecMicRateHz ? rxRateHz / kCodecMicRateHz : 1;
}

class CodecMicDecimator {
public:
    void setRxRate(int rxRateHz) noexcept;
    void reset() noexcept { m_phase = 0; }
    [[nodiscard]] int factor() const noexcept { return m_factor; }
    void push(std::span<const std::int16_t> perRound, std::vector<float>& out48);

private:
    int m_factor = 1;
    int m_phase = 0;
};

class CodecMicResampler {
public:
    CodecMicResampler();
    ~CodecMicResampler();
    CodecMicResampler(const CodecMicResampler&) = delete;
    CodecMicResampler& operator=(const CodecMicResampler&) = delete;

    [[nodiscard]] std::vector<float> process(std::span<const float> mono48, double gain);
    void reset();

private:
    std::unique_ptr<Resampler> m_resampler;
};

}
