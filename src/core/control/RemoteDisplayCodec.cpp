#include "RemoteDisplayCodec.h"

#include <QJsonDocument>
#include <QtEndian>
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace AetherSDR::control {

quint64 displayId(const QJsonValue& value)
{
    const QString text = value.toString();
    const quint64 id = text.toULongLong();
    return QString::number(id) == text ? id : 0;
}

bool RemoteView::valid() const
{
    return spectrumHz >= 0 && spectrumHz <= 60 && waterfallHz >= 0 && waterfallHz <= 60
        && (spectrumHz || waterfallHz) && bins > 0 && bins <= RemoteDisplayFrame::kMaxBins
        && samples > 0 && samples <= RemoteDisplayFrame::kMaxSamples;
}

int RemoteView::memory() const
{
    return (spectrumHz ? 128 + 4 * bins : 0) + (waterfallHz ? 112 + 4 * samples : 0);
}

qint64 RemoteView::bytesPerSecond() const
{
    return (128 + 4LL * bins) * spectrumHz + (112 + 4LL * samples) * waterfallHz;
}

QJsonObject RemoteView::json() const
{
    return {{"spectrumHz", spectrumHz}, {"waterfallHz", waterfallHz}, {"bins", bins},
            {"samples", samples}, {"peak", peak}};
}

std::optional<RemoteView> RemoteView::parse(const QJsonObject& object)
{
    RemoteView view{object["spectrumHz"].toInt(-1), object["waterfallHz"].toInt(-1),
                    object["bins"].toInt(), object["samples"].toInt(), object["peak"].toBool()};
    if (!view.valid() || object != view.json()) {
        return std::nullopt;
    }
    return view;
}

std::optional<RemoteView> RemoteView::fromEnvironment()
{
    const QByteArray value = qgetenv("AETHERSDR_REMOTE_DISPLAY");
    if (value.isEmpty()) {
        return RemoteView{};
    }
    return parse(QJsonDocument::fromJson(value).object());
}

bool DisplayCredit::fits(int size) const
{
    return size > 0 && size <= ProtocolLimits::kMaxMessageBytes
        && m_sizes.size() < 256 && size <= 1024 * 1024 - m_bytes
        && m_sent < std::numeric_limits<quint64>::max();
}

bool DisplayCredit::commit(int size)
{
    if (!fits(size)) {
        return false;
    }
    ++m_sent;
    m_sizes.push_back(size);
    m_bytes += size;
    return true;
}

bool DisplayCredit::acknowledge(quint64 ordinal)
{
    if (!ordinal || ordinal > m_sent) {
        return false;
    }
    while (m_sent - m_sizes.size() < ordinal) {
        m_bytes -= m_sizes.front();
        m_sizes.pop_front();
    }
    return true;
}

QVector<float> RemoteDisplayFrame::project(const QVector<float>& bins, int cap)
{
    if (bins.isEmpty() || bins.size() > 65535 || cap <= 0 || cap > kMaxBins
        || !std::ranges::all_of(bins, [](float x) { return std::isfinite(x); })) {
        return {};
    }
    if (bins.size() <= cap) {
        return bins;
    }
    QVector<float> result(cap);
    auto first = bins.cbegin();
    for (int i = 1; i <= cap; ++i) {
        const auto last = bins.cbegin() + (qint64(i) * bins.size()) / cap;
        result[i - 1] = *std::max_element(first, last);
        first = last;
    }
    return result;
}

bool RemoteDisplayFrame::valid() const
{
    const qsizetype count = data.binsDbm.size();
    if (!binding || binding > UINT32_MAX || !ordinal || !epoch || !source || !revision
        || count <= 0 || original < count || original > 65535 || height > 65535
        || data.emittedNs < 0 || flags & ~127 || ((flags & Calibrated) && (flags & Relative))
        || ((flags & Pixels) && !height && (flags & Calibrated))
        || ((flags & Geometry) ? (center < 0 || center > 1000000000000LL
            || !span || span > 1000000000000ULL) : (center || span))
        || !std::ranges::all_of(data.binsDbm, [](float x) { return std::isfinite(x); })) {
        return false;
    }
    if (waterfall) {
        return count <= kMaxSamples && original == count && !(flags & (Projected | Pixels))
            && ((flags & Black) || !black) && !((flags & Black) && (flags & Coherent))
            && std::isfinite(low) && std::isfinite(high) && low < high
            && low >= -1.e6 && high <= 1.e6;
    }
    const SpectrumDecodeScale& scale = data.decodeScale;
    return count <= kMaxBins && !(flags & (Coherent | Black))
        && bool(flags & Projected) == (original != count)
        && data.streamId == binding && data.sequence
        && std::isfinite(scale.minDbm) && std::isfinite(scale.maxDbm)
        && bool(flags & Pixels) == (scale.generation != 0)
        && (!scale.generation || scale.valid());
}

QByteArray RemoteDisplayFrame::encode() const
{
    if (!valid()) {
        return {};
    }
    QByteArray out("AEDP", 4);
    out.append(char(1)).append(char(waterfall ? 2 : 1));
    const auto put = [&out](auto value) {
        const auto le = qToLittleEndian(value);
        out.append(reinterpret_cast<const char*>(&le), sizeof(le));
    };
    put(flags);
    put(quint32((waterfall ? 32 : 48) + 4 * data.binsDbm.size()));
    put(original);
    put(quint32(data.binsDbm.size()));
    put(height);
    put(binding);
    put(epoch);
    put(ordinal);
    put(source);
    put(revision);
    put(center);
    put(span);
    if (!waterfall) {
        out.append(SpectrumFrameCodec::encode(data));
    } else {
        put(std::bit_cast<quint64>(low));
        put(std::bit_cast<quint64>(high));
        put(timecode);
        put(black);
        put(data.emittedNs);
        for (float x : data.binsDbm) {
            put(std::bit_cast<quint32>(x));
        }
    }
    return out;
}

std::optional<RemoteDisplayFrame> RemoteDisplayFrame::decode(const QByteArray& bytes)
{
    if (bytes.size() < 116 || bytes.size() > ProtocolLimits::kMaxMessageBytes
        || !bytes.startsWith("AEDP") || bytes[4] != 1 || (bytes[5] != 1 && bytes[5] != 2)) {
        return std::nullopt;
    }
    const char* p = bytes.constData();
    const auto u32 = [p](int pos) { return qFromLittleEndian<quint32>(p + pos); };
    const auto u64 = [p](int pos) { return qFromLittleEndian<quint64>(p + pos); };
    RemoteDisplayFrame f;
    f.waterfall = p[5] == 2;
    const quint32 n = u32(16);
    if (!n || n > (f.waterfall ? kMaxSamples : kMaxBins) || u32(8) != bytes.size() - 80
        || bytes.size() != (f.waterfall ? 112 : 128) + 4 * n) {
        return std::nullopt;
    }
    f.flags = qFromLittleEndian<quint16>(p + 6);
    f.original = u32(12);
    f.height = u32(20);
    f.binding = u64(24);
    f.epoch = u64(32);
    f.ordinal = u64(40);
    f.source = u64(48);
    f.revision = u64(56);
    f.center = qFromLittleEndian<qint64>(p + 64);
    f.span = u64(72);
    if (f.waterfall) {
        f.low = std::bit_cast<double>(u64(80));
        f.high = std::bit_cast<double>(u64(88));
        f.timecode = u32(96);
        f.black = u32(100);
        f.data.emittedNs = qFromLittleEndian<qint64>(p + 104);
        f.data.binsDbm.resize(n);
        for (quint32 i = 0; i < n; ++i) {
            f.data.binsDbm[i] = std::bit_cast<float>(u32(112 + i * 4));
        }
    } else {
        auto frame = SpectrumFrameCodec::decode(bytes.mid(80));
        if (!frame || frame->binsDbm.size() != n) {
            return std::nullopt;
        }
        f.data = std::move(*frame);
    }
    if (!f.valid()) {
        return std::nullopt;
    }
    return f;
}

} // namespace AetherSDR::control
