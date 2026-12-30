// Socket-free: rtl_tcp framing, control and the read loop over injected links.
#include "core/backends/rtl/RtlSdrBackend.h"
#include "core/backends/rtl/RtlTcpDevice.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <deque>
#include <memory>
#include <tuple>
#include <vector>

using namespace AetherSDR;
using T = rtl::RtlCaptureTransaction;
using rtl::RtlTcpDevice;
namespace tcp = rtl::tcp;

namespace AetherSDR::rtl {
struct RtlCaptureBackendTestAccess {
    static void start(RtlSdrBackend& backend, std::unique_ptr<RtlSdrWorker::Device> device)
    {
        backend.m_requested.hardware = {100'000'000, 2'400'000, 0, 0, 0, 240};
        const double guard = RtlReceivePipeline::kQualifiedWfmEnabled ? 3000 : 0;
        backend.m_requested.receivers = {{{0, 100'000'000, -100'000, 100'000, 0, guard, guard}, T::Mode::Wfm}};
        backend.startCapture(std::make_unique<RtlSdrWorker>(std::move(device)));
    }
};
}

namespace {
int failures = 0;
void check(bool ok, const char* claim)
{
    if (!ok) { ++failures; std::fprintf(stderr, "FAIL: %s\n", claim); }
}

struct Wire {
    std::vector<std::vector<std::uint8_t>> commands;
    std::deque<std::uint8_t> incoming;
    std::size_t largestRead = 16384;
    bool gone = false;
    bool trickle = false;
    RtlTcpDevice* cancelOnRead = nullptr;
    bool refuseWrites = false;
    std::int64_t now = 0;
};

class FakeLink final : public rtl::RtlTcpLink {
public:
    explicit FakeLink(std::shared_ptr<Wire> wire) : m_wire(std::move(wire)) {}
    void attach(QThread*) override {}
    bool write(const std::uint8_t* bytes, std::size_t size, int) override
    {
        if (m_wire->refuseWrites) { return false; }
        m_wire->commands.emplace_back(bytes, bytes + size);
        return true;
    }
    qint64 read(std::uint8_t* bytes, std::size_t size) override
    {
        if (m_wire->trickle && m_wire->now > 20'000'000'000) { return -1; }
        const std::size_t count = std::min({size, m_wire->largestRead, m_wire->incoming.size()});
        if (count == 0) { return m_wire->gone ? -1 : 0; }
        std::copy_n(m_wire->incoming.begin(), count, bytes);
        m_wire->incoming.erase(m_wire->incoming.begin(), m_wire->incoming.begin() + qsizetype(count));
        if (m_wire->cancelOnRead) { m_wire->cancelOnRead->cancelAsync(); }
        return qint64(count);
    }
    void waitReadable(int timeoutMs) override
    {
        m_wire->now += timeoutMs * std::int64_t(1'000'000);
        if (m_wire->trickle) { m_wire->incoming.push_back(0); }
    }
    std::int64_t nowNs() const override { return m_wire->now; }
private:
    std::shared_ptr<Wire> m_wire;
};

std::unique_ptr<RtlTcpDevice> makeDevice(const std::shared_ptr<Wire>& wire, tcp::Tuner tuner)
{
    return std::make_unique<RtlTcpDevice>(std::make_unique<FakeLink>(wire),
        tcp::Greeting{std::uint32_t(tuner), 29});
}

bool sentCommand(const Wire& wire, std::uint8_t code)
{
    return std::ranges::any_of(wire.commands, [code](const auto& c) { return c[0] == code; });
}

bool applyAll(RtlTcpDevice& device, const T::Hardware& hw)
{
    return device.set(T::Control::DirectSampling, hw.directSampling)
        && device.set(T::Control::SampleRate, hw.sampleRateHz)
        && device.set(T::Control::Ppm, hw.ppm)
        && device.set(T::Control::OffsetTuning, hw.offsetTuning)
        && device.set(T::Control::Center, hw.centerHz)
        && device.set(T::Control::Gain, hw.gainTenths);
}

void framing()
{
    const std::vector<std::uint8_t> good{'R', 'T', 'L', '0', 0, 0, 0, 5, 0, 0, 0, 29};
    const auto greeting = tcp::parseGreeting(good);
    check(greeting && greeting->tuner == 5 && greeting->gainCount == 29, "greeting is big-endian");
    check(!tcp::parseGreeting(std::span(good).first(11)), "a short greeting is refused");
    auto wrong = good; wrong[3] = '1';
    check(!tcp::parseGreeting(wrong), "another protocol's greeting is refused");

    // Split the greeting before a read that also has samples available.
    using State = tcp::GreetingReader::State;
    const auto receive = [](const std::vector<std::uint8_t>& sent) {
        auto wire = std::make_shared<Wire>();
        wire->incoming.assign(sent.begin(), sent.end());
        wire->largestRead = 1;
        FakeLink link(wire);
        tcp::GreetingReader reader;
        State state = State::Incomplete;
        while (state == State::Incomplete && !wire->incoming.empty()) {
            state = reader.readFrom([&link](std::uint8_t* bytes, std::size_t size) {
                return link.read(bytes, size);
            });
            wire->largestRead = 16384; // The second read can include IQ bytes.
        }
        return std::tuple{state, sent.size() - wire->incoming.size(), reader.greeting()};
    };
    auto longer = good; longer.insert(longer.end(), {127, 128});
    const auto [whole, wholeUsed, wholeGreeting] = receive(longer);
    check(whole == State::Complete && wholeUsed == 12 && wholeGreeting && wholeGreeting->gainCount == 29,
          "a greeting in pieces is assembled and the samples behind it are left alone");
    const auto [part, partUsed, partGreeting] = receive({good.begin(), good.begin() + 11});
    check(part == State::Incomplete && !partGreeting, "a partial greeting never counts as a server");
    const auto [http, httpUsed, httpGreeting] = receive({'H', 'T', 'T', 'P'});
    check(http == State::Refused && httpUsed == 1 && !httpGreeting, "another protocol is refused at once");

    using Bytes = std::array<std::uint8_t, 5>;
    check(tcp::encodeCommand(tcp::Command::CenterHz, 146'520'000)
          == Bytes{0x01, 0x08, 0xbb, 0xb7, 0xc0}, "frequency command bytes");
    check(tcp::encodeCommand(tcp::Command::Ppm, -2) == Bytes{0x05, 0xff, 0xff, 0xff, 0xfe},
          "negative ppm travels as two's complement");

    auto mismatch = good;
    mismatch.back() = 7;
    check(std::get<0>(receive(mismatch)) == State::Refused, "a mismatched tuner gain count is refused");
    for (const std::uint8_t tuner : {0, 4}) {
        auto single = good;
        single[7] = tuner;
        single.back() = 1;
        check(std::get<0>(receive(single)) == State::Complete, "stock one-step greeting is accepted");
    }
}

void controls()
{
    const T::Hardware first{146'520'000, 2'400'000, 0, 0, 1, 297};
    auto wire = std::make_shared<Wire>();
    auto device = makeDevice(wire, tcp::Tuner::R820T);
    check(!device->read(), "nothing is reported before every control has been sent");
    check(applyAll(*device, first), "initial controls are delivered");
    check(device->read() == first, "reported hardware is what the server was told");
    check(sentCommand(*wire, 0x09) && sentCommand(*wire, 0x05),
          "initial values are sent even at defaults: another client may have changed them");
    check(!sentCommand(*wire, 0x0a), "an R82xx server never receives the bias-tee alias");
    check(!device->set(T::Control::OffsetTuning, 1) && !sentCommand(*wire, 0x0a),
          "offset tuning is refused on R82xx without reaching the server");

    wire->commands.clear();
    T::Hardware direct = first; direct.directSampling = 2;
    check(applyAll(*device, direct) && sentCommand(*wire, 0x09) && sentCommand(*wire, 0x01),
          "changing direct sampling resends the frequency");

    wire->refuseWrites = true;
    check(!device->set(T::Control::Center, 100'000'000) && !device->read(),
          "an undelivered control is neither applied nor reported");

}

struct Sink {
    RtlTcpDevice* device = nullptr;
    std::vector<std::uint8_t> bytes;
    int blocks = 0;
    int stopAfter = 1;
};
void collect(unsigned char* data, std::uint32_t size, void* context)
{
    auto* sink = static_cast<Sink*>(context);
    sink->bytes.insert(sink->bytes.end(), data, data + size);
    if (++sink->blocks >= sink->stopAfter) { sink->device->cancelAsync(); }
}

// Virtual time: transfers arrive in lumps, blocks must leave evenly.
void pacing()
{
    constexpr std::int64_t kMs = 1'000'000;
    for (const std::uint32_t rate : {250'000u, 1'000'000u, 2'400'000u}) {
        for (const double drift : {0.9998, 1.0, 1.0002}) {
            rtl::RtlTcpPacer pacer;
            pacer.configure(rate);
            const double lumpNs = 1e9 * rtl::RtlTcpPacer::kTransferBytes / (rate * 2.0 * drift);
            const std::int64_t nominal = std::int64_t(rtl::RtlTcpPacer::kBlockBytes * 1e9 / (rate * 2.0));
            std::size_t backlog = 0, peak = 0;
            std::int64_t last = -1, longest = 0;
            int lumps = 0, dry = 0;
            for (std::int64_t now = 0; now < 120'000 * kMs; now += kMs / 2) {
                // Every seventh lump is 120 ms late, like a Wi-Fi retry.
                while (now >= std::int64_t(lumps * lumpNs) + (lumps % 7 == 6 ? 120 * kMs : 0)) {
                    backlog += rtl::RtlTcpPacer::kTransferBytes; ++lumps;
                }
                peak = std::max(peak, backlog);
                std::int64_t wait = 0;
                while ((wait = pacer.waitNs(backlog, now)) == 0) {
                    if (last >= 0) { longest = std::max(longest, now - last); }
                    last = now;
                    backlog -= rtl::RtlTcpPacer::kBlockBytes;
                    pacer.released(backlog, now);
                }
                dry += wait < 0 && last >= 0;
            }
            check(dry == 0, "late lumps never empty the backlog");
            check(longest <= nominal + nominal / 50 + kMs, "blocks leave at an even pace");
            check(peak < std::size_t(rate) * 2 * 2, "clock drift does not grow the backlog");
        }
    }
    rtl::RtlTcpPacer pacer;
    pacer.configure(1'000'000);
    check(pacer.waitNs(pacer.startBytes() - 1, 0) < 0, "playback waits for a full reserve");
    check(pacer.waitNs(pacer.startBytes(), 0) == 0, "playback starts at the reserve");
    check(pacer.waitNs(100, 1) < 0 && pacer.waitNs(pacer.startBytes() - 1, 2) < 0,
          "after running dry the reserve is rebuilt");
}

// An rtl_tcp server behind a network, in virtual time. A sample is 200 while the
// dongle is on the old frequency and 100 on the new one, so a stale byte shows.
struct Server {
    static constexpr std::int64_t kMs = 1'000'000;
    struct Run { std::uint8_t value; std::size_t size; };

    std::int64_t now = 0;
    std::uint32_t rateHz = 2'048'000;       // rtl_tcp's own default until told
    std::uint32_t refusedRateHz = 0;
    std::uint8_t tuned = 200;
    int commandDelayMs = 30;                // network, USB and tuner together
    double networkBytesPerNs = 0.0125;      // 100 Mbit/s
    std::int64_t outageUntil = 0;
    std::vector<std::pair<std::int64_t, std::array<std::uint8_t, 5>>> commands;
    std::vector<Run> transfer;              // filling in the dongle's USB buffer
    double transferBytes = 0;
    std::deque<Run> queued, arrived;        // server and network; client socket
    double credit = 0;
    std::size_t arrivedBytes = 0;

    static std::size_t take(std::deque<Run>& from, std::size_t limit, const auto& sink)
    {
        std::size_t moved = 0;
        while (!from.empty() && moved < limit) {
            const std::size_t count = std::min(limit - moved, from.front().size);
            sink(from.front().value, count);
            moved += count;
            if ((from.front().size -= count) == 0) { from.pop_front(); }
        }
        return moved;
    }
    void step()
    {
        now += kMs / 4;
        for (auto it = commands.begin(); it != commands.end() && it->first <= now; it = commands.erase(it)) {
            const auto& c = it->second;
            const std::uint32_t value = std::uint32_t(c[1]) << 24 | c[2] << 16 | c[3] << 8 | c[4];
            if (c[0] == 1) { tuned = value == 100'000'000 ? 100 : 200; }
            if (c[0] == 2 && value != refusedRateHz) { rateHz = value; }
        }
        const double before = transferBytes;
        transferBytes += rateHz * 2.0 * (kMs / 4) / 1e9;
        const std::size_t added = std::size_t(transferBytes) - std::size_t(before);
        if (transfer.empty() || transfer.back().value != tuned) { transfer.push_back({tuned, 0}); }
        transfer.back().size += added;
        if (transferBytes >= 262144) {
            for (const Run& run : transfer) { queued.push_back(run); }
            transferBytes -= std::floor(transferBytes);
            transfer.clear();
        }
        // The client's socket and kernel hold a few MiB; past that TCP waits.
        if (now >= outageUntil && arrivedBytes < (4u << 20)) {
            credit = queued.empty() ? 0 : credit + networkBytesPerNs * (kMs / 4);
            const std::size_t moved = take(queued, std::size_t(credit), [this](std::uint8_t value, std::size_t count) {
                arrived.push_back({value, count});
            });
            arrivedBytes += moved;
            credit -= double(moved);
        }
    }
    void run(int ms) { for (const std::int64_t end = now + ms * kMs; now < end;) { step(); } }
};

class ServerLink final : public rtl::RtlTcpLink {
public:
    explicit ServerLink(std::shared_ptr<Server> server) : m_server(std::move(server)) {}
    void attach(QThread*) override {}
    bool write(const std::uint8_t* bytes, std::size_t, int) override
    {
        std::array<std::uint8_t, 5> command{};
        std::copy_n(bytes, 5, command.begin());
        m_server->commands.emplace_back(m_server->now + m_server->commandDelayMs * Server::kMs, command);
        return true;
    }
    qint64 read(std::uint8_t* bytes, std::size_t size) override
    {
        const std::size_t count = Server::take(m_server->arrived, size, [&bytes](std::uint8_t value, std::size_t n) {
            bytes = std::fill_n(bytes, n, value);
        });
        m_server->arrivedBytes -= count;
        return qint64(count);
    }
    void waitReadable(int timeoutMs) override
    {
        const std::int64_t end = m_server->now + timeoutMs * Server::kMs;
        do { m_server->step(); } while (m_server->now < end && m_server->arrived.empty());
    }
    std::int64_t nowNs() const override { return m_server->now; }
private:
    std::shared_ptr<Server> m_server;
};

struct Listener {
    RtlTcpDevice* device;
    Server* server;
    std::int64_t until;
    std::size_t oldBytes = 0;
    std::int64_t first = -1;
};
void listen(unsigned char* data, std::uint32_t size, void* context)
{
    auto* listener = static_cast<Listener*>(context);
    if (listener->first < 0) { listener->first = listener->server->now; }
    listener->oldBytes += std::size_t(std::count(data, data + size, std::uint8_t(200)));
    if (listener->server->now >= listener->until) { listener->device->cancelAsync(); }
}

// The samples queued during a retune are as deep as the link was slow, so no
// fixed allowance covers them. None may be played at the new frequency.
void retuning()
{
    struct Case { const char* name; std::uint32_t rate; int pauseMs; double headroom; int delayMs; int outageMs; bool warm; };
    const Case cases[] = {
        {"quiet network", 2'400'000, 5, 5.0, 10, 0, true},
        {"slow DSP preparation", 2'400'000, 600, 3.0, 30, 0, true},
        {"narrow link", 2'400'000, 600, 1.3, 30, 0, true},
        {"Wi-Fi outage across the retune", 2'400'000, 50, 3.0, 30, 400, true},
        {"slow command", 2'400'000, 5, 3.0, 140, 0, true},
        {"1 MS/s", 1'000'000, 300, 2.0, 30, 150, true},
        {"0.25 MS/s", 250'000, 300, 2.0, 30, 150, true},
        {"first tune after connecting", 2'400'000, 200, 3.0, 30, 0, false},
        {"first tune at 0.25 MS/s", 250'000, 200, 3.0, 30, 0, false},
        {"first tune over a slow VPN", 250'000, 5, 1.5, 140, 0, false},
    };
    for (const Case& c : cases) {
        auto server = std::make_shared<Server>();
        RtlTcpDevice device(std::make_unique<ServerLink>(server), {5, 29});
        T::Hardware hw{c.warm ? 146'520'000u : 100'000'000u, c.rate, 0, 0, 0, 297};
        server->networkBytesPerNs = c.rate * 2.0 * c.headroom / 1e9;
        server->commandDelayMs = c.delayMs;
        server->run(500);
        if (c.warm) {
            applyAll(device, hw);
            device.resetBuffer();
            Listener before{&device, server.get(), server->now + 4000 * Server::kMs};
            device.readAsync(listen, &before);
            check(before.oldBytes > 0, "the old frequency is heard before the retune");
            hw.centerHz = 100'000'000;
        }
        if (c.outageMs) { server->outageUntil = server->now + c.outageMs * Server::kMs; }
        const std::int64_t retuned = server->now;
        applyAll(device, hw);
        server->run(c.pauseMs);
        device.resetBuffer();
        Listener after{&device, server.get(), server->now + 4000 * Server::kMs};
        const int ended = device.readAsync(listen, &after);
        if (after.oldBytes != 0 || ended != RtlTcpDevice::Cancelled) {
            std::fprintf(stderr, "  case '%s': %zu old bytes, result %d\n", c.name, after.oldBytes, ended);
        }
        check(ended == RtlTcpDevice::Cancelled && after.first > 0, "samples resume after a retune");
        check(after.oldBytes == 0, "no old sample is played at the new frequency");
        // Command delay, reserve, and one transfer of misalignment either side.
        const double transferMs = 262144e3 / (c.rate * 2.0);
        const double bound = c.pauseMs + c.outageMs + RtlTcpDevice::kCommandDelayMs
            + rtl::RtlTcpPacer::kMarginMs + 4 * transferMs + 50 + (c.headroom < 1.5 ? 1000 : 0)
            + (c.warm ? 0 : 4000);     // the server's default rate has to drain first
        check(double(after.first - retuned) / Server::kMs < bound, "the gap after a retune stays short");
    }
}

void tricklingServer()
{
    auto wire = std::make_shared<Wire>();
    wire->trickle = true;
    auto trickle = makeDevice(wire, tcp::Tuner::R820T);
    applyAll(*trickle, {100'000'000, 1'000'000, 0, 0, 0, 297});
    trickle->resetBuffer();
    Sink sink{trickle.get()};
    trickle->readAsync(collect, &sink);
    check(trickle->linkStatus().rateMismatch == -1 && sink.blocks == 0, "trickle is detected before playback");
}

void stream()
{
    auto wire = std::make_shared<Wire>();
    auto device = makeDevice(wire, tcp::Tuner::R820T);
    applyAll(*device, {146'520'000, 2'400'000, 0, 0, 0, 297});
    // I bytes are even and Q bytes odd, so any slip in pairing is visible.
    const auto feed = [&wire](std::size_t from, std::size_t to) {
        for (std::size_t i = from; i < to; ++i) { wire->incoming.push_back(i % 2 ? 1 : 2); }
    };
    wire->largestRead = 1447;   // odd, like a TCP segment boundary
    const std::size_t block = rtl::RtlTcpPacer::kBlockBytes;
    rtl::RtlTcpPacer pacer;
    pacer.configure(2'400'000);

    // Stall before the first byte so no sample clock has started.
    device->resetBuffer();
    Sink partial{device.get()};
    check(device->readAsync(collect, &partial) == RtlTcpDevice::Stalled && partial.blocks == 0
          && wire->now < (RtlTcpDevice::kStallTimeoutMs + 100) * std::int64_t(1'000'000),
          "a silent server is reported as stalled");

    // Interrupt a live stream on an odd byte, then retune.
    feed(0, 1001);
    wire->cancelOnRead = device.get();
    check(device->readAsync(collect, &partial) == RtlTcpDevice::Cancelled, "interrupted mid-block");
    wire->cancelOnRead = nullptr;
    device->set(T::Control::Center, 147'000'000);
    device->resetBuffer();
    feed(1001, 1001 + 2 * pacer.startBytes());
    // Advance virtual time by the duration of the samples just supplied.
    wire->now += std::int64_t(pacer.startBytes()) * 1'000'000'000 / 2'400'000;
    Sink resumed{device.get()};
    check(device->readAsync(collect, &resumed) == RtlTcpDevice::Cancelled && resumed.blocks == 1,
          "a cancelled read is not an error");
    bool paired = resumed.bytes.size() == block;
    for (std::size_t i = 0; i < resumed.bytes.size(); ++i) { paired &= resumed.bytes[i] == (i % 2 ? 1 : 2); }
    check(paired, "I and Q keep their places across an interrupted block");

    device->set(T::Control::Gain, 197);
    device->set(T::Control::Ppm, 2);
    device->resetBuffer();
    const auto changed = wire->now;
    Sink adjusted{device.get()};
    check(device->readAsync(collect, &adjusted) == RtlTcpDevice::Cancelled
          && adjusted.blocks == 1 && wire->now - changed < 10'000'000,
          "gain and correction preserve queued audio without a new reserve");

    wire->incoming.clear(); wire->gone = true;
    Sink none{device.get()};
    const int ended = device->readAsync(collect, &none);
    check(ended == RtlTcpDevice::ServerGone, "a closed connection ends the read");
    device->releaseReader();
    check(!device->set(T::Control::Center, 1) && !device->resetBuffer(), "a released device refuses work");
}

// A server that stops taking bytes: every write waits as long as it is allowed.
struct Stall {
    std::atomic<bool> stalled{false};
    std::atomic<bool> gone{false};
    std::atomic<int> writes{0};
    std::atomic<int> waitedMs{0};
    int slowMs = 0;         // each write succeeds, but only after this long
};
class StallLink final : public rtl::RtlTcpLink {
public:
    explicit StallLink(std::shared_ptr<Stall> state) : m_state(std::move(state)) { m_clock.start(); }
    void attach(QThread*) override {}
    bool write(const std::uint8_t*, std::size_t, int timeoutMs) override
    {
        ++m_state->writes;
        if (m_state->gone) { return false; }
        if (!m_state->stalled) { return true; }
        const bool slow = m_state->slowMs > 0 && m_state->slowMs < timeoutMs;
        const int waitMs = slow ? m_state->slowMs : timeoutMs;
        m_state->waitedMs += waitMs;
        QThread::msleep(static_cast<unsigned long>(waitMs));
        return slow;
    }
    qint64 read(std::uint8_t* bytes, std::size_t size) override
    {
        if (m_state->gone) { return -1; }
        if (m_state->stalled) { return 0; }
        const std::int64_t due = m_clock.nsecsElapsed() * 48 / 10'000;
        const std::size_t count = std::min(size, std::size_t(std::max<std::int64_t>(0, due - m_sent)) & ~std::size_t(1));
        std::fill_n(bytes, count, std::uint8_t(130));
        m_sent += std::int64_t(count);
        return qint64(count);
    }
    void waitReadable(int timeoutMs) override { QThread::msleep(static_cast<unsigned long>(timeoutMs)); }
    std::int64_t nowNs() const override { return m_clock.nsecsElapsed(); }
private:
    std::shared_ptr<Stall> m_state;
    QElapsedTimer m_clock;
    std::int64_t m_sent = 0;
};

template<class Predicate> bool waitFor(Predicate predicate, qint64 boundMs)
{
    QElapsedTimer timer; timer.start();
    while (!predicate() && timer.elapsed() < boundMs) {
        QCoreApplication::processEvents(); QThread::msleep(1);
    }
    return predicate();
}

// The real backend and worker. ~RtlSdrWorker() aborts the program when its
// thread outlives about 5 s, so a dead server must not hold it that long.
void deadServerDuringRetune(bool gone, int slowMs)
{
    auto state = std::make_shared<Stall>();
    state->slowMs = slowMs;
    rtl::RtlSdrBackend backend;
    int errors = 0;
    QObject::connect(&backend, &rtl::RtlSdrBackend::connectionError, [&errors] { ++errors; });
    rtl::RtlCaptureBackendTestAccess::start(backend,
        std::make_unique<RtlTcpDevice>(std::make_unique<StallLink>(state), tcp::Greeting{5, 29}));
    check(waitFor([&] { return backend.isConnected(); }, 20'000), "the fixture connects");
    if (!backend.isConnected()) { return; }
    const int before = state->writes;
    state->stalled = !gone;
    state->gone = gone;
    // Gain takes three commands, and a refused change is rolled back.
    backend.setPanRfGain(QStringLiteral("0xe1000000"), 10);
    check(waitFor([&] { return state->writes > before || errors > 0; }, 3000), "the change reaches the link or fails");
    if (gone) {
        check(waitFor([&] { return errors > 0 && !backend.isConnected(); }, 3000),
              "losing the server during a change ends the session with an error");
        return;
    }
    QElapsedTimer stopping; stopping.start();
    backend.disconnectRadio();
    check(stopping.elapsed() < 2500, "disconnecting from a stalled server stays well inside the worker's limit");
    check(state->waitedMs <= RtlTcpDevice::kWriteBudgetMs, "all writes of one change share one time limit");
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    framing();
    controls();
    pacing();
    retuning();
    tricklingServer();
    stream();
    deadServerDuringRetune(/*gone=*/false, 0);
    deadServerDuringRetune(/*gone=*/false, 300);
    deadServerDuringRetune(/*gone=*/true, 0);
    std::printf("rtl_tcp device: %d failures\n", failures);
    return failures ? 1 : 0;
}
