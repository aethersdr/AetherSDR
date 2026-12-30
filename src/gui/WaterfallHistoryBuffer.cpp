#include "WaterfallHistoryBuffer.h"

#include "WaterfallScrollback.h"

#include <algorithm>
#include <utility>

namespace AetherSDR {

WaterfallHistoryBuffer::WaterfallHistoryBuffer(
    WaterfallHistoryBuffer&& other) noexcept
    : m_width(std::exchange(other.m_width, 0))
    , m_capacityRows(std::exchange(other.m_capacityRows, 0))
    , m_format(other.m_format)
    , m_chunks(std::move(other.m_chunks))
{
    other.m_chunks.clear();
}

WaterfallHistoryBuffer& WaterfallHistoryBuffer::operator=(
    WaterfallHistoryBuffer&& other) noexcept
{
    if (this == &other) {
        return *this;
    }
    m_width = std::exchange(other.m_width, 0);
    m_capacityRows = std::exchange(other.m_capacityRows, 0);
    m_format = other.m_format;
    m_chunks = std::move(other.m_chunks);
    other.m_chunks.clear();
    return *this;
}

void WaterfallHistoryBuffer::configure(int width, int capacityRows,
                                       Format format)
{
    if (width <= 0 || capacityRows <= 0) {
        reset();
        return;
    }
    const int chunkCount =
        (capacityRows + kRowsPerChunk - 1) / kRowsPerChunk;
    if (width == m_width && capacityRows == m_capacityRows
        && format == m_format && m_chunks.size() == chunkCount) {
        return;
    }

    m_width = width;
    m_capacityRows = capacityRows;
    m_format = format;
    m_chunks = QVector<QByteArray>(chunkCount);
}

void WaterfallHistoryBuffer::discardRows()
{
    for (QByteArray& chunk : m_chunks) {
        chunk.clear();
        chunk.squeeze();
    }
}

void WaterfallHistoryBuffer::releaseExpiredChunks(int newestRow, int rowCount)
{
    for (int chunkIndex = 0; chunkIndex < m_chunks.size(); ++chunkIndex) {
        if (m_chunks[chunkIndex].isEmpty()
            || WaterfallScrollback::ringRowsTouchChunk(
                newestRow, rowCount, m_capacityRows,
                chunkIndex * kRowsPerChunk, rowsInChunk(chunkIndex))) {
            continue;
        }
        m_chunks[chunkIndex] = QByteArray();
    }
}

void WaterfallHistoryBuffer::reset()
{
    m_width = 0;
    m_capacityRows = 0;
    m_chunks.clear();
}

bool WaterfallHistoryBuffer::resizeWidth(int width)
{
    if (!isConfigured() || width <= 0) {
        return false;
    }
    if (width == m_width) {
        return true;
    }

    QVector<QByteArray> resized(m_chunks.size());
    const int sampleBytes = bytesPerSample();
    const qsizetype sourceRowBytes = bytesPerRow();
    const qsizetype destinationRowBytes =
        static_cast<qsizetype>(width) * sampleBytes;
    for (int chunkIndex = 0; chunkIndex < m_chunks.size(); ++chunkIndex) {
        const QByteArray& sourceChunk = m_chunks[chunkIndex];
        if (sourceChunk.isEmpty()) {
            continue;
        }

        const int rowCount = rowsInChunk(chunkIndex);
        QByteArray& destinationChunk = resized[chunkIndex];
        destinationChunk.resize(rowCount * destinationRowBytes);
        for (int rowIndex = 0; rowIndex < rowCount; ++rowIndex) {
            const char* source =
                sourceChunk.constData() + rowIndex * sourceRowBytes;
            char* destination =
                destinationChunk.data() + rowIndex * destinationRowBytes;
            for (int x = 0; x < width; ++x) {
                const int sourceX = std::min(
                    m_width - 1,
                    static_cast<int>(
                        static_cast<qint64>(x) * m_width / width));
                std::copy_n(
                    source + static_cast<qsizetype>(sourceX) * sampleBytes,
                    sampleBytes,
                    destination + static_cast<qsizetype>(x) * sampleBytes);
            }
        }
    }

    m_width = width;
    m_chunks = std::move(resized);
    return true;
}

char* WaterfallHistoryBuffer::writableRowBytes(int row)
{
    if (!isConfigured() || row < 0 || row >= m_capacityRows) {
        return nullptr;
    }

    const int chunkIndex = row / kRowsPerChunk;
    QByteArray& chunk = m_chunks[chunkIndex];
    if (chunk.isEmpty()) {
        chunk.fill('\0', rowsInChunk(chunkIndex) * bytesPerRow());
    }
    return chunk.data() + (row % kRowsPerChunk) * bytesPerRow();
}

const char* WaterfallHistoryBuffer::rowBytes(int row) const
{
    if (!isConfigured() || row < 0 || row >= m_capacityRows) {
        return nullptr;
    }

    const QByteArray& chunk = m_chunks[row / kRowsPerChunk];
    if (chunk.isEmpty()) {
        return nullptr;
    }
    return chunk.constData() + (row % kRowsPerChunk) * bytesPerRow();
}

quint8* WaterfallHistoryBuffer::writableRow(int row)
{
    return m_format == Format::Level8
        ? reinterpret_cast<quint8*>(writableRowBytes(row)) : nullptr;
}

const quint8* WaterfallHistoryBuffer::row(int row) const
{
    return m_format == Format::Level8
        ? reinterpret_cast<const quint8*>(rowBytes(row)) : nullptr;
}

quint16* WaterfallHistoryBuffer::writableValueRow(int row)
{
    return m_format == Format::Value16
        ? reinterpret_cast<quint16*>(writableRowBytes(row)) : nullptr;
}

const quint16* WaterfallHistoryBuffer::valueRow(int row) const
{
    return m_format == Format::Value16
        ? reinterpret_cast<const quint16*>(rowBytes(row)) : nullptr;
}

qsizetype WaterfallHistoryBuffer::allocatedBytes() const
{
    qsizetype bytes = 0;
    for (const QByteArray& chunk : m_chunks) {
        bytes += chunk.size();
    }
    return bytes;
}

int WaterfallHistoryBuffer::allocatedChunkCount() const
{
    return static_cast<int>(std::count_if(
        m_chunks.cbegin(), m_chunks.cend(),
        [](const QByteArray& chunk) { return !chunk.isEmpty(); }));
}

int WaterfallHistoryBuffer::rowsInChunk(int chunkIndex) const
{
    const int firstRow = chunkIndex * kRowsPerChunk;
    return std::clamp(m_capacityRows - firstRow, 0, kRowsPerChunk);
}

} // namespace AetherSDR
