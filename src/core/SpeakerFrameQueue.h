#pragma once

#include "core/PcmFrame.h"

#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QObject>

#include <deque>
#include <functional>
#include <memory>
#include <utility>

namespace AetherSDR {

// Bound work before posting to Qt. Only the wake crosses the event queue.
// Both hops use the original production time, so the second cannot renew a
// delayed block's lifetime. The receiver closes the queue before teardown.
class SpeakerFrameQueue final : public std::enable_shared_from_this<SpeakerFrameQueue> {
public:
    using Consume = std::function<void(const PcmFrame&)>;
    using Clock = qint64 (*)();
    static constexpr qint64 kMaxAgeNs = 100'000'000;
    static constexpr qsizetype kMaxBlocks = 32;
    static constexpr qsizetype kMaxBytes = 128 * 1024;
    static constexpr int kMaxBatch = 8;

    struct Stats {
        quint64 accepted{};
        quint64 expired{};
        quint64 overflow{};
        quint64 wakes{};
    };

    SpeakerFrameQueue(QObject* receiver, Consume consume, Clock clock = &PcmFrame::clockNs)
        : m_receiver(receiver), m_consume(std::move(consume)), m_clock(clock) {}

    void push(const PcmFrame& frame)
    {
        if (!frame.current() || frame.stream().purpose != PcmPurpose::Speaker) {
            return;
        }
        const qsizetype bytes = retained(frame);
        const qint64 duration = durationNs(frame);
        QMutexLocker lock(&m_mutex);
        if (!m_receiver || m_muted || frame.producedNs() < m_resumeNs) {
            return;
        }
        if (m_clock() - frame.producedNs() > kMaxAgeNs) {
            ++m_stats.expired;
            return;
        }
        if (bytes > kMaxBytes || duration > kMaxAgeNs) {
            ++m_stats.overflow;
            return;
        }
        while (m_pending.size() >= kMaxBlocks || m_bytes + bytes > kMaxBytes
               || m_duration + duration > kMaxAgeNs) {
            pop();
            ++m_stats.overflow;
        }
        m_pending.push_back(frame);
        m_bytes += bytes;
        m_duration += duration;
        ++m_stats.accepted;
        schedule();
    }

    void mute(bool muted)
    {
        QMutexLocker lock(&m_mutex);
        if (m_muted != muted) {
            m_muted = muted;
            clear();
            m_resumeNs = m_clock();
        }
    }

    void close()
    {
        QMutexLocker lock(&m_mutex);
        m_receiver = nullptr;
        clear();
    }

    Stats stats() const
    {
        QMutexLocker lock(&m_mutex);
        return m_stats;
    }

private:
    static qsizetype retained(const PcmFrame& frame)
    {
        return frame.samples().capacity() * qsizetype(sizeof(float));
    }

    static qint64 durationNs(const PcmFrame& frame)
    {
        return frame.frameCount() * 1'000'000'000LL / frame.stream().format.sampleRateHz;
    }

    void clear()
    {
        m_pending.clear();
        m_bytes = 0;
        m_duration = 0;
    }

    void pop()
    {
        m_bytes -= retained(m_pending.front());
        m_duration -= durationNs(m_pending.front());
        m_pending.pop_front();
    }

    void schedule()
    {
        if (!m_scheduled && m_receiver && !m_pending.empty()) {
            m_scheduled = QMetaObject::invokeMethod(m_receiver,
                [queue = shared_from_this()] { queue->drain(); }, Qt::QueuedConnection);
            ++m_stats.wakes;
        }
    }

    void drain()
    {
        // Keep the wake claimed through callbacks, including nested event loops.
        QMutexLocker lock(&m_mutex);
        for (int i = 0; i < kMaxBatch && !m_pending.empty(); ++i) {
            const PcmFrame frame = m_pending.front();
            pop();
            if (!frame.current() || m_clock() - frame.producedNs() > kMaxAgeNs) {
                ++m_stats.expired;
                continue;
            }
            lock.unlock();
            m_consume(frame);
            lock.relock();
        }
        m_scheduled = false;
        schedule();
    }

    mutable QMutex m_mutex;
    QObject* m_receiver;
    const Consume m_consume;
    const Clock m_clock;
    std::deque<PcmFrame> m_pending;
    qsizetype m_bytes{};
    qint64 m_duration{};
    qint64 m_resumeNs{};
    bool m_muted{};
    bool m_scheduled{};
    Stats m_stats;
};

} // namespace AetherSDR
