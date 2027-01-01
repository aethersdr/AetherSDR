#include "core/backends/rtl/RtlTcpDevice.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QNetworkProxy>
#include <QTcpSocket>
#include <QThread>

#include <algorithm>
#include <span>
#include <utility>

namespace AetherSDR::rtl {

namespace tcp {

const char* tunerName(std::uint32_t tuner)
{
    static constexpr std::array<const char*, 7> kNames{
        "unknown tuner", "E4000", "FC0012", "FC0013", "FC2580", "R820T", "R828D"};
    return kNames[tuner < kNames.size() ? tuner : 0];
}

std::vector<int> tunerGainsTenths(const Greeting& greeting)
{
    // librtlsdr rtlsdr_get_tuner_gains(), rtl-sdr-blog aed0ea19.
    std::vector<int> gains;
    switch (static_cast<Tuner>(greeting.tuner)) {
    case Tuner::E4000:
        gains = {-10, 15, 40, 65, 90, 115, 140, 165, 190, 215, 240, 290, 340, 420};
        break;
    case Tuner::Fc0012:
        gains = {-99, -40, 71, 179, 192};
        break;
    case Tuner::Fc0013:
        gains = {-99, -73, -65, -63, -60, -58, -54, 58, 61, 63, 65, 67, 68, 70, 71,
                 179, 181, 182, 184, 186, 188, 191, 197};
        break;
    case Tuner::R820T:
    case Tuner::R828D:
        gains = {0, 9, 14, 27, 37, 77, 87, 125, 144, 157, 166, 197, 207, 229, 254, 280,
                 297, 328, 338, 364, 372, 386, 402, 421, 434, 439, 445, 480, 496};
        break;
    case Tuner::Fc2580:
    case Tuner::Unknown:
    default:
        gains = {0};
        break;
    }
    if (gains.size() != greeting.gainCount) { gains.clear(); }
    return gains;
}

} // namespace tcp

namespace {

class SocketLink final : public RtlTcpLink {
public:
    explicit SocketLink(std::unique_ptr<QTcpSocket> socket) : m_socket(std::move(socket))
    {
        m_clock.start();
    }

    void attach(QThread* reader) override { m_socket->moveToThread(reader); }

    bool write(const std::uint8_t* bytes, std::size_t size, int timeoutMs) override
    {
        if (m_socket->write(reinterpret_cast<const char*>(bytes), qint64(size)) != qint64(size)) {
            return false;
        }
        m_socket->flush();
        const QDeadlineTimer deadline(timeoutMs);
        while (m_socket->bytesToWrite() > 0) {
            if (!m_socket->waitForBytesWritten(int(deadline.remainingTime()))) { return false; }
        }
        return m_socket->state() == QAbstractSocket::ConnectedState;
    }

    qint64 read(std::uint8_t* bytes, std::size_t size) override
    {
        const qint64 count = m_socket->read(reinterpret_cast<char*>(bytes), qint64(size));
        if (count > 0) { return count; }
        return m_socket->state() == QAbstractSocket::ConnectedState ? 0 : -1;
    }

    void waitReadable(int timeoutMs) override
    {
        m_socket->waitForReadyRead(timeoutMs);
    }

    std::int64_t nowNs() const override { return m_clock.nsecsElapsed(); }

private:
    QElapsedTimer m_clock;
    std::unique_ptr<QTcpSocket> m_socket;
};

} // namespace

RtlTcpDevice::RtlTcpDevice(std::unique_ptr<RtlTcpLink> link, const tcp::Greeting& greeting,
                           int commandDelayMs)
    : m_link(std::move(link)), m_greeting(greeting), m_commandDelayMs(commandDelayMs)
{
}

void RtlTcpDevice::attachReader(QThread* reader)
{
    if (m_link) { m_link->attach(reader); }
}

bool RtlTcpDevice::send(tcp::Command command, std::int64_t value)
{
    if (!m_link || m_writeFailed) { return false; }
    const auto bytes = tcp::encodeCommand(command, value);
    const std::int64_t started = m_link->nowNs();
    m_writeFailed = !m_link->write(bytes.data(), bytes.size(),
        int(std::max<std::int64_t>(0, m_writeBudgetNs) / 1'000'000));
    m_writeBudgetNs -= m_link->nowNs() - started;
    return !m_writeFailed;
}

bool RtlTcpDevice::set(T::Control control, std::int64_t value)
{
    std::optional<std::int64_t>& sent = m_sent[std::size_t(control)];
    if (sent == value) { return m_link != nullptr; }
    bool delivered = false;
    switch (control) {
    case T::Control::DirectSampling:
        delivered = send(tcp::Command::DirectSampling, value);
        // Leaving or entering direct sampling makes librtlsdr retune.
        m_sent[std::size_t(T::Control::Center)].reset();
        break;
    case T::Control::SampleRate:
        // Bytes on the way were sampled at the old rate, so they are dated by
        // the old clock before a new one starts.
        if (m_link) { m_lastCommandNs = m_link->nowNs(); }
        updateKeepFrom();
        delivered = send(tcp::Command::SampleRateHz, value);
        m_clock.restart(std::uint32_t(value), m_received);
        m_rateCheck.setRate(std::uint32_t(value));
        m_measuredRateHz.store(0, std::memory_order_relaxed);
        m_rateVerdict.store(RtlTcpRateCheck::Verdict::Unknown, std::memory_order_release);
        break;
    case T::Control::Ppm:
        delivered = send(tcp::Command::Ppm, value);
        break;
    case T::Control::OffsetTuning:
        // On an R82xx tuner the RTL-SDR Blog driver implements this command as
        // the antenna bias tee, so it must never reach such a server.
        if (tcp::isR82xx(m_greeting.tuner)) {
            if (value != 0) { return false; }
            delivered = m_link != nullptr;
        } else {
            delivered = send(tcp::Command::OffsetTuning, value);
        }
        break;
    case T::Control::Center:
        delivered = send(tcp::Command::CenterHz, value);
        break;
    case T::Control::Gain:
        delivered = send(tcp::Command::ManualGain, 1)
            && send(tcp::Command::GainTenths, value) && send(tcp::Command::Agc, 0);
        break;
    }
    if (delivered) {
        sent = value;
        if (control != T::Control::Gain && control != T::Control::Ppm) {
            m_lastCommandNs = m_link->nowNs();
            m_retuned = true;
        }
    } else {
        sent.reset();
    }
    return delivered;
}

std::optional<RtlCaptureTransaction::Hardware> RtlTcpDevice::read()
{
    if (!m_link || !std::ranges::all_of(m_sent, [](const auto& value) { return value.has_value(); })) {
        return {};
    }
    const auto value = [this](T::Control control) { return *m_sent[std::size_t(control)]; };
    return T::Hardware{std::uint32_t(value(T::Control::Center)),
        std::uint32_t(value(T::Control::SampleRate)), int(value(T::Control::DirectSampling)),
        int(value(T::Control::OffsetTuning)), int(value(T::Control::Ppm)),
        int(value(T::Control::Gain))};
}

void RtlTcpDevice::updateKeepFrom()
{
    // Every transfer needs time to cross the network, which the clock cannot
    // tell from a later start. On a link that keeps up, that is less than the
    // time the dongle needs to fill one.
    const std::int64_t rate = m_sent[std::size_t(T::Control::SampleRate)].value_or(0);
    const std::int64_t transferNs = rate > 0
        ? std::int64_t(RtlTcpPacer::kTransferBytes) * 500'000'000 / rate : 0;
    const auto position = m_clock.positionAt(
        m_lastCommandNs + std::int64_t(m_commandDelayMs) * 1'000'000 + transferNs);
    m_keepFrom = std::max(m_keepFrom, position.value_or(0));
}

bool RtlTcpDevice::resetBuffer()
{
    if (!m_link) { return false; }
    m_writeBudgetNs = std::int64_t(kWriteBudgetMs) * 1'000'000;
    // Gain and PPM adjustments keep the queued stream and its playback clock.
    if (!std::exchange(m_retuned, false)) { return true; }
    constexpr std::size_t kBlock = RtlTcpPacer::kBlockBytes;
    const std::int64_t rate = m_sent[std::size_t(T::Control::SampleRate)].value_or(0);
    // Everything received so far carries the old tuning; keep only the partial
    // block, which holds the I/Q pairing.
    while (m_backlog >= kBlock) { dropFrontBlock(); }
    const std::size_t size = (std::size_t(rate) * 2 * kRingSeconds / kBlock + 2) * kBlock;
    if (size != m_ring.size()) {
        std::vector<std::uint8_t> ring(size);
        if (m_backlog) {
            std::copy_n(m_ring.data() + m_front, m_backlog, ring.data());
        }
        m_ring = std::move(ring);
        m_front = 0;
    }
    m_pacer.configure(std::uint32_t(rate));
    updateKeepFrom();
    m_settling = true;
    m_settleStartNs = m_link->nowNs();
    return true;
}

void RtlTcpDevice::dropFrontBlock()
{
    m_front = (m_front + RtlTcpPacer::kBlockBytes) % m_ring.size();
    m_backlog -= RtlTcpPacer::kBlockBytes;
}

bool RtlTcpDevice::receive()
{
    const std::uint64_t before = m_received;
    bool alive = true;
    while (m_backlog < m_ring.size()) {
        const std::size_t back = (m_front + m_backlog) % m_ring.size();
        const std::size_t room = std::min(m_ring.size() - back, m_ring.size() - m_backlog);
        const qint64 count = m_link->read(m_ring.data() + back, room);
        if (count < 0) { alive = false; }
        if (count <= 0) { break; }
        m_backlog += std::size_t(count);
        m_received += std::uint64_t(count);
    }
    if (m_received != before) { m_clock.observe(m_received, m_link->nowNs()); }
    // Two seconds behind: skip ahead rather than stay that late. Leaving the
    // rest with TCP would also hide a server that sends faster than asked.
    if (m_backlog == m_ring.size()) {
        while (m_backlog > m_pacer.startBytes()) { dropFrontBlock(); }
    }
    return alive;
}

int RtlTcpDevice::readAsync(Callback callback, void* context)
{
    // A cancel that lands before this point is not lost: the worker repeats it
    // until the read ends, and its callback checks for pending work.
    m_cancel.store(false, std::memory_order_release);
    if (!m_link || m_ring.empty()) { return ServerGone; }
    std::int64_t lastArrivalNs = m_link->nowNs();
    while (!m_cancel.load(std::memory_order_acquire)) {
        const std::uint64_t before = m_received;
        if (!receive()) { return ServerGone; }
        const std::int64_t now = m_link->nowNs();
        if (m_received != before) {
            lastArrivalNs = now;
        }
        // Count bytes on arrival, including during retunes and before playback
        // starts. A trickle may never fill the playback reserve.
        m_rateCheck.observe(m_received, now);
        m_measuredRateHz.store(m_rateCheck.measuredHz(), std::memory_order_relaxed);
        m_rateVerdict.store(m_rateCheck.verdict(), std::memory_order_release);
        if (m_settling) {
            // A late burst can still reveal that more of the backlog is old;
            // the pacer's reserve gives it time to before anything is played.
            updateKeepFrom();
            while (m_backlog >= RtlTcpPacer::kBlockBytes && frontPosition() < m_keepFrom) {
                dropFrontBlock();
            }
            // Bounded: a server that refused the rate and sends faster never
            // converges. Playing on lets the rate check see and report it.
            if (!m_clock.converged() && now - m_settleStartNs < std::int64_t(kMaxDrainMs) * 1'000'000
                && now - lastArrivalNs <= std::int64_t(kStallTimeoutMs) * 1'000'000) {
                m_link->waitReadable(20);
                continue;
            }
        }
        const std::int64_t waitNs = m_pacer.waitNs(m_backlog, now);
        if (waitNs == 0) {
            m_settling = false;
            callback(m_ring.data() + m_front, std::uint32_t(RtlTcpPacer::kBlockBytes), context);
            dropFrontBlock();
            m_pacer.released(m_backlog, now);
            continue;
        }
        if (now - lastArrivalNs > std::int64_t(kStallTimeoutMs) * 1'000'000) { return Stalled; }
        m_link->waitReadable(waitNs < 0 ? 20 : int(std::min<std::int64_t>(20, waitNs / 1'000'000 + 1)));
    }
    return Cancelled;
}

QString RtlTcpDevice::readErrorText(int result) const
{
    return result == Stalled
        ? QCoreApplication::translate("RtlTcpDevice", "The RTL-SDR server stopped sending samples")
        : QCoreApplication::translate("RtlTcpDevice", "The RTL-SDR server closed the connection");
}

RtlLinkStatus RtlTcpDevice::linkStatus() const
{
    using Verdict = RtlTcpRateCheck::Verdict;
    RtlLinkStatus status;
    status.confirmsSettings = false;
    const Verdict verdict = m_rateVerdict.load(std::memory_order_acquire);
    status.rateMismatch = verdict == Verdict::Fast ? 1 : verdict == Verdict::Slow ? -1 : 0;
    status.measuredRateHz = m_measuredRateHz.load(std::memory_order_relaxed);
    return status;
}

RtlTcpDial::RtlTcpDial(QObject* parent) : QObject(parent)
{
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this, [this] {
        // rtl_tcp serves one client. A second one is accepted by the server's
        // operating system but never greeted.
        fail(m_socket && m_socket->state() == QAbstractSocket::ConnectedState
            ? tr("%1 accepted the connection but did not answer as an RTL-SDR server. It may be in use by another program.").arg(m_target)
            : tr("No RTL-SDR server answered at %1.").arg(m_target));
    });
}

RtlTcpDial::~RtlTcpDial() { cancel(); }

void RtlTcpDial::start(const QString& host, quint16 port, bool requireBind,
                       const QHostAddress& bindAddress)
{
    cancel();
    m_target = QStringLiteral("%1 port %2").arg(host).arg(port);
    m_reader = {};
    m_roundTripMs = 0;
    m_socket = std::make_unique<QTcpSocket>();
    m_socket->setProxy(QNetworkProxy::NoProxy);
    m_socket->setReadBufferSize(1 << 20);
    connect(m_socket.get(), &QTcpSocket::readyRead, this, &RtlTcpDial::readGreeting);
    connect(m_socket.get(), &QTcpSocket::hostFound, this, [this] { m_handshake.start(); });
    connect(m_socket.get(), &QTcpSocket::connected, this, [this] {
        m_roundTripMs = m_handshake.isValid() ? m_handshake.elapsed() : 0;
    });
    connect(m_socket.get(), &QTcpSocket::errorOccurred, this, [this] {
        fail(tr("Could not reach the RTL-SDR server at %1: %2").arg(m_target, m_socket->errorString()));
    });
    if (requireBind && (bindAddress.isNull() || !m_socket->bind(bindAddress, 0))) {
        // Queued so a caller never re-enters itself from start().
        QTimer::singleShot(0, this, [this, attempt = m_attempt] {
            if (attempt == m_attempt) {
                fail(tr("The selected source path cannot be used to reach the RTL-SDR server."));
            }
        });
        return;
    }
    m_timeout.start(kDialTimeoutMs);
    m_socket->connectToHost(host, port);
}

void RtlTcpDial::cancel()
{
    ++m_attempt;
    m_timeout.stop();
    if (!m_socket) { return; }
    m_socket->disconnect(this);
    m_socket->abort();
    // May run inside one of the socket's own signals.
    m_socket.release()->deleteLater();
}

void RtlTcpDial::fail(const QString& message)
{
    cancel();
    emit failed(message);
}

void RtlTcpDial::readGreeting()
{
    if (!m_socket) { return; }
    const auto state = m_reader.readFrom([this](std::uint8_t* bytes, std::size_t size) {
        return m_socket->read(reinterpret_cast<char*>(bytes), qint64(size));
    });
    if (state == tcp::GreetingReader::State::Incomplete) { return; }
    const auto greeting = m_reader.greeting();
    if (!greeting) {
        fail(tr("%1 sent an invalid rtl_tcp greeting. Check the server type and tuner gain count.").arg(m_target));
        return;
    }
    m_greeting = *greeting;
    m_timeout.stop();
    m_socket->disconnect(this);
    m_socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    // The receiver of ready() moves the socket to the capture thread, which is
    // only safe once the socket has left its own readyRead() handler.
    QTimer::singleShot(0, this, [this, attempt = m_attempt] {
        if (attempt == m_attempt) { emit ready(); }
    });
}

int RtlTcpDial::commandDelayMs() const
{
    return RtlTcpDevice::kCommandDelayMs + int(std::clamp<qint64>(2 * m_roundTripMs, 0, 500));
}

std::unique_ptr<RtlTcpLink> RtlTcpDial::takeLink()
{
    return m_socket ? std::make_unique<SocketLink>(std::move(m_socket)) : nullptr;
}

} // namespace AetherSDR::rtl
