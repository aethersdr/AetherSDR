#version 440

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 fragColor;

// 16-bit rows, sampled before black level and gain (gui/WaterfallValue.h).
layout(binding = 1) uniform sampler2D valueTex;
layout(binding = 2) uniform sampler2D rowFrequencyFrame;
layout(binding = 3) uniform sampler2D supplementalValueTex;
// Per ring row: x = normalized code drawn as level 0, y = levels per code,
// z = samples per row.
layout(binding = 4) uniform sampler2D rowWindow;
layout(binding = 5) uniform sampler2D paletteTex;

// WaterfallValue::kPaletteSize.
const float kPaletteSize = 1024.0;
// Below half a code: WaterfallValue::kNoData, nothing was captured here.
const float kNoDataLimit = 0.5 / 65535.0;

layout(std140, binding = 0) uniform Uniforms {
    float rowOffset;
    float targetCenterOffsetMhz;
    float targetBandwidthMhz;
    float rowFrequencyFrames;
    float scrollSampleOffsetUnit;
    float texelHeightUnit;
    float waterfallRows;
    float padding7;
    // The palette's t=0 colour (SpectrumWidget::waterfallFloorRgb()). Every
    // "no data here" exit below returns it rather than black, so the GPU
    // pipeline agrees with the CPU fills by construction instead of by
    // parallel edits. Glacier (#5670) is the first palette where the two
    // differ visibly.
    vec4 floorColor;
};

vec4 colorForValue(float value, vec4 window)
{
    if (value <= kNoDataLimit) {
        return floorColor;
    }
    float level = clamp((value - window.x) * window.y, 0.0, 1.0);
    float paletteU = (level * (kPaletteSize - 1.0) + 0.5) / kPaletteSize;
    return texture(paletteTex, vec2(paletteU, 0.5));
}

// Linear filtering across the row, done on colors: filtering codes would sweep
// a sharp edge through the middle of the palette and blend samples with no-data.
vec4 colorAt(sampler2D values, float u, float rowY)
{
    vec4 window = texture(rowWindow, vec2(0.5, rowY));
    float width = max(window.z, 1.0);
    float texel = u * width - 0.5;
    float left = floor(texel);
    float leftU = (clamp(left, 0.0, width - 1.0) + 0.5) / width;
    float rightU = (clamp(left + 1.0, 0.0, width - 1.0) + 0.5) / width;
    return mix(colorForValue(texture(values, vec2(leftU, rowY)).r, window),
               colorForValue(texture(values, vec2(rightU, rowY)).r, window),
               texel - left);
}

vec4 sampleWaterfallSourceAge(float sourceAge, float unit, float rows)
{
    // The source age is logical waterfall history, not a physical ring row.
    // Clamp it before applying the write-row origin so the cubic kernel cannot
    // alias the opposite end of the ring at either history boundary.
    float clampedAge = clamp(sourceAge, 0.0, rows - 1.0);
    float rowY = fract(rowOffset + (clampedAge + 0.5) * unit);
    vec4 rowFrame = texture(rowFrequencyFrame, vec2(0.5, rowY));
    if (rowFrame.y <= 0.0) {
        return floorColor;
    }
    float sourceU = 0.5 + (targetCenterOffsetMhz - rowFrame.x) / rowFrame.y
        + (v_uv.x - 0.5) * targetBandwidthMhz / rowFrame.y;
    if (sourceU >= 0.0 && sourceU <= 1.0) {
        return colorAt(valueTex, sourceU, rowY);
    }
    if (rowFrame.w > 0.0) {
        float supplementalU =
            0.5 + (targetCenterOffsetMhz - rowFrame.z) / rowFrame.w
            + (v_uv.x - 0.5) * targetBandwidthMhz / rowFrame.w;
        if (supplementalU >= 0.0 && supplementalU <= 1.0) {
            return colorAt(supplementalValueTex, supplementalU, rowY);
        }
    }
    return floorColor;
}

void main()
{
    // Terminate the logical bottom edge instead of allowing the four-row
    // reconstruction kernel to wrap the newest row into a one-pixel echo.
    if (v_uv.y >= 1.0 - texelHeightUnit) {
        fragColor = floorColor;
        return;
    }

    // Every physical ring row retains the frequency frame in which it was
    // rasterized. Reconstruct four adjacent rows independently so each sample
    // is remapped through its own frame and mapped to color through its own
    // window; blending codes would mix rows that use different units.
    float unit = max(texelHeightUnit, 0.000001);
    float rows = max(waterfallRows, 1.0);
    float logicalTexel =
        (v_uv.y + scrollSampleOffsetUnit) / unit - 0.5;
    float base = floor(logicalTexel);
    float f = fract(logicalTexel);
    float f2 = f * f;
    float f3 = f2 * f;
    float w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
    float w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    float w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0;
    float w3 = f3 / 6.0;
    fragColor =
          sampleWaterfallSourceAge(base - 1.0, unit, rows) * w0
        + sampleWaterfallSourceAge(base,       unit, rows) * w1
        + sampleWaterfallSourceAge(base + 1.0, unit, rows) * w2
        + sampleWaterfallSourceAge(base + 2.0, unit, rows) * w3;
}
