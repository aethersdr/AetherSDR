// LocalPlaybackPcm: the PCM layouts the local playback sinks write when they
// open one channel on a mono-only output (#7618). Pure functions; no device.

#include "core/LocalPlaybackPcm.h"

#include <QByteArray>

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace AetherSDR;

namespace {

int g_failed = 0;
int g_total = 0;

void report(const std::string& name, bool ok)
{
    ++g_total;
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", name.c_str());
    if (!ok) ++g_failed;
}

template <typename T>
QByteArray bytesOf(const std::vector<T>& v)
{
    return QByteArray(reinterpret_cast<const char*>(v.data()),
                      static_cast<qsizetype>(v.size() * sizeof(T)));
}

template <typename T>
std::vector<T> valuesOf(const QByteArray& b)
{
    const auto* first = reinterpret_cast<const T*>(b.constData());
    return std::vector<T>(first, first + b.size() / qsizetype(sizeof(T)));
}

void testFoldInt16()
{
    QByteArray pcm = bytesOf<int16_t>({1000, 3000, -32768, -32768, 32767, 32767, 5, -6});
    LocalPlaybackPcm::foldInt16StereoToMono(pcm);
    report("int16 fold averages each frame, without overflow at full scale",
           valuesOf<int16_t>(pcm) == std::vector<int16_t>({2000, -32768, 32767, 0}));
}

void testFoldFloat()
{
    const std::vector<float> stereo{0.5f, 0.25f, 1.0f, -1.0f, -0.5f, -0.5f};
    std::vector<float> mono(4, 9.0f);
    LocalPlaybackPcm::foldFloatStereoToMono(stereo.data(), 3, mono.data());
    report("float fold averages each frame and writes one float per frame",
           mono == std::vector<float>({0.375f, 0.0f, -0.5f, 9.0f}));
}

void testMonoFloatForSink()
{
    const QByteArray source = bytesOf<float>({0.5f, -2.0f, 1.5f});

    report("Float mono sink takes the source unchanged",
           LocalPlaybackPcm::monoFloatForSink(source, false, 1) == source);
    report("Float stereo sink duplicates each sample",
           valuesOf<float>(LocalPlaybackPcm::monoFloatForSink(source, false, 2))
               == std::vector<float>({0.5f, 0.5f, -2.0f, -2.0f, 1.5f, 1.5f}));
    report("Int16 mono sink writes one clamped sample per frame",
           valuesOf<int16_t>(LocalPlaybackPcm::monoFloatForSink(source, true, 1))
               == std::vector<int16_t>({16384, -32767, 32767}));
    report("Int16 stereo sink duplicates each clamped sample",
           valuesOf<int16_t>(LocalPlaybackPcm::monoFloatForSink(source, true, 2))
               == std::vector<int16_t>({16384, 16384, -32767, -32767, 32767, 32767}));
}

void testRenderFloatToInt16()
{
    constexpr int kSamples = 6;
    // Stale contents, as a reused or freshly grown scratch buffer holds.
    QByteArray scratch = bytesOf<float>(std::vector<float>(kSamples, 0.75f));
    std::vector<int16_t> out(kSamples + 1, 123);

    LocalPlaybackPcm::renderFloatToInt16(scratch, kSamples, out.data(), [](float* f) {
        for (int i = 0; i < kSamples; ++i) {
            f[i] += 0.25f;
        }
    });
    report("a rendered block starts from silence, not the scratch's old contents",
           std::vector<int16_t>(out.begin(), out.begin() + kSamples)
               == std::vector<int16_t>(kSamples, static_cast<int16_t>(0.25f * 32767.0f)));

    // An idle generator writes nothing; the block must come out silent.
    LocalPlaybackPcm::renderFloatToInt16(scratch, kSamples, out.data(), [](float*) {});
    report("an idle block after a keyed one is silent",
           std::vector<int16_t>(out.begin(), out.begin() + kSamples)
               == std::vector<int16_t>(kSamples, 0));

    LocalPlaybackPcm::renderFloatToInt16(scratch, 2, out.data(), [](float* f) {
        f[0] = 2.0f;
        f[1] = -2.0f;
    });
    report("rendered samples clamp to full scale",
           out[0] == 32767 && out[1] == -32767);
    report("the render writes exactly the requested samples",
           out[kSamples] == 123);
}

} // namespace

int main()
{
    testFoldInt16();
    testFoldFloat();
    testMonoFloatForSink();
    testRenderFloatToInt16();

    std::printf("\n%d/%d checks passed\n", g_total - g_failed, g_total);
    return g_failed == 0 ? 0 : 1;
}
