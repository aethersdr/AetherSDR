#include "core/backends/flex/FlexPdWorker.h"

#include "core/LogManager.h"
#include "core/backends/flex/FlexWaveformStream.h"

#include <QUdpSocket>
#include <QtEndian>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <numbers>

#ifdef Q_OS_LINUX
#include <sys/resource.h>
#endif

namespace AetherSDR {

namespace {

qint64 nowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

float beFloat(const unsigned char* p)
{
    const float value = std::bit_cast<float>(qFromBigEndian<quint32>(p));
    return std::isfinite(value) ? value : 0.0f;
}

constexpr qint64 kBlockNs = 1000000000LL * FlexPdWorker::kBlock / FlexPdWorker::kRateHz;
constexpr qint64 kReserveNs = kBlockNs * FlexPdWorker::kReservePackets;
constexpr quint16 kVitaSourcePort = 4993;
constexpr int kReceiveBufferBytes = 1 << 20;   // §7.1 X10

} // namespace

// RAW hands over both sidebands of the slice as I/Q and expects audio back. One
// side of it, picked by a complex band-pass, is what USB or LSB would play. The
// radio leaves the slice's filter to the waveform: it ignores `filt` here.
struct FlexPdWorker::Receiver {
    static constexpr int kTaps = 511;
    std::array<std::complex<float>, kTaps> taps{};
    std::array<std::complex<float>, kTaps> history{};
    int at{0};

    Receiver(int lowHz, int highHz)
    {
        const double half = double(highHz - lowHz) / 2 / kRateHz;
        const double center = double(highHz + lowHz) / 2 / kRateHz;
        const double turn = 2 * std::numbers::pi;
        double sum = 0;
        std::array<double, kTaps> low{};
        for (int n = 0; n < kTaps; ++n) {
            const int m = n - kTaps / 2;
            const double sinc = m == 0 ? 2 * half : std::sin(turn * half * m) / (std::numbers::pi * m);
            low[n] = sinc * (0.42 - 0.5 * std::cos(turn * n / (kTaps - 1))
                             + 0.08 * std::cos(2 * turn * n / (kTaps - 1)));
            sum += low[n];
        }
        for (int n = 0; n < kTaps; ++n) {
            taps[n] = std::complex<float>(std::polar(low[n] / sum, turn * center * (n - kTaps / 2)));
        }
    }

    float step(std::complex<float> x)
    {
        history[at] = x;
        float sum = 0;
        int k = at;
        for (int n = 0; n < kTaps; ++n) {
            sum += taps[n].real() * history[k].real() - taps[n].imag() * history[k].imag();
            k = k == 0 ? kTaps - 1 : k - 1;
        }
        at = (at + 1) % kTaps;
        return sum;
    }
};

FlexPdWorker::FlexPdWorker() = default;
FlexPdWorker::~FlexPdWorker() { close(); }

quint16 FlexPdWorker::open(const QHostAddress& radio, const QHostAddress& local, quint16 port)
{
    if (m_thread.joinable() || radio.isNull()) { return 0; }
    m_port = -1;
    m_running = true;
    m_thread = std::thread([this, radio, local, port] { run(radio, local, port); });
    m_port.wait(-1);
    const int result = m_port.load();
    if (result == 0) { close(); }
    return quint16(result);
}

void FlexPdWorker::close()
{
    unkey(false);
    m_running = false;
    if (m_thread.joinable()) { m_thread.join(); }
}

void FlexPdWorker::setStreams(quint32 rxIn, quint32 txIn)
{
    m_rxIn = rxIn;
    m_txIn = txIn;
}

bool FlexPdWorker::configure(const DesktopPd::Live& live)
{
    if (m_key.load()) { return false; }
    const std::lock_guard lock(m_mutex);
    m_wanted = live;
    return true;
}

void FlexPdWorker::forget() { m_forget = true; }
void FlexPdWorker::setLearning(bool on) { m_learning = on; }

void FlexPdWorker::setReceiveFilter(int lowHz, int highHz)
{
    constexpr int kMost = kRateHz / 2 - 200;
    lowHz = std::clamp(lowHz, -kMost, kMost - 50);
    highHz = std::clamp(highHz, lowHz + 50, kMost);
    const std::lock_guard lock(m_mutex);
    m_wantedFilter = {lowHz, highHz};
}

void FlexPdWorker::key(quint64 session)
{
    m_clean = false;
    m_key = session;
}

void FlexPdWorker::unkey(bool clean)
{
    const std::lock_guard lock(m_sending);
    if (m_key.load()) {
        m_clean = clean;
        m_key = 0;
    }
}

void FlexPdWorker::submitAudio(std::span<const float> mono)
{
    for (const float sample : mono) {
        m_filling[m_filled++] = sample;
        if (m_filled == kBlock) {
            m_audio.push(Audio(m_filling));
            m_filled = 0;
        }
    }
}

void FlexPdWorker::submitFeedback(std::span<const float> iq, double fullScale, bool gap)
{
    if (!m_key.load() || !(fullScale > 0)) { return; }
    const float scale = float(1.0 / fullScale);
    gap = m_gap.exchange(false) || gap;
    for (size_t i = 0; i + 1 < iq.size();) {
        Feedback block;
        block.gap = std::exchange(gap, false);
        for (; i + 1 < iq.size() && block.count < int(block.iq.size()); i += 2) {
            block.iq[block.count++] = {iq[i] * scale, iq[i + 1] * scale};
        }
        if (!m_feedback.push(std::move(block))) {
            m_gap = true;   // the next one says so
            return;
        }
    }
}

FlexPdWorker::Status FlexPdWorker::status() const
{
    const std::lock_guard lock(m_mutex);
    return m_published;
}

void FlexPdWorker::run(QHostAddress radio, QHostAddress local, quint16 wanted)
{
#ifdef Q_OS_LINUX
    // As far as the system allows it without privileges. Refused is fine.
    (void)setpriority(PRIO_PROCESS, 0, -11);
#endif
    QUdpSocket socket;
    const bool bound = socket.bind(local, wanted, QUdpSocket::DefaultForPlatform);
    if (bound) {
        socket.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, kReceiveBufferBytes);
    } else {
        qCWarning(lcProtocol) << "AetherPD: no UDP port:" << socket.errorString();
    }
    m_radio = radio;
    m_receiver = std::make_unique<Receiver>(100, 2800);
    m_port = bound ? socket.localPort() : 0;
    m_port.notify_one();
    std::array<char, 4096> buffer;
    qint64 keepaliveNs = 0;
    while (bound && m_running) {
        // A firewall on this computer lets the radio's packets in as answers, as
        // in PanadapterStream::sendLanKeepalive().
        if (const qint64 now = nowNs(); now >= keepaliveNs) {
            keepaliveNs = now + 5000000000;
            (void)socket.writeDatagram("\0", 1, m_radio, kVitaSourcePort);
        }
        applyConfiguration();
        followKey();
        if (!socket.hasPendingDatagrams()) { (void)socket.waitForReadyRead(10); }
        while (m_running && socket.hasPendingDatagrams()) {
            QHostAddress sender;
            const qint64 size = socket.readDatagram(buffer.data(), buffer.size(), &sender);
            const qint64 arrival = nowNs();
            // The port is open to the network and a stream id is no secret.
            if (size > 0 && sender.isEqual(m_radio, QHostAddress::ConvertV4MappedToIPv4)) {
                followKey();
                onDatagram(socket, {reinterpret_cast<const unsigned char*>(buffer.data()), size_t(size)},
                           arrival);
            }
        }
        drainFeedback();
        publish();
    }
    m_pd.stop();
}

void FlexPdWorker::applyConfiguration()
{
    std::optional<DesktopPd::Live> wanted;
    std::optional<std::pair<int, int>> filter;
    {
        const std::lock_guard lock(m_mutex);
        filter = std::exchange(m_wantedFilter, {});
        if (!m_session) { wanted = std::exchange(m_wanted, {}); }
    }
    if (filter) {
        auto next = std::make_unique<Receiver>(filter->first, filter->second);
        next->history = m_receiver->history;
        next->at = m_receiver->at;
        m_receiver = std::move(next);
    }
    if (!wanted) { return; }
    m_pd.stop();
    m_live = *wanted;
    m_open = m_pd.startLive(m_live);
    if (!m_open && m_live.learn) {
        // The modulator is needed whether or not anything can be corrected.
        m_live.learn = false;
        m_live.txMinusCenterHz = 0;
        m_open = m_pd.startLive(m_live);
    }
    if (!m_open) { qCWarning(lcProtocol) << "AetherPD: the corrector is in use elsewhere"; }
}

void FlexPdWorker::followKey()
{
    if (m_forget.exchange(false)) { m_pd.forget(); }
    m_pd.setLearning(m_live.learn && m_learning.load());
    const quint64 key = m_key.load();
    if (key == m_session) { return; }
    if (m_session) {
        m_pd.endKey(m_clean.load());
        m_session = 0;
        m_status.keyed = false;
    }
    if (!key || !m_open || !m_pd.beginKey(key)) { return; }
    m_session = key;
    m_primed = false;
    m_lastRequestNs = 0;
    Audio audio;
    while (m_audio.pop(audio)) { }       // said before the key
    Feedback feedback;
    while (m_feedback.pop(feedback)) { }
    const quint64 rx = m_status.rxPackets;
    m_status = {};
    m_status.rxPackets = rx;
    m_status.keyed = true;
}

bool FlexPdWorker::nextAudio(Audio& audio)
{
    if (source) {
        source(audio);
        return true;
    }
    // The sound card and the radio do not share a clock. What piles up is cut
    // back at once, so that the delay stays short.
    constexpr size_t kMostBlocks = 24;
    if (m_audio.size() > kMostBlocks) {
        while (m_audio.size() > kMostBlocks / 3 && m_audio.pop(audio)) { }
    }
    return m_audio.pop(audio);
}

void FlexPdWorker::onDatagram(QUdpSocket& socket, std::span<const unsigned char> data, qint64 arrivalNs)
{
    using Stream = FlexWaveformStream;
    Stream::VitaHeader header;
    if (!Stream::parseHeader(reinterpret_cast<const char*>(data.data()), int(data.size()), header)) { return; }
    const quint32 txIn = m_txIn.load();
    const quint32 rxIn = m_rxIn.load();
    if (txIn && header.streamId == txIn) {
        answer(socket, arrivalNs);
    } else if (rxIn && header.streamId == rxIn) {
        ++m_status.rxPackets;
        std::array<std::complex<float>, 512> out;
        const int pairs = std::min<int>(header.payloadBytes / 8, int(out.size()));
        for (int i = 0; i < pairs; ++i) {
            const unsigned char* p = data.data() + header.payloadOffset + i * 8;
            // The radio sends the conjugate (§7.1 X2).
            const float audio = m_receiver->step({beFloat(p), -beFloat(p + 4)});
            out[i] = {audio, audio};
        }
        (void)send(socket, rxIn, m_rxCount, std::span(out).first(pairs));
    } else if (other) {
        other(data, arrivalNs);
    }
}

void FlexPdWorker::answer(QUdpSocket& socket, qint64 arrivalNs)
{
    if (!m_session) { return; }
    if (m_lastRequestNs) {
        m_status.worstGapMs = std::max(m_status.worstGapMs, double(arrivalNs - m_lastRequestNs) / 1e6);
    }
    m_lastRequestNs = arrivalNs;
    drainFeedback();
    Audio audio{};
    if (!nextAudio(audio)) {
        audio.fill(0);
        ++m_status.emptyBlocks;
    }
    for (float& sample : audio) {
        sample = std::isfinite(sample) ? std::clamp(sample, -1.0f, 1.0f) : 0.0f;
    }
    DesktopPd::SampleBlock drive;
    if (!m_pd.process(m_session, arrivalNs, audio, drive)) {
        drive.iq.fill({});   // a fault in the corrector is silence, not a stuck carrier
    }
    const std::lock_guard lock(m_sending);
    if (m_key.load() != m_session) { return; }
    const quint32 stream = m_txIn.load();
    if (!m_primed) {
        m_primed = true;
        // Keyed again soon after, the radio still holds some of the last reserve.
        const qint64 held = std::max<qint64>(0, m_lastAnswerNs + kReserveNs - arrivalNs);
        const std::array<std::complex<float>, kBlock> silence{};
        for (qint64 n = (kReserveNs - std::min(held, kReserveNs)) / kBlockNs; n > 0; --n) {
            (void)send(socket, stream, m_txCount, silence);
        }
    }
    if (send(socket, stream, m_txCount, drive.iq)) { ++m_status.txPackets; }
    m_lastAnswerNs = nowNs();
    m_status.worstAnswerMs = std::max(m_status.worstAnswerMs, double(m_lastAnswerNs - arrivalNs) / 1e6);
    for (const auto& sample : drive.iq) {
        m_status.peakDrive = std::max(m_status.peakDrive, double(std::abs(sample)));
    }
    if (sent) { sent(drive); }
}

bool FlexPdWorker::send(QUdpSocket& socket, quint32 stream, int& count,
                        std::span<const std::complex<float>> pairs)
{
    using namespace std::chrono;
    const auto now = system_clock::now().time_since_epoch();
    const auto whole = duration_cast<seconds>(now);
    const auto picos = quint64(duration_cast<nanoseconds>(now - whole).count()) * 1000;
    const QByteArray packet = FlexWaveformStream::buildComplexPacket(stream, count++, quint64(whole.count()),
                                                                     picos, pairs);
    const bool sent = socket.writeDatagram(packet, m_radio, FlexWaveformStream::kVitaOutPort) == packet.size();
    if (!sent) { ++m_status.sendErrors; }
    return sent;
}

void FlexPdWorker::drainFeedback()
{
    Feedback block;
    while (m_feedback.pop(block)) {
        if (!m_session) { continue; }
        m_status.feedbackGaps += block.gap ? 1 : 0;
        m_pd.feedbackIq(std::span(block.iq).first(size_t(block.count)), block.gap);
    }
}

void FlexPdWorker::publish()
{
    const qint64 now = nowNs();
    if (now - m_publishedNs < 50000000) { return; }
    m_publishedNs = now;
    m_status.pd = m_pd.status();
    const std::lock_guard lock(m_mutex);
    m_published = m_status;
}

} // namespace AetherSDR
