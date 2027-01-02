#include "LocalDisplay.h"
#include "DisplayMapping.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QUuid>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace AetherSDR::control::display {
namespace {
constexpr int kHeader = 128;
constexpr int kControl = 256;
constexpr int kSlots = 3;
constexpr quint64 kVersion = 1;
constexpr quint64 kEmptyPin = 3;
constexpr qint64 kSecond = 1'000'000'000;
constexpr quint64 kSequenceLimit = (quint64{1} << 62) - 1;

enum Word : int {
    Status = 64, Claimed = 72, Spectrum = 128, Waterfall = 192,
    Pin = 8, Epoch = 16
};
int token(Plane p) { return p == Plane::Spectrum ? Spectrum : Waterfall; }

qint64 nowMs()
{
    QElapsedTimer clock;
    clock.start();
    return clock.msecsSinceReference();
}

template<class T>
T get(const char* bytes, int offset)
{
    T value;
    std::memcpy(&value, bytes + offset, sizeof(value));
    return value;
}
template<class T>
void put(char* bytes, int offset, T value)
{
    std::memcpy(bytes + offset, &value, sizeof(value));
}

QString randomId()
{
    return QUuid::createUuid().toString(QUuid::Id128);
}

bool valid(const Frame& f)
{
    return f.source && f.sequence && f.publishedMs >= 0
        && static_cast<quint32>(f.level) <= static_cast<quint32>(Level::Intensity)
        && std::isfinite(f.lowMhz) && std::isfinite(f.highMhz)
        && (!f.boundsKnown || (f.highMhz > f.lowMhz && std::abs(f.lowMhz) <= 1e10
                                && std::abs(f.highMhz) <= 1e10))
        && std::isfinite(f.minDbm) && std::isfinite(f.maxDbm)
        && (!f.scaleGeneration || f.minDbm < f.maxDbm)
        && std::all_of(f.samples.begin(), f.samples.end(), [](float v) { return std::isfinite(v); });
}

void encode(char* slot, const Frame& f)
{
    put(slot, 0, f.sequence);
    put(slot, 8, f.source);
    put(slot, 16, f.geometry);
    put(slot, 24, f.emittedNs);
    put(slot, 32, f.publishedMs);
    put(slot, 40, f.lowMhz);
    put(slot, 48, f.highMhz);
    put(slot, 56, f.scaleGeneration);
    put(slot, 64, f.minDbm);
    put(slot, 68, f.maxDbm);
    put(slot, 72, f.timecode);
    put(slot, 76, f.black.value_or(0));
    put(slot, 80, static_cast<quint32>(f.samples.size()));
    put(slot, 84, static_cast<quint32>(f.level));
    const quint32 flags = (f.boundsKnown ? 1 : 0) | (f.coherent ? 2 : 0) | (f.black ? 4 : 0);
    put(slot, 88, flags);
    std::memcpy(slot + kHeader, f.samples.data(), f.samples.size_bytes());
}

std::optional<Frame> decode(const char* slot, int capacity, quint64 sequence)
{
    const quint32 count = get<quint32>(slot, 80);
    const quint32 flags = get<quint32>(slot, 88);
    if (!count || count > static_cast<quint32>(capacity) || flags > 7
        || get<quint64>(slot, 0) != sequence) { return {}; }
    Frame f;
    f.sequence = sequence;
    f.source = get<quint64>(slot, 8);
    f.geometry = get<quint64>(slot, 16);
    f.emittedNs = get<qint64>(slot, 24);
    f.publishedMs = get<qint64>(slot, 32);
    f.lowMhz = get<double>(slot, 40);
    f.highMhz = get<double>(slot, 48);
    f.scaleGeneration = get<quint64>(slot, 56);
    f.minDbm = get<float>(slot, 64);
    f.maxDbm = get<float>(slot, 68);
    f.timecode = get<quint32>(slot, 72);
    if (flags & 4) { f.black = get<quint32>(slot, 76); }
    f.boundsKnown = flags & 1;
    f.coherent = flags & 2;
    f.level = static_cast<Level>(get<quint32>(slot, 84));
    f.samples = {reinterpret_cast<const float*>(slot + kHeader), count};
    if (!valid(f)) { return {}; }
    return f;
}
} // namespace

bool Format::valid() const
{
    return (!capacity && !fps) || (capacity > 0 && capacity <= 65535 && fps > 0 && fps <= 60);
}
int Format::stride() const
{
    return valid() && capacity ? (kHeader + 4 * capacity + 63) & ~63 : 0;
}
quint64 Format::bandwidth() const { return quint64(stride()) * fps; }
Format Limits::forPlane(Plane p) const { return p == Plane::Spectrum ? spectrum : waterfall; }
bool Limits::valid() const
{
    return spectrum.valid() && waterfall.valid() && (spectrum.capacity || waterfall.capacity);
}
quint64 Limits::bytes() const
{
    return Mapping::rounded(kHeader + kSlots * (spectrum.stride() + waterfall.stride()))
         + Mapping::rounded(kControl);
}
quint64 Limits::bandwidth() const { return spectrum.bandwidth() + waterfall.bandwidth(); }

bool Rate::due(qint64 now, int fps)
{
    if (fps < 1 || fps > 60 || now < 0 || now < m_previous) { return false; }
    // The one-tick allowance absorbs truncation of a non-integral nanosecond period.
    if (m_previous < 0 || now - m_previous >= (2 * kSecond + fps - 1) / fps) {
        m_credit = kSecond + fps;
    } else {
        m_credit = std::min(2 * kSecond, m_credit + (now - m_previous) * fps);
    }
    m_previous = now;
    if (m_credit < kSecond) { return false; }
    m_credit -= kSecond;
    return true;
}

struct Memory {
    Mapping payload;
    Mapping control;
    Limits limits;
    QString id;
    QString nonce;
    std::atomic<bool> connected{true};

    CursorWord word(int offset) const
    {
        return CursorWord(*reinterpret_cast<quint64*>(control.data() + offset));
    }
    char* slot(Plane p, unsigned index) const
    {
        const int start = p == Plane::Spectrum ? 0 : kSlots * limits.spectrum.stride();
        return payload.data() + kHeader + start + index * limits.forPlane(p).stride();
    }
    bool open(const QString& endpoint)
    {
        const bool create = !endpoint.isEmpty();
        const QString suffix = id.left(24);
        if (!limits.valid() || id.size() != 32 || nonce.size() != 32
            || QByteArray::fromHex(id.toLatin1()).toHex() != id.toLatin1()
            || QByteArray::fromHex(nonce.toLatin1()).toHex() != nonce.toLatin1()
            || !payload.map("add" + suffix, limits.bytes() - Mapping::rounded(kControl), create, endpoint)
            || !control.map("adc" + suffix, Mapping::rounded(kControl), true, endpoint)) { return false; }
        char header[64]{};
        std::memcpy(header, "ADSP", 4);
        put(header, 4, quint32(kVersion));
        std::memcpy(header + 8, QByteArray::fromHex(id.toLatin1()).constData(), 16);
        std::memcpy(header + 24, QByteArray::fromHex(nonce.toLatin1()).constData(), 16);
        put(header, 40, quint32(limits.spectrum.capacity));
        put(header, 44, quint32(limits.waterfall.capacity));
        put(header, 48, quint32(limits.spectrum.fps));
        put(header, 52, quint32(limits.waterfall.fps));
        put(header, 56, limits.bytes());
        if (create) {
            std::memcpy(payload.data(), header, sizeof(header));
            std::memcpy(control.data(), header, sizeof(header));
            for (int offset = Status; offset < kControl; offset += 8) {
                std::construct_at(reinterpret_cast<quint64*>(control.data() + offset), quint64{0});
            }
            word(Spectrum + Pin).store(kEmptyPin);
            word(Waterfall + Pin).store(kEmptyPin);
            return true;
        }
        quint64 empty = 0;
        return !std::memcmp(header, payload.data(), sizeof(header))
            && !std::memcmp(header, control.data(), sizeof(header))
            && word(Status).load() == quint64(State::Pending)
            && word(Claimed).compare_exchange_strong(empty, 1);
    }
};

Writer::Writer() = default;
Writer::~Writer() { retire(); }

bool Writer::create(const QString& endpoint, const Limits& limits)
{
    if (endpoint.isEmpty() || m_memory || !limits.valid()) { return false; }
    auto memory = std::make_unique<Memory>();
    memory->id = randomId();
    memory->nonce = randomId();
    memory->limits = limits;
    if (!memory->open(endpoint)) { return false; }
    m_memory = std::move(memory);
    return true;
}

QJsonObject Writer::descriptor() const
{
    if (!m_memory) { return {}; }
    const Limits& limits = m_memory->limits;
    return {{"version", int(kVersion)}, {"binding", m_memory->id}, {"nonce", m_memory->nonce},
            {"spectrumBins", limits.spectrum.capacity}, {"spectrumHz", limits.spectrum.fps},
            {"waterfallBins", limits.waterfall.capacity}, {"waterfallHz", limits.waterfall.fps},
            {"cursorBytes", qint64(Mapping::rounded(kControl))},
            {"bytes", qint64(limits.bytes())}};
}

bool Writer::activate()
{
    if (!m_memory || m_state != State::Pending || m_memory->word(Claimed).load() != 1
        || !m_memory->payload.unlinkName() || !m_memory->control.unlinkName()) { return false; }
    m_state = State::Live;
    m_memory->word(Status).store(quint64(m_state));
    return true;
}

void Writer::retire()
{
    if (m_memory && (m_state == State::Live || m_state == State::Pending)) {
        m_state = State::Retired;
        m_memory->word(Status).store(quint64(m_state));
    }
}

State Writer::state() const { return m_state; }

void Writer::invalidate()
{
    if (!m_memory) { return; }
    for (const Plane plane : {Plane::Spectrum, Plane::Waterfall}) {
        m_memory->word(token(plane) + Epoch).store(m_tracks[unsigned(plane)].published);
        m_memory->word(token(plane)).store(0);
    }
}

bool Writer::publish(Plane plane, Frame f, qint64 now)
{
    if (m_state != State::Live || unsigned(plane) >= 2) { return false; }
    const Format format = m_memory->limits.forPlane(plane);
    if (!format.capacity || f.samples.empty()) { return false; }
    if (f.samples.size() > size_t(format.capacity)) {
        m_state = State::Oversize;
        m_memory->word(Status).store(quint64(m_state));
        return false;
    }
    Track& track = m_tracks[unsigned(plane)];
    if (track.published >= kSequenceLimit || track.offered == std::numeric_limits<quint64>::max()) {
        retire();
        return false;
    }
    f.source = ++track.offered;
    f.sequence = track.published + 1;
    f.publishedMs = nowMs();
    // Skip the sample scan on early arrivals. Only a valid frame spends credit.
    const Rate previous = track.rate;
    if (!track.rate.due(now, format.fps)) { return false; }
    if (!valid(f)) {
        track.rate = previous;
        return false;
    }

    const int offset = token(plane);
    const quint64 pinned = m_memory->word(offset + Pin).load();
    if (pinned > kEmptyPin) {
        retire();
        return false;
    }
    unsigned next = (track.slot + 1) % kSlots;
    if (next == pinned) { next = (next + 1) % kSlots; }
    encode(m_memory->slot(plane, next), f);
    track.slot = next;
    track.published = f.sequence;
    m_memory->word(offset + 24).store(quint64(f.publishedMs));
    m_memory->word(offset).store((track.published << 2) | next);
    return true;
}

View::View(std::shared_ptr<Memory> memory, Plane plane, Frame frame)
    : m_memory(std::move(memory)), m_plane(plane), m_frame(frame) {}
View::View(View&& other) noexcept
    : m_memory(std::move(other.m_memory)), m_plane(other.m_plane),
      m_frame(std::exchange(other.m_frame, Frame{})) {}
View::~View()
{
    if (m_memory) { m_memory->word(token(m_plane) + Pin).store(kEmptyPin); }
}
bool View::current() const
{
    return m_memory && m_memory->connected.load()
        && m_memory->word(Status).load() == quint64(State::Live)
        && m_memory->word(token(m_plane) + Epoch).load() < m_frame.sequence;
}

Reader::~Reader() { detach(); }
void Reader::detach()
{
    if (m_memory) { m_memory->connected.store(false); }
    m_memory.reset();
}
bool Reader::attach(const QJsonObject& d)
{
    if (m_memory || d.value("version").toInt() != kVersion) { return false; }
    auto memory = std::make_shared<Memory>();
    memory->limits = {{d.value("spectrumBins").toInt(-1), d.value("spectrumHz").toInt(-1)},
                      {d.value("waterfallBins").toInt(-1), d.value("waterfallHz").toInt(-1)}};
    memory->id = d.value("binding").toString();
    memory->nonce = d.value("nonce").toString();
    if (!memory->limits.valid() || d.value("bytes").toInteger() != qint64(memory->limits.bytes())
        || d.value("cursorBytes").toInteger() != qint64(Mapping::rounded(kControl))
        || !memory->open({})) { return false; }
    m_memory = std::move(memory);
    m_last[0] = m_last[1] = 0;
    return true;
}

State Reader::state() const
{
    if (!m_memory) { return State::Retired; }
    const quint64 value = m_memory->word(Status).load();
    return value <= quint64(State::Oversize) ? State(value) : State::Retired;
}

std::optional<View> Reader::read(Plane plane)
{
    if (state() != State::Live || unsigned(plane) >= 2) { return {}; }
    const int capacity = m_memory->limits.forPlane(plane).capacity;
    if (!capacity) { return {}; }
    const int offset = token(plane);
    const quint64 publication = m_memory->word(offset).load();
    const quint64 seq = publication >> 2;
    const quint64 index = publication & 3;
    if (seq <= m_last[unsigned(plane)] || index >= kSlots) { return {}; }
    quint64 empty = kEmptyPin;
    auto pin = m_memory->word(offset + Pin);
    if (!pin.compare_exchange_strong(empty, index)) { return {}; }
    // With sequential consistency either the producer sees the pin before reuse
    // or the new publication is visible on this recheck. Never inspect a retired slot.
    if (publication == m_memory->word(offset).load() && state() == State::Live
        && seq > m_memory->word(offset + Epoch).load()) {
        if (auto frame = decode(m_memory->slot(plane, unsigned(index)), capacity, seq)) {
            m_last[unsigned(plane)] = seq;
            return View(m_memory, plane, *frame);
        }
    }
    pin.store(kEmptyPin);
    return {};
}

bool Reader::stale(Plane plane, qint64 expectedPeriodMs) const
{
    if (state() != State::Live || unsigned(plane) >= 2) { return true; }
    const int offset = token(plane);
    const quint64 published = m_memory->word(offset).load();
    if (!published) { return true; }
    const qint64 stamp = qint64(m_memory->word(offset + 24).load());
    const qint64 now = nowMs();
    return stamp < 0 || stamp > now || now - stamp > std::max<qint64>(
        1000, 3 * std::clamp<qint64>(expectedPeriodMs, 1, 60000));
}

} // namespace AetherSDR::control::display
