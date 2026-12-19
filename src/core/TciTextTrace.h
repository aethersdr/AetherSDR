#pragma once

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QMutex>
#include <QString>
#include <QStringView>

#include <algorithm>
#include <atomic>
#include <deque>

namespace AetherSDR {

// Text only. The transport can record directly without posting one event per
// TCI frame to the controller. JSON serialization runs outside the lock.
class TciTextTrace {
public:
    static constexpr int kMaxEntries = 512;
    static constexpr qsizetype kMonitorTextLimit = 1024;

    explicit TciTextTrace(qsizetype textLimit = 0) : m_textLimit(textLimit) {}

    bool capturing() const { return m_capturing.load(std::memory_order_relaxed); }

    void start()
    {
        QMutexLocker lock(&m_mutex);
        m_entries.clear();
        m_seq = 0;
        m_clock.start();
        m_generation.fetch_add(1, std::memory_order_relaxed);
        m_capturing.store(true, std::memory_order_relaxed);
    }

    void stop()
    {
        QMutexLocker lock(&m_mutex);
        m_capturing.store(false, std::memory_order_relaxed);
    }

    void clear()
    {
        QMutexLocker lock(&m_mutex);
        m_entries.clear();
        m_seq = 0;
        m_generation.fetch_add(1, std::memory_order_relaxed);
        if (capturing()) {
            m_clock.start();
        } else {
            m_clock.invalidate();
        }
    }

    qint64 lastSequence() const
    {
        QMutexLocker lock(&m_mutex);
        return m_seq;
    }

    void append(const QString& direction, const QString& client, QStringView text)
    {
        const quint64 generation = m_generation.load(std::memory_order_relaxed);
        if (!capturing()) {
            return;
        }
        const auto commands = text.split(QLatin1Char(';'), Qt::SkipEmptyParts);
        QMutexLocker lock(&m_mutex);
        if (!capturing() || generation != m_generation.load(std::memory_order_relaxed)) {
            return;
        }
        for (const QStringView command : commands) {
            const QStringView normalized = command.trimmed();
            if (normalized.isEmpty()) {
                continue;
            }
            const bool truncated = m_textLimit > 0 && normalized.size() > m_textLimit;
            QStringView retained = truncated ? normalized.left(m_textLimit) : normalized;
            if (truncated && retained.back().isHighSurrogate()) {
                retained.chop(1);
            }
            m_entries.push_back({
                ++m_seq, m_clock.elapsed(), direction, client,
                retained.toString() + QLatin1Char(';'), truncated,
            });
            if (m_entries.size() > kMaxEntries) {
                m_entries.pop_front();
            }
        }
    }

    QJsonObject snapshot(int limit = 100) const
    {
        const auto max = static_cast<qsizetype>(std::clamp(limit, 1, kMaxEntries));
        std::deque<Entry> entries;
        qsizetype count = 0;
        qint64 lastSeq = 0;
        bool active = false;
        {
            QMutexLocker lock(&m_mutex);
            count = static_cast<qsizetype>(m_entries.size());
            const qsizetype offset = std::max<qsizetype>(0, count - max);
            entries.assign(m_entries.begin() + offset, m_entries.end());
            lastSeq = m_seq;
            active = capturing();
        }
        QJsonArray output;
        for (const Entry& entry : entries) {
            QJsonObject row{
                {QStringLiteral("seq"), entry.seq},
                {QStringLiteral("elapsedMs"), entry.elapsedMs},
                {QStringLiteral("direction"), entry.direction},
                {QStringLiteral("client"), entry.client},
                {QStringLiteral("text"), entry.text},
            };
            if (entry.truncated) {
                row.insert(QStringLiteral("truncated"), true);
            }
            output.append(row);
        }
        return {
            {QStringLiteral("ok"), true},
            {QStringLiteral("capturing"), active},
            {QStringLiteral("count"), count},
            {QStringLiteral("lastSeq"), lastSeq},
            {QStringLiteral("entries"), output},
        };
    }

private:
    struct Entry {
        qint64 seq;
        qint64 elapsedMs;
        QString direction;
        QString client;
        QString text;
        bool truncated;
    };
    const qsizetype m_textLimit;
    mutable QMutex m_mutex;
    std::atomic<bool> m_capturing{false};
    std::atomic<quint64> m_generation{0};
    QElapsedTimer m_clock;
    qint64 m_seq{0};
    std::deque<Entry> m_entries;
};

} // namespace AetherSDR
