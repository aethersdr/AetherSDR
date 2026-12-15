#include "core/control/SpectrumFrameTap.h"

#include <QtEndian>

#include <cstring>

namespace AetherSDR::control {

namespace {

constexpr char kMagic[4] = {'A', 'E', 'S', 'P'};

template <typename T>
void putLe(char* at, T value)
{
    qToLittleEndian<T>(value, at);
}

template <typename T>
T getLe(const char* at)
{
    return qFromLittleEndian<T>(at);
}

quint32 floatBits(float value)
{
    quint32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

float bitsFloat(quint32 bits)
{
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

} // namespace

bool SpectrumFrameTap::offer(quint32 streamId, const QVector<float>& binsDbm, qint64 emittedNs,
                             const SpectrumDecodeScale& decodeScale)
{
    if (binsDbm.isEmpty() || binsDbm.size() > SpectrumFrameCodec::kMaxBins) {
        return false;
    }
    auto it = m_streams.find(streamId);
    if (it == m_streams.end()) {
        if (m_streams.size() >= kMaxStreams) {
            ++m_streamCapRefusals;
            return false;
        }
        it = m_streams.insert(streamId, Stream{});
    }
    Stream& stream = it.value();
    if (stream.frame) {
        ++stream.overwritten;
    }
    stream.frame = DataPlaneSpectrumFrame{streamId, stream.nextSequence++, emittedNs, decodeScale,
                                          binsDbm};
    return true;
}

std::optional<DataPlaneSpectrumFrame> SpectrumFrameTap::take(quint32 streamId)
{
    auto it = m_streams.find(streamId);
    if (it == m_streams.end() || !it->frame) {
        return std::nullopt;
    }
    std::optional<DataPlaneSpectrumFrame> frame = std::move(it->frame);
    it->frame.reset();
    return frame;
}

quint64 SpectrumFrameTap::overwritten(quint32 streamId) const
{
    const auto it = m_streams.constFind(streamId);
    return it == m_streams.cend() ? 0 : it->overwritten;
}

bool SpectrumFrameTap::pending(quint32 streamId) const
{
    const auto it = m_streams.constFind(streamId);
    return it != m_streams.cend() && it->frame.has_value();
}

QByteArray SpectrumFrameCodec::encode(const DataPlaneSpectrumFrame& frame)
{
    const qsizetype bins = frame.binsDbm.size();
    if (bins <= 0 || bins > kMaxBins) {
        return {};
    }
    QByteArray bytes(kHeaderBytes + bins * static_cast<qsizetype>(sizeof(float)), '\0');
    char* p = bytes.data();
    std::memcpy(p, kMagic, sizeof(kMagic));
    p[4] = static_cast<char>(kVersion);
    p[5] = static_cast<char>(kKindSpectrum);
    putLe<quint16>(p + kOffsetReserved, 0);
    putLe<quint32>(p + kOffsetStreamId, frame.streamId);
    putLe<quint32>(p + kOffsetBinCount, static_cast<quint32>(bins));
    putLe<quint64>(p + kOffsetSequence, frame.sequence);
    putLe<qint64>(p + kOffsetEmittedNs, frame.emittedNs);
    putLe<quint64>(p + kOffsetGeneration, frame.decodeScale.generation);
    putLe<quint32>(p + kOffsetMinDbm, floatBits(frame.decodeScale.minDbm));
    putLe<quint32>(p + kOffsetMaxDbm, floatBits(frame.decodeScale.maxDbm));
    for (qsizetype i = 0; i < bins; ++i) {
        quint32 bits = 0;
        std::memcpy(&bits, &frame.binsDbm[i], sizeof(bits));
        putLe<quint32>(p + kHeaderBytes + i * 4, bits);
    }
    return bytes;
}

std::optional<DataPlaneSpectrumFrame> SpectrumFrameCodec::decode(const QByteArray& bytes)
{
    if (bytes.size() < kHeaderBytes) {
        return std::nullopt;
    }
    const char* p = bytes.constData();
    if (std::memcmp(p, kMagic, sizeof(kMagic)) != 0
        || static_cast<quint8>(p[4]) != kVersion
        || static_cast<quint8>(p[5]) != kKindSpectrum
        || getLe<quint16>(p + kOffsetReserved) != 0) {
        return std::nullopt;
    }
    const quint32 bins = getLe<quint32>(p + kOffsetBinCount);
    if (bins == 0 || bins > static_cast<quint32>(kMaxBins)
        || bytes.size() != kHeaderBytes + static_cast<qsizetype>(bins) * 4) {
        return std::nullopt;
    }
    DataPlaneSpectrumFrame frame;
    frame.streamId = getLe<quint32>(p + kOffsetStreamId);
    frame.sequence = getLe<quint64>(p + kOffsetSequence);
    frame.emittedNs = getLe<qint64>(p + kOffsetEmittedNs);
    frame.decodeScale.generation = getLe<quint64>(p + kOffsetGeneration);
    frame.decodeScale.minDbm = bitsFloat(getLe<quint32>(p + kOffsetMinDbm));
    frame.decodeScale.maxDbm = bitsFloat(getLe<quint32>(p + kOffsetMaxDbm));
    frame.binsDbm.resize(static_cast<qsizetype>(bins));
    for (quint32 i = 0; i < bins; ++i) {
        const quint32 bits = getLe<quint32>(p + kHeaderBytes + i * 4);
        std::memcpy(&frame.binsDbm[i], &bits, sizeof(bits));
    }
    return frame;
}

} // namespace AetherSDR::control
