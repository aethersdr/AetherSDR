#pragma once

#include "core/backends/anan/P2Protocol.h"

#include <algorithm>

namespace AetherSDR::anan {

class SpeakerAudioPacer {
public:
    static constexpr double kTargetFifoFrames = 16.0 * kSpeakerFramesPerPacket;

    [[nodiscard]] double estimatedFifoFrames() const noexcept { return m_fifoFrames; }

    void advance(double elapsedSeconds) noexcept
    {
        if (elapsedSeconds > 0.0) {
            m_fifoFrames -= elapsedSeconds * static_cast<double>(kSpeakerSampleRateHz);
        }
        if (m_fifoFrames < 0.0) {
            m_fifoFrames = 0.0;
        }
    }

    void setBacklog(int packetsQueued, int capacityPackets) noexcept
    {
        if (capacityPackets <= 0) {
            return;
        }
        const int enterAt = std::min(kCatchUpEnterPackets, capacityPackets);
        const int leaveAt = std::min(kCatchUpLeavePackets, enterAt / 2);
        if (!m_catchingUp && packetsQueued >= enterAt) {
            m_catchingUp = true;
        } else if (m_catchingUp && packetsQueued <= leaveAt) {
            m_catchingUp = false;
        }
    }

    [[nodiscard]] bool catchingUp() const noexcept { return m_catchingUp; }

    [[nodiscard]] int packetsToSend(int packetsQueued) const noexcept
    {
        if (packetsQueued <= 0) {
            return 0;
        }
        if (m_catchingUp) {
            return std::min(packetsQueued, kMaxCatchUpPackets);
        }
        const double room = kTargetFifoFrames - m_fifoFrames;
        if (room <= 0.0) {
            return 0;
        }
        const int byRoom = static_cast<int>(room / kSpeakerFramesPerPacket);
        return std::min(packetsQueued, byRoom);
    }

    void onPacketSent() noexcept
    {
        m_fifoFrames += static_cast<double>(kSpeakerFramesPerPacket);
    }

    void reset() noexcept
    {
        m_fifoFrames = 0.0;
        m_catchingUp = false;
    }

private:
    static constexpr int kMaxCatchUpPackets =
        static_cast<int>(kTargetFifoFrames / kSpeakerFramesPerPacket);

    static constexpr int kCatchUpEnterPackets = 2 * kMaxCatchUpPackets;
    static constexpr int kCatchUpLeavePackets = kMaxCatchUpPackets;

    double m_fifoFrames = 0.0;
    bool m_catchingUp = false;
};

}
