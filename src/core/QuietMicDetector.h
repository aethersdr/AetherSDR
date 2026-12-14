#pragma once

#include "core/MicInputLevel.h"
#include "core/backends/TxAudioSource.h"

#include <algorithm>
#include <optional>

namespace AetherSDR {

// A microphone whose peak stays under this is told to the operator. One raise
// of kLargestRaiseDb then leaves its peak under -12 dBFS, room for a louder voice.
inline constexpr float kQuietMicPeakDbfs = -24.0f;
inline constexpr int   kQuietMicWindowMs = 3000;

// Judges each transmission once, on its first kQuietMicWindowMs of microphone
// capture. Blocks from another source (TCI/DAX, a test tone) are not counted.
class QuietMicDetector {
public:
    // The measured peak, on the block that completes a quiet window.
    std::optional<float> addBlock(float peakDbfs, int durationMs, TxAudioSource source,
                                  bool micVoiceKeyed)
    {
        if (!micVoiceKeyed) {
            transmitEnded();
            return std::nullopt;
        }
        if (source != TxAudioSource::Microphone || m_judged || durationMs <= 0) {
            return std::nullopt;
        }
        m_peakDbfs = std::max(m_peakDbfs, peakDbfs);
        m_elapsedMs += durationMs;
        if (m_elapsedMs < kQuietMicWindowMs) {
            return std::nullopt;
        }
        m_judged = true;
        if (m_peakDbfs < kQuietMicPeakDbfs) {
            return m_peakDbfs;
        }
        return std::nullopt;
    }

    // The window of this transmission is complete; peakDbfs() is its peak.
    bool  judged() const { return m_judged; }
    float peakDbfs() const { return m_peakDbfs; }

    void transmitEnded()
    {
        m_judged = false;
        m_elapsedMs = 0;
        m_peakDbfs = kSilenceDbfs;
    }

private:
    static constexpr float kSilenceDbfs = -150.0f;
    bool  m_judged{false};
    int   m_elapsedMs{0};
    float m_peakDbfs{kSilenceDbfs};
};

} // namespace AetherSDR
