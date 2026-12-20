#pragma once

#include <QRandomGenerator>
#include <QtGlobal>

#include <algorithm>

namespace AetherSDR {

// Decides when the frame at the head of the modem's transmit queue may key on a
// shared half-duplex channel: wait out a busy channel, leave a short gap after
// it clears, then draw against the KISS persistence value once per slot. A frame
// still blocked 60 s after it first met a busy channel is dropped.
// A frame never keys into a detected carrier. Pure logic, so the caller supplies
// the clock and the carrier state.
class CsmaGate {
public:
    static constexpr qint64 kMaxBusyMs = 60000;
    static constexpr int kMaxDeferrals = 20;
    static constexpr int kBusyPollMs = 100;

    struct Params {
        int dwaitMs{100};
        int slotMs{100};
        int persistence{63}; // keys on 64 of 256 draws
        bool draw{true};     // off for digipeats, which repeat at once
    };

    enum class Action { Key, Wait, Drop };
    struct Decision {
        Action action{Action::Key};
        int waitMs{0};
    };

    explicit CsmaGate(quint32 seed = QRandomGenerator::global()->generate())
        : m_random(seed) {}

    void noteFrameReceived(qint64 nowMs) { m_lastReceivedMs = nowMs; }

    // Forget the waiting frame: it keyed, was dropped or left the queue.
    void finishFrame()
    {
        m_firstBusyMs = -1;
        m_nextDrawMs = -1;
        m_deferrals = 0;
    }

    Decision evaluate(qint64 nowMs, bool channelBusy, const Params& params)
    {
        if (channelBusy) {
            m_sawBusy = true;
            m_nextDrawMs = -1;
            if (m_firstBusyMs < 0) {
                m_firstBusyMs = nowMs;
            }
            const qint64 left = kMaxBusyMs - (nowMs - m_firstBusyMs);
            if (left <= 0) {
                return {Action::Drop, 0};
            }
            return {Action::Wait, static_cast<int>(std::min<qint64>(left, kBusyPollMs))};
        }

        if (m_sawBusy) {
            m_sawBusy = false;
            m_clearSinceMs = nowMs;
        }
        qint64 readyMs = m_nextDrawMs;
        for (const qint64 eventMs : {m_clearSinceMs, m_lastReceivedMs}) {
            if (eventMs >= 0) {
                readyMs = std::max(readyMs, eventMs + params.dwaitMs);
            }
        }
        // Checked before drawing, so a frame queued meanwhile can't add a draw.
        if (nowMs < readyMs) {
            return {Action::Wait, static_cast<int>(readyMs - nowMs)};
        }

        if (params.draw && m_deferrals < kMaxDeferrals
            && static_cast<int>(m_random.bounded(256)) > params.persistence) {
            ++m_deferrals;
            m_nextDrawMs = nowMs + params.slotMs;
            return {Action::Wait, params.slotMs};
        }
        return {Action::Key, 0};
    }

private:
    QRandomGenerator m_random;
    qint64 m_firstBusyMs{-1};
    qint64 m_clearSinceMs{-1};
    qint64 m_lastReceivedMs{-1};
    qint64 m_nextDrawMs{-1};
    int m_deferrals{0};
    bool m_sawBusy{false};
};

} // namespace AetherSDR
