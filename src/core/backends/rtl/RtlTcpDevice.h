#pragma once

#include "core/backends/rtl/RtlSdrWorker.h"
#include "core/backends/rtl/RtlTcpPacer.h"
#include "core/backends/rtl/RtlTcpProtocol.h"
#include "core/backends/rtl/RtlTcpStreamClock.h"

#include <QElapsedTimer>
#include <QHostAddress>
#include <QObject>
#include <QString>
#include <QTimer>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

class QTcpSocket;

namespace AetherSDR::rtl {

// The byte stream under RtlTcpDevice, separated so tests can inject one.
// After attach(), every call comes from the capture thread.
class RtlTcpLink {
public:
    virtual ~RtlTcpLink() = default;
    virtual void attach(QThread* reader) = 0;
    // Returns within timeoutMs. False when the bytes have not all left.
    virtual bool write(const std::uint8_t* bytes, std::size_t size, int timeoutMs) = 0;
    // Bytes read, 0 when none are waiting, -1 once the server is gone.
    virtual qint64 read(std::uint8_t* bytes, std::size_t size) = 0;
    virtual void waitReadable(int timeoutMs) = 0;
    virtual std::int64_t nowNs() const = 0;
};

// A dongle behind an rtl_tcp server, driven by the same worker as a USB one.
//
// rtl_tcp has no readback: read() reports what the server was told, so an
// "applied" control means delivered to the server, not confirmed by the tuner.
class RtlTcpDevice final : public RtlSdrWorker::Device {
    using T = RtlCaptureTransaction;
public:
    enum ReadResult { Cancelled = 0, ServerGone = -1, Stalled = -2 };

    RtlTcpDevice(std::unique_ptr<RtlTcpLink> link, const tcp::Greeting& greeting,
                 int commandDelayMs = kCommandDelayMs);

    bool set(T::Control control, std::int64_t value) override;
    std::optional<T::Hardware> read() override;
    bool resetBuffer() override;
    int readAsync(Callback callback, void* context) override;
    void cancelAsync() override { m_cancel.store(true, std::memory_order_release); }
    void attachReader(QThread* reader) override;
    void releaseReader() override { m_link.reset(); }
    QString readErrorText(int result) const override;
    RtlLinkStatus linkStatus() const override;

    static constexpr int kStallTimeoutMs = 5000;
    // Allowance for a command to reach the server and the tuner to settle, on
    // top of the network's own round trip.
    static constexpr int kCommandDelayMs = 150;
    // For every command between two reads together. The worker gives up on its
    // thread after about 5 s, and one change can send a dozen commands.
    static constexpr int kWriteBudgetMs = 1000;
    // Longest wait for the queue of a new connection or sample rate to drain.
    static constexpr int kMaxDrainMs = 6000;

private:
    static constexpr std::int64_t kRingSeconds = 2;

    bool send(tcp::Command command, std::int64_t value);
    // Everything sampled before the last command took effect is old.
    void updateKeepFrom();
    std::uint64_t frontPosition() const { return m_received - m_backlog; }

    std::unique_ptr<RtlTcpLink> m_link;
    tcp::Greeting m_greeting;
    int m_commandDelayMs;
    std::atomic<bool> m_cancel{false};
    // Unset until sent: a previous client may have left any value behind.
    std::array<std::optional<std::int64_t>, 6> m_sent;
    // Moves waiting bytes into the ring. False once the server is gone.
    bool receive();
    void dropFrontBlock();

    // Ring of whole blocks. A partial block survives cancellation and retuning,
    // so I and Q never swap.
    std::vector<std::uint8_t> m_ring;
    std::size_t m_front = 0;
    std::size_t m_backlog = 0;
    RtlTcpPacer m_pacer;

    std::uint64_t m_received = 0;
    std::uint64_t m_keepFrom = 0;
    std::int64_t m_lastCommandNs = 0;
    std::int64_t m_settleStartNs = 0;
    bool m_settling = false;
    bool m_retuned = false;
    std::int64_t m_writeBudgetNs = std::int64_t(kWriteBudgetMs) * 1'000'000;
    // A command cut short leaves the server out of step; nothing may follow it.
    bool m_writeFailed = false;
    RtlTcpStreamClock m_clock;
    RtlTcpRateCheck m_rateCheck;
    std::atomic<std::uint32_t> m_measuredRateHz{0};
    std::atomic<RtlTcpRateCheck::Verdict> m_rateVerdict{RtlTcpRateCheck::Verdict::Unknown};
};

// Opens the connection and reads the greeting without blocking the owner's
// thread. Emits exactly one of ready() or failed(), and neither after cancel().
class RtlTcpDial final : public QObject {
    Q_OBJECT
public:
    explicit RtlTcpDial(QObject* parent = nullptr);
    ~RtlTcpDial() override;

    void start(const QString& host, quint16 port, bool requireBind, const QHostAddress& bindAddress);
    void cancel();
    std::unique_ptr<RtlTcpLink> takeLink();
    tcp::Greeting greeting() const { return m_greeting; }
    // How long after a command its effect can still be on the way.
    int commandDelayMs() const;

signals:
    void ready();
    void failed(const QString& message);

private:
    // rtl_tcp looks up the client's name before it sends the greeting. With no
    // reverse DNS that lookup alone takes 5 to 10 seconds.
    static constexpr int kDialTimeoutMs = 15000;
    void readGreeting();
    void fail(const QString& message);

    std::unique_ptr<QTcpSocket> m_socket;
    QTimer m_timeout;
    QElapsedTimer m_handshake;
    qint64 m_roundTripMs = 0;
    QString m_target;
    tcp::GreetingReader m_reader;
    tcp::Greeting m_greeting;
    quint64 m_attempt = 0;
};

} // namespace AetherSDR::rtl
