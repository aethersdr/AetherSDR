#include "PanadapterStream.h"

#include <QMutex>
#include <QPointer>
#include <QThread>

#include <array>
#include <deque>
#include <type_traits>
#include <utility>

namespace AetherSDR {
namespace {

// Signal-only sender with no event affinity. Qt owns the queued call on
// the receiver, so neither worker shutdown nor disconnect needs a final event.
class DaxWake final : public QObject {
    Q_OBJECT
public:
    DaxWake() { moveToThread(nullptr); }
signals:
    void ready();
};

// One wake per subscriber, before the first thread hop. Detached blocks still
// carry their revocation witness. A stalled pipe does not back up TCI or PCM.
template<class Frame>
class Inbox final : public std::enable_shared_from_this<Inbox<Frame>> {
    struct Block {
        int channel;
        Frame frame;
        qint64 produced;
        qsizetype bytes;
    };
    static constexpr qsizetype kMaxBytes = 8 * 1024 * 1024;
    static constexpr qsizetype kMaxBlocks = 4096;
    static constexpr qint64 kMaxAgeNs = 1'000'000'000;
    static constexpr int kBatch = 32;
    QMutex m_mutex;
    std::deque<Block> m_blocks;
    qsizetype m_bytes{};
    bool m_posted{};
    std::array<bool, 8> m_gap{};
    QPointer<QObject> m_target;
    DaxWake m_wake;
    std::function<void(int, const Frame&)> m_sink;
    std::shared_ptr<std::atomic<quint64>> m_drops;

public:
    void bindWake()
    {
        QObject::connect(&m_wake, &DaxWake::ready, m_target.data(), [weak = this->weak_from_this()] {
            // A callback can disconnect itself. Drop the strong reference
            // between blocks so its queued tail cannot run after disconnect.
            for (int i = 0; i < kBatch; ++i) {
                auto inbox = weak.lock();
                if (!inbox || !inbox->drainOne()) { return; }
            }
            if (auto inbox = weak.lock()) { emit inbox->m_wake.ready(); }
        }, Qt::QueuedConnection);
    }

private:
    void discard()
    {
        const Block& block = m_blocks.front();
        if (block.frame.current()) {
            m_gap[block.channel - 1] = true;
            ++*m_drops;
        }
        m_bytes -= block.bytes;
        m_blocks.pop_front();
    }

    bool drainOne()
    {
        QMutexLocker lock(&m_mutex);
        while (!m_blocks.empty() && (!m_blocks.front().frame.current()
               || PcmFrame::clockNs() - m_blocks.front().produced > kMaxAgeNs)) {
            discard();
        }
        if (m_blocks.empty()) {
            m_posted = false;
            return false;
        }
        Block block = std::move(m_blocks.front());
        m_blocks.pop_front();
        m_bytes -= block.bytes;
        if constexpr (std::is_same_v<Frame, DaxIqFrame>) {
            block.frame.discontinuity |= std::exchange(m_gap[block.channel - 1], false);
        } else if (std::exchange(m_gap[block.channel - 1], false)) {
            block.frame.markDiscontinuity();
        }
        lock.unlock();
        if (m_target && block.frame.current()) { m_sink(block.channel, block.frame); }
        return true;
    }

public:
    Inbox(QObject* target, std::function<void(int, const Frame&)> sink,
          std::shared_ptr<std::atomic<quint64>> drops)
        : m_target(target), m_sink(std::move(sink)), m_drops(std::move(drops))
    {

    }

    void push(int channel, const Frame& frame, qint64 produced, qsizetype bytes)
    {
        if (!frame.current() || channel < 1 || channel > 8 || bytes <= 0 || bytes > kMaxBytes) {
            return;
        }
        QMutexLocker lock(&m_mutex);
        while (!m_blocks.empty() && (static_cast<qsizetype>(m_blocks.size()) >= kMaxBlocks
               || m_bytes + bytes > kMaxBytes || produced - m_blocks.front().produced > kMaxAgeNs)) {
            discard();
        }
        m_blocks.push_back({channel, frame, produced, bytes});
        m_bytes += bytes;
        if (!std::exchange(m_posted, true)) {
            lock.unlock();
            emit m_wake.ready();
        }
    }
};

} // namespace

QMetaObject::Connection PanadapterStream::subscribePcm(QObject* context, PcmSink sink)
{
    auto inbox = std::make_shared<Inbox<PcmFrame>>(context, std::move(sink), m_deliveryDrops);
    inbox->bindWake();
    return bindPcmQueue(context, [inbox](int channel, const PcmFrame& frame) {
        inbox->push(channel, frame, frame.producedNs(), frame.samples().capacity() * sizeof(float));
    });
}

QMetaObject::Connection PanadapterStream::bindPcmQueue(QObject* context, PcmSink enqueue)
{
    return connect(this, &PanadapterStream::daxPcmReady, context, std::move(enqueue), Qt::DirectConnection);
}

QMetaObject::Connection PanadapterStream::subscribeIq(QObject* context, IqSink sink)
{
    auto inbox = std::make_shared<Inbox<DaxIqFrame>>(context,
        [sink = std::move(sink)](int, const DaxIqFrame& frame) { sink(frame); }, m_deliveryDrops);
    inbox->bindWake();
    return connect(this, &PanadapterStream::iqDataReady, context, [inbox](const DaxIqFrame& frame) {
        inbox->push(frame.channel, frame, frame.producedNs, frame.samples.capacity() * sizeof(float));
    }, Qt::DirectConnection);
}

DaxReceive::ControlConnections PanadapterStream::bindControl(
    QObject* context, std::function<void(int, quint64)> create,
    std::function<void(quint32, int, quint64)> remove,
    std::function<void(int, quint32)> retired)
{
    return {
        connect(this, &PanadapterStream::daxStreamCreateNeeded, context, std::move(create)),
        connect(this, &PanadapterStream::daxStreamRemoveNeeded, context, std::move(remove)),
        connect(this, &PanadapterStream::daxStreamUnregistered, context, std::move(retired))
    };
}

} // namespace AetherSDR

#include "FlexDaxDelivery.moc"
