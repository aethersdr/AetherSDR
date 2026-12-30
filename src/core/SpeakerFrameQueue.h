#pragma once

#include "core/PcmFrame.h"

#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QObject>

#include <algorithm>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <utility>

namespace AetherSDR {

// Bound work before posting to Qt. Only the wake crosses the event queue.
// Every consumer uses the original PCM timestamp, even after a model relay.
// The receiver closes the queue before teardown.
class SpeakerFrameQueue final : public std::enable_shared_from_this<SpeakerFrameQueue> {
public:
    using Consume = std::function<void(const PcmFrame&)>;
    using ReportLoss = std::function<void(quint64)>;
    using Clock = qint64 (*)();
    enum class Delivery { Playback, Model };
    static constexpr qint64 kMaxAgeNs = 100'000'000;
    static constexpr qsizetype kMaxBlocks = 32;
    static constexpr qsizetype kMaxBytes = 128 * 1024;
    static constexpr int kMaxBatch = 8;

    static constexpr int kModelBudgetMs = 2000;
    static constexpr int kMaxModelBatch = 64;
    static constexpr qint64 kModelTurnNs = 2'000'000;

    struct Stats {
        quint64 accepted{};
        quint64 expired{};
        quint64 overflow{};
        quint64 wakes{};
    };

    SpeakerFrameQueue(QObject* receiver, Consume consume, Clock clock = &PcmFrame::clockNs,
                      Delivery delivery = Delivery::Playback, ReportLoss reportLoss = {})
        : m_receiver(receiver), m_consume(std::move(consume)), m_clock(clock),
          m_reportLoss(std::move(reportLoss)), m_delivery(delivery),
          m_limits(limitsFor(delivery == Delivery::Model ? kModelBudgetMs : 100)) {}

    void setPlaybackBudgetMs(int budgetMs)
    {
        QMutexLocker lock(&m_mutex);
        m_limits = limitsFor(budgetMs);
        trim();
    }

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
        if (m_clock() - frame.producedNs() > m_limits.ns) {
            ++m_stats.expired;
            noteLoss();
            return;
        }
        if (bytes > m_limits.bytes || duration > m_limits.ns) {
            ++m_stats.overflow;
            noteLoss();
            return;
        }
        m_pending.push_back(frame);
        m_bytes += bytes;
        m_duration += duration;
        trim();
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
    struct Limits {
        qint64 ns;
        size_t blocks;
        qsizetype bytes;
    };

    static Limits limitsFor(int budgetMs)
    {
        // Presentation delay tops out at five seconds, plus the playback floor.
        const int ms = std::clamp(budgetMs, 100, 5100);
        const int units = (ms + 99) / 100;
        return {ms * 1'000'000LL, size_t(kMaxBlocks * units), kMaxBytes * units};
    }

    void noteLoss()
    {
        if (m_reportLoss) {
            ++m_lost;
            if (m_clock() >= m_nextReportNs) {
                schedule();
            }
        }
    }

    void trim()
    {
        while (m_pending.size() > m_limits.blocks || m_bytes > m_limits.bytes
               || m_duration > m_limits.ns) {
            const bool current = m_pending.front().current();
            pop();
            ++m_stats.overflow;
            if (current) {
                noteLoss();
            }
        }
    }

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
        if (!m_scheduled && m_receiver && (!m_pending.empty() || m_lost)) {
            m_scheduled = QMetaObject::invokeMethod(m_receiver,
                [queue = shared_from_this()] { queue->drain(); }, Qt::QueuedConnection);
            ++m_stats.wakes;
        }
    }

    void drain()
    {
        // Keep the wake claimed through callbacks, including nested event loops.
        QMutexLocker lock(&m_mutex);
        // Eight 128-sample blocks cover just 43 ms at 24 kHz. Busy displays
        // can delay every wake longer than that. Cap extra model work by
        // the initial backlog, block count and elapsed time.
        const bool catchUp = m_delivery == Delivery::Model && m_pending.size() > kMaxBatch;
        const std::size_t limit = catchUp
            ? std::min<std::size_t>(m_pending.size(), kMaxModelBatch) : kMaxBatch;
        const qint64 started = catchUp ? m_clock() : 0;
        for (std::size_t i = 0; i < limit && !m_pending.empty(); ++i) {
            if (i >= kMaxBatch && m_clock() - started >= kModelTurnNs) {
                break;
            }
            const PcmFrame frame = m_pending.front();
            pop();
            if (!frame.current()) {
                ++m_stats.expired;
                continue;
            }
            if (m_clock() - frame.producedNs() > m_limits.ns) {
                noteLoss();
                ++m_stats.expired;
                continue;
            }
            lock.unlock();
            m_consume(frame);
            lock.relock();
        }
        if (m_receiver && m_lost && m_clock() >= m_nextReportNs) {
            const quint64 lost = std::exchange(m_lost, 0);
            m_nextReportNs = m_clock() + 5'000'000'000LL;
            lock.unlock();
            m_reportLoss(lost);
            lock.relock();
        }
        m_scheduled = false;
        if (!m_pending.empty()) {
            schedule();
        }
    }

    mutable QMutex m_mutex;
    QObject* m_receiver;
    const Consume m_consume;
    const Clock m_clock;
    const ReportLoss m_reportLoss;
    const Delivery m_delivery;
    Limits m_limits;
    quint64 m_lost{};
    qint64 m_nextReportNs{};
    std::deque<PcmFrame> m_pending;
    qsizetype m_bytes{};
    qint64 m_duration{};
    qint64 m_resumeNs{};
    bool m_muted{};
    bool m_scheduled{};
    Stats m_stats;
};

} // namespace AetherSDR
