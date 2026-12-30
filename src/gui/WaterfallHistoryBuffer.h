#pragma once

#include <QByteArray>
#include <QSize>
#include <QVector>

namespace AetherSDR {

// Lazily allocated ring-row backing for retained waterfall rows. The logical
// slot count is fixed, but storage appears in small row chunks only as history
// reaches them, and goes again when a chunk's rows expire. A sample is a
// normalized palette index (Level8) or a WaterfallValue code (Value16), never a
// color pixel; the visible viewport applies the active palette.
class WaterfallHistoryBuffer final {
public:
    static constexpr int kRowsPerChunk = 256;
    enum class Format : quint8 { Level8, Value16 };

    WaterfallHistoryBuffer() = default;
    WaterfallHistoryBuffer(const WaterfallHistoryBuffer&) = default;
    WaterfallHistoryBuffer& operator=(const WaterfallHistoryBuffer&) = default;
    WaterfallHistoryBuffer(WaterfallHistoryBuffer&& other) noexcept;
    WaterfallHistoryBuffer& operator=(WaterfallHistoryBuffer&& other) noexcept;

    void configure(int width, int capacityRows,
                   Format format = Format::Level8);
    void discardRows();
    // Free every chunk that holds none of the rowCount rows from newestRow.
    void releaseExpiredChunks(int newestRow, int rowCount);
    void reset();
    bool resizeWidth(int width);

    bool isConfigured() const { return m_width > 0 && m_capacityRows > 0; }
    int width() const { return m_width; }
    int capacityRows() const { return m_capacityRows; }
    Format format() const { return m_format; }
    QSize size() const { return QSize(m_width, m_capacityRows); }

    // Null for a row of the other format.
    quint8* writableRow(int row);
    const quint8* row(int row) const;
    quint16* writableValueRow(int row);
    const quint16* valueRow(int row) const;

    qsizetype allocatedBytes() const;
    int allocatedChunkCount() const;

private:
    int rowsInChunk(int chunkIndex) const;
    int bytesPerSample() const { return m_format == Format::Value16 ? 2 : 1; }
    qsizetype bytesPerRow() const
    {
        return static_cast<qsizetype>(m_width) * bytesPerSample();
    }
    char* writableRowBytes(int row);
    const char* rowBytes(int row) const;

    int m_width{0};
    int m_capacityRows{0};
    Format m_format{Format::Level8};
    QVector<QByteArray> m_chunks;
};

} // namespace AetherSDR
