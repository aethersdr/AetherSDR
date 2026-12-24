#pragma once

#include <cstdint>

namespace AetherSDR {

// A transmit-audio source that AudioEngine's paced pump drives: a generator that
// makes its samples itself and is fed to the radio on the wall clock, such as the
// WSPR beacon. The control thread prepares and starts it; the pump calls process()
// without locks. The pump owns the pacing: sampleRate() is the rate the frames are
// counted at, and the two lag limits say how far behind the wall clock it may fall
// before it gives up on the frame instead of sending it late.
class GeneratedTxSource {
public:
    virtual ~GeneratedTxSource() = default;

    virtual int sampleRate() const noexcept = 0;
    virtual bool isActive() const noexcept = 0;
    // Audio thread. While active, always replaces the supplied buffer.
    virtual void process(float* interleaved, int frames, int channels) noexcept = 0;
    virtual void stop() noexcept = 0;
    // A pump that falls further behind than this aborts the frame.
    virtual int64_t maxRecoverableLagFrames() const noexcept = 0;
    // The most frames one pump tick emits when it is catching up.
    virtual int maxCatchUpFrames() const noexcept = 0;

    static constexpr int64_t framesForElapsedNanoseconds(int64_t nanoseconds, int sampleRate)
    {
        return nanoseconds * sampleRate / 1000000000LL;
    }
};

} // namespace AetherSDR
