// 16-bit waterfall rows (gui/WaterfallValue.h): the encoding, and that a stored
// value maps to the level the 8-bit path computes for the same sample, on every
// row kind. Pure functions; the shader's copy of the law is pinned by source.

#include "gui/WaterfallValue.h"

#include <QFile>

#include <array>
#include <cmath>
#include <cstdio>
#include <limits>

namespace WLM = AetherSDR::WaterfallLevelMap;
namespace WV = AetherSDR::WaterfallValue;

static int g_failed = 0;

static void check(bool ok, const char* name)
{
    if (!ok) {
        ++g_failed;
        std::printf("FAIL: %s\n", name);
    }
}

// One code is 1/128 of a unit, so half a code is the largest rounding error;
// the extra term covers float rounding.
static bool sameLevel(float stored, float direct, float range)
{
    return std::abs(stored - direct) <= 0.5f / (128.0f * range) + 1.0e-5f;
}

static void testEncoding()
{
    check(WV::encode(std::numeric_limits<float>::quiet_NaN()) == WV::kNoData,
          "a sample that is not a number is no data");
    check(WV::encode(-1.0e9f) == 1 && WV::encode(1.0e9f) == 65535,
          "samples outside the range clamp without becoming no data");
    bool exact = true;
    for (int raw = -32767; raw <= 32767; ++raw) {
        exact = exact
            && WV::encode(static_cast<float>(raw) / 128.0f) == raw + 32768;
    }
    check(exact, "every Flex tile sample is stored exactly");
}

static void testTileRows()
{
    bool matches = true;
    for (const bool absolute : {false, true}) {
        const float centre = absolute ? -120.0f : 110.0f;
        for (const bool autoBlack : {false, true}) {
            for (const bool radioSide : {false, true}) {
                for (const int control : {0, 15, 50, 100}) {
                    for (const int gain : {0, 50, 100}) {
                        WLM::Params params;
                        params.autoBlack = autoBlack;
                        params.radioSideAutoBlack = radioSide;
                        params.radioAutoBlackRaw = 13500.0f;
                        params.autoBlackThresh = centre;
                        params.autoBlackOffset = control;
                        params.blackLevel = control;
                        params.colorGain = gain;
                        params.rowsAreAbsoluteDb = absolute;
                        WV::Controls controls;
                        controls.autoBlack = autoBlack;
                        controls.radioSideAutoBlack = radioSide;
                        controls.autoBlackOffset = control;
                        controls.blackLevel = control;
                        controls.colorGain = gain;
                        const WV::RowScale scale{WV::RowKind::Tile, absolute,
                                                 centre, 13500.0f};
                        const WV::CodeWindow window =
                            WV::codeWindow(scale, controls);
                        for (float v = centre - 60.0f; v < centre + 60.0f;
                             v += 0.37f) {
                            matches = matches
                                && sameLevel(WV::level(WV::encode(v), window),
                                             WLM::level(v, params),
                                             WLM::window(params).range);
                        }
                    }
                }
            }
        }
    }
    check(matches, "tile and absolute dB rows map like the 8-bit path");
}

static void testFftRows()
{
    // The fallback law written out, so the shared function is checked too.
    bool matches = true;
    for (const int black : {0, 15, 100}) {
        for (const int gain : {0, 50, 100}) {
            WV::Controls controls;
            controls.autoBlack = false;
            controls.autoBlackOffset = 0;   // ignored in manual mode
            controls.blackLevel = black;
            controls.colorGain = gain;
            const WV::CodeWindow window = WV::codeWindow(
                {WV::RowKind::FftDbm, false, -130.0f, 0.0f}, controls);
            const float low = -130.0f + (125 - black) * 0.4f;
            const float range = 80.0f - gain * 0.7f;
            for (float v = -180.0f; v < 0.0f; v += 0.37f) {
                const float direct = std::clamp((v - low) / range, 0.0f, 1.0f);
                matches = matches
                    && sameLevel(WV::level(WV::encode(v), window), direct, range);
            }
        }
    }
    check(matches, "FFT-derived rows map like the 8-bit path");
}

static void testFftRowsInAutoMode()
{
    // In SW and HW the slider sends the offset, half a dB a step.
    const auto levelAt = [](bool autoBlack, bool radioSide, int offset) {
        WV::Controls controls;
        controls.autoBlack = autoBlack;
        controls.radioSideAutoBlack = radioSide;
        controls.autoBlackOffset = offset;
        return WV::level(WV::encode(-70.0f),
                         WV::codeWindow({WV::RowKind::FftDbm, false, -130.0f, 0.0f},
                                        controls));
    };
    constexpr float kRangeDb = 45.0f;
    for (const bool radioSide : {false, true}) {
        check(levelAt(true, radioSide, 50) == levelAt(false, radioSide, 50)
                  && sameLevel(levelAt(true, radioSide, 50), 16.0f / kRangeDb,
                               kRangeDb),
              "no offset leaves an FFT-derived row where manual puts it");
        check(sameLevel(levelAt(true, radioSide, 70), 26.0f / kRangeDb, kRangeDb)
                  && sameLevel(levelAt(true, radioSide, 30), 6.0f / kRangeDb,
                               kRangeDb)
                  && levelAt(true, radioSide, 0) == 0.0f,
              "the offset moves FFT-derived rows, higher is brighter");
    }
}

static void testKiwiRows()
{
    const WV::RowScale scale{WV::RowKind::Kiwi, true, -110.0f, -30.0f};
    WV::Controls controls;
    const WV::CodeWindow captured = WV::codeWindow(scale, controls);
    check(sameLevel(WV::level(WV::encode(-70.0f), captured), 0.5f, 80.0f),
          "an automatic Kiwi range is the one the row arrived with");
    controls.blackLevel = 100;
    controls.colorGain = 100;
    check(WV::codeWindow(scale, controls).lowCode == captured.lowCode,
          "Flex black level and gain do not touch a Kiwi row");
    controls.kiwiManualRange = true;
    controls.kiwiFloorDbm = -150.0f;
    controls.kiwiCeilDbm = -50.0f;
    check(sameLevel(WV::level(WV::encode(-125.0f),
                              WV::codeWindow(scale, controls)), 0.25f, 100.0f),
          "a manual Kiwi range applies to rows already drawn");
}

static void testLoweringBlackRevealsSignal()
{
    // A signal one unit above noise, both below the black point.
    const WV::RowScale scale{WV::RowKind::Tile, false, 145.0f, 0.0f};
    const quint16 noise = WV::encode(100.0f);
    const quint16 signal = WV::encode(101.0f);
    WV::Controls controls;
    controls.autoBlack = false;
    controls.blackLevel = 0;   // black point 160
    const WV::CodeWindow dark = WV::codeWindow(scale, controls);
    check(WV::level(signal, dark) == 0.0f && WV::level(noise, dark) == 0.0f,
          "a signal below black is hidden");
    controls.blackLevel = 60;  // black point 100
    const WV::CodeWindow lit = WV::codeWindow(scale, controls);
    check(WV::level(signal, lit) > WV::level(noise, lit),
          "lowering black separates the signal from noise in a stored row");
    controls.blackLevel = 100;
    check(WV::level(WV::kNoData, WV::codeWindow(scale, controls)) == 0.0f,
          "no data stays at the palette floor at every black level");
    // A black point under the encodable range lights every real sample.
    const WV::CodeWindow allLit = WV::codeWindow(
        {WV::RowKind::Tile, true, -300.0f, 0.0f}, WV::Controls{});
    check(WV::level(1, allLit) > 0.0f && WV::level(WV::kNoData, allLit) == 0.0f,
          "no data is not a very weak sample");
}

static void testLevelRows()
{
    bool roundTrips = true;
    WV::Controls dark;
    dark.autoBlack = false;
    dark.blackLevel = 0;
    dark.colorGain = 100;
    const WV::CodeWindow window = WV::codeWindow(WV::RowScale{}, dark);
    for (int level = 0; level < 256; ++level) {
        const quint16 code = WV::encodeLevel(static_cast<quint8>(level));
        roundTrips = roundTrips && WV::levelByte(code, window) == level;
    }
    check(roundTrips, "a row converted from 8 bits keeps every level");
    check(WV::encodeLevel(0) == WV::kNoData, "level 0 converts to no data");
}

static void testColorizeAndVisibleRows()
{
    QVector<QRgb> palette(WV::kPaletteSize);
    for (int i = 0; i < WV::kPaletteSize; ++i) {
        palette[i] = static_cast<QRgb>(i);
    }
    const std::array<quint16, 3> codes{WV::kNoData, WV::encodeLevel(255), 1};
    std::array<QRgb, 3> colors{};
    WV::colorizeRow(colors.data(), codes.data(), 3, {}, palette);
    check(colors[0] == 0 && colors[1] == WV::kPaletteSize - 1 && colors[2] == 0,
          "colorize spans the whole palette");

    WV::VisibleRows rows;
    rows.ensure(3, 4);
    rows.primaryRow(3)[2] = 7;
    rows.scales[3].kind = WV::RowKind::Tile;
    rows.ensure(3, 4);
    check(rows.primaryRow(3)[2] == 7, "an unchanged size keeps the rows");
    rows.blank();
    check(rows.primaryRow(3)[2] == WV::kNoData
              && rows.scales[3].kind == WV::RowKind::Level,
          "blank clears samples and scales");
    rows.ensure(5, 2);
    check(rows.primary.size() == 10 && rows.supplemental.size() == 10
              && rows.scales.size() == 2, "a new size reallocates every part");
    rows.release();
    check(rows.allocatedBytes() == 0 && rows.width == 0, "release frees the rows");
}

static void testShaderSource()
{
    QFile file(QStringLiteral(WATERFALL_VALUE_SHADER_PATH));
    if (!file.open(QIODevice::ReadOnly)) {
        check(false, "the row value shader is readable");
        return;
    }
    const QByteArray source = file.readAll();
    check(source.contains("const float kPaletteSize = "
                          + QByteArray::number(WV::kPaletteSize) + ".0;"),
          "the shader and CPU palettes have the same size");
    check(source.contains("clamp((value - window.x) * window.y, 0.0, 1.0)"),
          "the shader applies the window CodeWindow describes");
}

int main()
{
    testEncoding();
    testTileRows();
    testFftRows();
    testFftRowsInAutoMode();
    testKiwiRows();
    testLoweringBlackRevealsSignal();
    testLevelRows();
    testColorizeAndVisibleRows();
    testShaderSource();
    return g_failed == 0 ? 0 : 1;
}
