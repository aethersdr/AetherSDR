#pragma once

#include <QJsonObject>
#include <QString>
#include <QtGlobal>

#include <memory>
#include <optional>
#include <span>

namespace AetherSDR::control::display {

enum class Plane : unsigned { Spectrum, Waterfall };
enum class Level : quint32 { Unspecified, Dbm, Relative, Intensity };
enum class State : quint64 { Pending, Live, Retired, Oversize };

struct Format {
    int capacity = 0;
    int fps = 0;
    bool valid() const;
    int stride() const;
    quint64 bandwidth() const;
};

struct Limits {
    Format spectrum;
    Format waterfall;
    Format forPlane(Plane plane) const;
    bool valid() const;
    quint64 bytes() const;
    quint64 bandwidth() const;
};

struct Frame {
    quint64 sequence = 0;
    quint64 source = 0;
    quint64 geometry = 0;
    qint64 emittedNs = 0;
    qint64 publishedMs = 0;
    double lowMhz = 0;
    double highMhz = 0;
    Level level = Level::Unspecified;
    bool boundsKnown = false;
    bool coherent = false;
    std::optional<quint32> black;
    quint32 timecode = 0;
    quint64 scaleGeneration = 0;
    float minDbm = 0;
    float maxDbm = 0;
    std::span<const float> samples;
};

class Rate {
public:
    bool due(qint64 nowNs, int fps);
private:
    qint64 m_previous = -1;
    qint64 m_credit = 0;
};

struct Memory;

// One acquisition thread per reader. A lease keeps both views mapped across teardown.
class View final {
public:
    ~View();
    View(const View&) = delete;
    View& operator=(const View&) = delete;
    View(View&& other) noexcept;
    const Frame& frame() const { return m_frame; }
    bool current() const;

private:
    friend class Reader;
    View(std::shared_ptr<Memory> memory, Plane plane, Frame frame);
    std::shared_ptr<Memory> m_memory;
    Plane m_plane;
    Frame m_frame;
};

class Reader final {
public:
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;
    Reader() = default;
    ~Reader();
    bool attach(const QJsonObject& descriptor);
    void detach();
    State state() const;
    std::optional<View> read(Plane plane);
    bool stale(Plane plane, qint64 expectedPeriodMs) const;

private:
    std::shared_ptr<Memory> m_memory;
    quint64 m_last[2]{};
};

class Writer final {
public:
    Writer();
    ~Writer();
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;
    bool create(const QString& endpoint, const Limits& limits);
    QJsonObject descriptor() const;
    bool activate();
    void retire();
    void invalidate();
    State state() const;
    // Source times for pacing come from the owner's local monotonic clock.
    bool publish(Plane plane, Frame frame, qint64 nowNs);
private:
    struct Track {
        Rate rate;
        quint64 offered = 0;
        quint64 published = 0;
        unsigned slot = 2;
    };
    Track m_tracks[2];
    std::unique_ptr<Memory> m_memory;
    State m_state = State::Pending;
};

} // namespace AetherSDR::control::display
