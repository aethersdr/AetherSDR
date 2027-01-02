#pragma once

#include <QByteArray>

namespace AetherSDR {

// Takes the computer's transmit audio while desktop predistortion has the slice.
// The audio thread calls it. False: it is not engaged, send the audio as usual.
class FlexPdAudioTap {
public:
    virtual ~FlexPdAudioTap() = default;
    virtual bool takeInt16Stereo(const QByteArray& pcm) = 0;
    virtual bool takeFloatStereo(const QByteArray& pcm) = 0;
};

} // namespace AetherSDR
