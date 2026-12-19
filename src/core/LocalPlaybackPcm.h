#pragma once

// PCM layouts for the local playback sinks, which open one channel on a
// mono-only output (AudioFormatNegotiator::localPlaybackChannels). Pure, so
// each layout is testable without an audio device.

#include <QByteArray>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace AetherSDR::LocalPlaybackPcm {

// Interleaved int16 stereo to int16 mono, (L+R)/2, in place.
inline void foldInt16StereoToMono(QByteArray& pcm)
{
    const qsizetype frames = pcm.size() / qsizetype(2 * sizeof(int16_t));
    auto* samples = reinterpret_cast<int16_t*>(pcm.data());
    for (qsizetype i = 0; i < frames; ++i) {
        const int sum = int(samples[2 * i]) + int(samples[2 * i + 1]);
        samples[i] = static_cast<int16_t>(sum / 2);
    }
    pcm.resize(frames * qsizetype(sizeof(int16_t)));
}

// Interleaved float stereo to float mono, (L+R)/2.
inline void foldFloatStereoToMono(const float* stereo, qsizetype frames, float* mono)
{
    for (qsizetype i = 0; i < frames; ++i) {
        mono[i] = 0.5f * (stereo[2 * i] + stereo[2 * i + 1]);
    }
}

// A mono float signal laid out for a Float or Int16 sink of `channels` (1 or 2).
inline QByteArray monoFloatForSink(const QByteArray& monoFloat, bool int16, int channels)
{
    if (!int16 && channels == 1) {
        return monoFloat;
    }
    const auto* src = reinterpret_cast<const float*>(monoFloat.constData());
    const qsizetype frames = monoFloat.size() / qsizetype(sizeof(float));
    const qsizetype sampleBytes = int16 ? qsizetype(sizeof(int16_t)) : qsizetype(sizeof(float));
    QByteArray out(frames * channels * sampleBytes, Qt::Uninitialized);
    if (int16) {
        auto* dst = reinterpret_cast<int16_t*>(out.data());
        for (qsizetype i = 0; i < frames; ++i) {
            const auto v = static_cast<int16_t>(
                std::lround(std::clamp(src[i], -1.0f, 1.0f) * 32767.0f));
            for (int c = 0; c < channels; ++c) {
                dst[i * channels + c] = v;
            }
        }
    } else {
        auto* dst = reinterpret_cast<float*>(out.data());
        for (qsizetype i = 0; i < frames; ++i) {
            for (int c = 0; c < channels; ++c) {
                dst[i * channels + c] = src[i];
            }
        }
    }
    return out;
}

// Renders `samples` floats into `scratch` with `render`, then writes them to
// `out` as int16. The scratch is cleared first because it is reused across
// calls and generators mix additively, leaving it untouched while idle.
template <typename Render>
inline void renderFloatToInt16(QByteArray& scratch, int samples, int16_t* out, Render&& render)
{
    const qsizetype bytes = qsizetype(samples) * qsizetype(sizeof(float));
    if (scratch.size() < bytes) {
        scratch.resize(bytes);
    }
    auto* fbuf = reinterpret_cast<float*>(scratch.data());
    std::fill_n(fbuf, samples, 0.0f);
    render(fbuf);
    for (int i = 0; i < samples; ++i) {
        out[i] = static_cast<int16_t>(std::clamp(fbuf[i], -1.0f, 1.0f) * 32767.0f);
    }
}

} // namespace AetherSDR::LocalPlaybackPcm
