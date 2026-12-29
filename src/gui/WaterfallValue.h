#pragma once

#include "WaterfallHistoryBuffer.h"
#include "WaterfallLevelMap.h"

#include <QRgb>
#include <QVector>
#include <QtGlobal>

#include <algorithm>
#include <cmath>
#include <cstring>

// 16-bit waterfall rows: the sample before black level and gain are applied, so
// both can change after the row was drawn. Pure functions, so the default test
// build reaches them without the widget. texturedquad_rowvalues.frag evaluates the
// same law as level(), from the CodeWindow the CPU computes for each row.

namespace AetherSDR::WaterfallValue {

// No capture covers this pixel. It draws the palette floor at every setting.
inline constexpr quint16 kNoData = 0;

// int16/128 fixed point, the step a Flex tile arrives in: 1/128 of a tile unit
// or of a dB, spanning -256..+256.
inline constexpr float kCodesPerUnit = 128.0f;
inline constexpr float kZeroCode = 32768.0f;
inline constexpr float kMaxCode = 65535.0f;

inline quint16 encode(float value)
{
    if (!std::isfinite(value)) {
        return kNoData;
    }
    const float code = value * kCodesPerUnit + kZeroCode;
    return static_cast<quint16>(std::lround(std::clamp(code, 1.0f, kMaxCode)));
}

// A row that was already reduced to 8-bit levels. 0..255 maps onto 0..65535
// exactly, and level 0 becomes kNoData: nothing below black was kept.
inline quint16 encodeLevel(quint8 level)
{
    return static_cast<quint16>(level * 257);
}

enum class RowKind : quint8 {
    Level,    // already mapped; black level and gain no longer apply
    Tile,     // tile intensity or absolute dB, WaterfallLevelMap::window()
    FftDbm,   // FFT-derived fallback and transmit rows
    Kiwi,     // KiwiSDR dB, between its own floor and ceiling
};

// What a row needs besides the operator's controls. The references are the
// ones in effect when the row arrived, so a tracked black point does not move
// rows that are already drawn.
struct RowScale {
    RowKind kind{RowKind::Level};
    bool absoluteDb{false};   // Tile: absolute dB, not tile intensity
    float low{0.0f};          // Tile: SW auto-black. FftDbm: range floor. Kiwi: floor
    float high{0.0f};         // Tile: radio auto-black (raw). Kiwi: ceiling
};

struct Controls {
    bool autoBlack{true};
    bool radioSideAutoBlack{false};
    int autoBlackOffset{50};
    int blackLevel{15};
    int colorGain{50};
    // A range the operator set by hand applies to every Kiwi row; an automatic
    // one is per row, like auto-black.
    bool kiwiManualRange{false};
    float kiwiFloorDbm{0.0f};
    float kiwiCeilDbm{0.0f};
};

// level = clamp((code - lowCode) * levelPerCode, 0, 1)
struct CodeWindow {
    float lowCode{0.0f};
    float levelPerCode{1.0f / kMaxCode};
};

inline CodeWindow codeWindow(const RowScale& row, const Controls& controls)
{
    WaterfallLevelMap::Window window;
    switch (row.kind) {
    case RowKind::Level:
        return {};
    case RowKind::Tile: {
        WaterfallLevelMap::Params params;
        params.autoBlack = controls.autoBlack;
        params.radioSideAutoBlack = controls.radioSideAutoBlack;
        params.radioAutoBlackRaw = row.high;
        params.autoBlackThresh = row.low;
        params.autoBlackOffset = controls.autoBlackOffset;
        params.blackLevel = controls.blackLevel;
        params.colorGain = controls.colorGain;
        params.rowsAreAbsoluteDb = row.absoluteDb;
        window = WaterfallLevelMap::window(params);
        break;
    }
    case RowKind::FftDbm:
        window = WaterfallLevelMap::fftDbmWindow(
            row.low, controls.autoBlack, controls.autoBlackOffset,
            controls.blackLevel, controls.colorGain);
        break;
    case RowKind::Kiwi: {
        const float floorDbm =
            controls.kiwiManualRange ? controls.kiwiFloorDbm : row.low;
        const float ceilDbm =
            controls.kiwiManualRange ? controls.kiwiCeilDbm : row.high;
        window = {floorDbm, std::max(1.0f, ceilDbm - floorDbm)};
        break;
    }
    }
    return {window.low * kCodesPerUnit + kZeroCode,
            1.0f / (window.range * kCodesPerUnit)};
}

inline float level(quint16 code, const CodeWindow& window)
{
    if (code == kNoData) {
        return 0.0f;
    }
    // bound(), not std::clamp: a NaN window draws the floor, as on the tile path.
    return WaterfallLevelMap::bound(
        0.0f, (static_cast<float>(code) - window.lowCode) * window.levelPerCode,
        1.0f);
}

inline quint8 levelByte(quint16 code, const CodeWindow& window)
{
    return static_cast<quint8>(std::lround(level(code, window) * 255.0f));
}

// One row on its way to the screen and the live history. Null samples mean the
// caller has 8-bit levels instead.
struct RowSamples {
    const quint16* primary{nullptr};
    const quint16* supplemental{nullptr};
    RowScale scale;
};

// Palette resolution shared by the CPU path and the shader's palette texture.
// Must match kPaletteSize in texturedquad_rowvalues.frag.
inline constexpr int kPaletteSize = 1024;

inline void colorizeRow(QRgb* dst, const quint16* src, int width,
                        const CodeWindow& window, const QVector<QRgb>& palette)
{
    Q_ASSERT(palette.size() == kPaletteSize);
    for (int x = 0; x < width; ++x) {
        dst[x] = palette[static_cast<int>(std::lround(
            level(src[x], window) * static_cast<float>(kPaletteSize - 1)))];
    }
}

// The on-screen 16-bit rows, sharing SpectrumWidget's visible ring positions.
struct VisibleRows {
    int width{0};
    int height{0};
    QVector<quint16> primary;
    QVector<quint16> supplemental;
    QVector<RowScale> scales;

    // Rows survive only an unchanged size; callers repaint after a resize.
    void ensure(int newWidth, int newHeight)
    {
        if (newWidth == width && newHeight == height) {
            return;
        }
        width = std::max(0, newWidth);
        height = std::max(0, newHeight);
        const qsizetype samples = static_cast<qsizetype>(width) * height;
        primary = QVector<quint16>(samples, kNoData);
        supplemental = QVector<quint16>(samples, kNoData);
        scales = QVector<RowScale>(height);
    }

    void blank()
    {
        primary.fill(kNoData);
        supplemental.fill(kNoData);
        scales.fill(RowScale{});
    }

    void release() { *this = VisibleRows{}; }

    quint16* primaryRow(int row)
    {
        return primary.data() + static_cast<qsizetype>(row) * width;
    }
    quint16* supplementalRow(int row)
    {
        return supplemental.data() + static_cast<qsizetype>(row) * width;
    }

    qsizetype allocatedBytes() const
    {
        return (primary.size() + supplemental.size())
            * static_cast<qsizetype>(sizeof(quint16));
    }
};

// The `rowCount` rows from ring slot `newestRow` of `source`, stored again in
// `format` at the same slots. A level becomes its code; a code becomes the
// level `windowForRow(slot)` draws it at. No other slot is allocated.
template <typename WindowForRow>
WaterfallHistoryBuffer convertedHistory(const WaterfallHistoryBuffer& source,
                                        WaterfallHistoryBuffer::Format format,
                                        int newestRow, int rowCount,
                                        const WindowForRow& windowForRow)
{
    if (!source.isConfigured() || source.format() == format) {
        return source;
    }
    const int width = source.width();
    const int capacity = source.capacityRows();
    WaterfallHistoryBuffer converted;
    converted.configure(width, capacity, format);
    for (int age = 0; age < std::clamp(rowCount, 0, capacity); ++age) {
        const int row = (newestRow + age) % capacity;
        if (format == WaterfallHistoryBuffer::Format::Level8) {
            const quint16* src = source.valueRow(row);
            if (src) {
                const CodeWindow window = windowForRow(row);
                std::transform(src, src + width, converted.writableRow(row),
                               [&window](quint16 code) {
                                   return levelByte(code, window);
                               });
            }
        } else {
            const quint8* src = source.row(row);
            if (src) {
                std::transform(src, src + width,
                               converted.writableValueRow(row), encodeLevel);
            }
        }
    }
    return converted;
}

} // namespace AetherSDR::WaterfallValue
