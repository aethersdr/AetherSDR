#pragma once

#include "core/control/SpectrumFrameTap.h"
#include <QJsonObject>

#include <deque>
#include <optional>

namespace AetherSDR::control {

struct RemoteView {
    int spectrumHz = 30;
    int waterfallHz = 30;
    int bins = 8192;
    int samples = 16384;
    bool peak = false;

    bool operator==(const RemoteView&) const = default;
    bool valid() const;
    int memory() const;
    qint64 bytesPerSecond() const;
    QJsonObject json() const;
    static std::optional<RemoteView> parse(const QJsonObject& object);
    static std::optional<RemoteView> fromEnvironment();
};

struct RemoteDisplayFrame {
    static constexpr int kMaxBins = 65504;
    static constexpr int kMaxSamples = 65508;
    enum Flag : quint16 {
        Geometry = 1, Projected = 2, Coherent = 4, Black = 8,
        Calibrated = 16, Relative = 32, Pixels = 64
    };
    bool waterfall = false;
    quint16 flags = 0;
    quint32 original = 0;
    quint32 height = 0;
    quint64 binding = 0;
    quint64 epoch = 0;
    quint64 ordinal = 0;
    quint64 source = 0;
    quint64 revision = 0;
    qint64 center = 0;
    quint64 span = 0;
    // binsDbm is the native intensity vector for a waterfall.
    DataPlaneSpectrumFrame data;
    double low = 0;
    double high = 0;
    quint32 timecode = 0;
    quint32 black = 0;

    bool valid() const;
    QByteArray encode() const;
    static std::optional<RemoteDisplayFrame> decode(const QByteArray& bytes);
    static QVector<float> project(const QVector<float>& bins, int cap);
};

// Credit is connection-wide. Retiring a view cannot refund bytes in TCP.
class DisplayCredit final {
public:
    bool fits(int bytes) const;
    bool commit(int bytes);
    bool acknowledge(quint64 ordinal);
    quint64 next() const { return m_sent + 1; }
    int bytes() const { return m_bytes; }
private:
    quint64 m_sent = 0;
    int m_bytes = 0;
    std::deque<int> m_sizes;
};

quint64 displayId(const QJsonValue& value);

} // namespace AetherSDR::control
