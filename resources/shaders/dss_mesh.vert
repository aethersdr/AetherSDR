#version 440

// 3DSS GPU height-map mesh. Each vertex carries its grid position (u = column,
// v = row/depth) and an edge tag. The height comes from a ring-buffered dBm
// texture; geometry is a receding perspective trapezoid built entirely on the
// GPU, so pan/zoom never rebuild any vertices. Curtains carry exact retained
// rows through depth. Their white ridge outlines stay on the fixed perspective
// grid and crossfade between exact rows, avoiding both interpolated peak bounce
// and the coverage shimmer caused by translating a dense outline stack.
// Outputs NDC directly (matching spectrum.vert).

layout(location = 0) in vec3 inVert;   // x = u [0,1] col, y = v [0,1) row(0=front), z = edge

layout(std140, binding = 0) uniform U {
    float rowOffset;          // (headRow + 0.5) / rows — ring scroll + half texel
    float floorDbm;           // dBm mapped to the baseline (strength 0)
    float rangeDb;            // dB span from floor to full ridge
    float zCurve;             // <1 expands the floor region (more floor visible)
    float backWidthFrac;      // back row width as a fraction of the front
    float depthSpanFrac;      // how far up the plot the back row recedes
    float frontMaxRidgeFrac;  // max ridge height (front) as a fraction of plot H
    float haze;               // atmospheric fade toward bgFill with depth
    float texCols;            // height-texture width, for column texel-centre sampling
    float targetBandwidthMhz;
    float targetCenterOffsetMhz; // relative to the CPU's per-frame reference
    float rowFrequencyFrames;
    float scrollProgressRows; // continuous movement toward the back between rows
    float texRows;
    float scrollDistanceRows; // rows delivered by the current radio tile
    float colorRangeDb;       // stable colour aperture; independent of height range
    float validRows;
    float visibleRows;        // perspective depth; texture also holds exit reserve
    float plotWidthPx;        // DSS viewport width in physical pixels
    float plotHeightPx;       // DSS viewport height in physical pixels
    // Frequency span each mesh row covers, as a multiple of the on-screen
    // viewport bandwidth. 1.0 is the classic clipped trapezoid. Above 1.0 the
    // NEAR rows run off both edges of the plot and the existing perspective
    // narrowing walks them back in with depth, so the flanking wedges close
    // from the front. The projection itself is untouched — a signal still lands
    // at 0.5 + (freq - 0.5) * depthScale — so the converging slant, the
    // frequency ruler, and every marker stay exactly where they were.
    // 1/backWidthFrac (1.667) is the point where the deepest row lands exactly
    // on the plot edge and no wedge remains at any depth; the host clamps
    // there and otherwise tapers to the overhang actually available.
    float rowSpanFactor;
    float meshCols;           // mesh columns per row; >= texCols so a widened
                              // row still samples every texel on screen
    float depthTail;          // DssRenderer::depthTail()
    float backDepth;          // depth of the farthest row; 1 at the default history
    vec4  bgFill;             // plot background colour (for haze)
    vec4  shadowBands[8];     // low u, high u, centre u, band alpha
    vec4  shadowStyles[8];    // cue rgb, centre-line alpha
    vec4  shadowMeta;         // descriptor count, enabled, plot width px, pad
    // Fixed GLSL array sizes cannot consume a C++ constant. SpectrumWidget has
    // a matching static_assert against DssRenderer::kMaxRows; update both
    // shaders if that row count changes. Only the first texRows are filled.
    vec4  rowFrames[392];     // FFT centre/bw, supplemental centre/bw; age order
    // Smooth surface style (AetherSDR 2027): sheen rgb, a > 0.5 = enabled.
    vec4  surfaceSheen;
};

// RGBA16F ring rows: RG = exact FFT dBm/coverage; BA = calibrated native
// waterfall-tile overhang dBm/coverage. The exact FFT always wins. The wider
// tile is consulted only outside an FFT row's captured frequency frame.
layout(binding = 1) uniform sampler2D heightTex;

// centroid: with multisampling a thin triangle would otherwise take its color
// from a point outside itself. Without multisampling it changes nothing.
layout(location = 0) centroid out float vLut;    // palette lookup coord (floor->peak gradient)
layout(location = 1) centroid out float vDepth;  // row depth 0..1 for haze/fade
layout(location = 2) centroid out float vEdge;   // edge tag passthrough
layout(location = 3) centroid out float vBoundaryFade;
layout(location = 4) out float vFrequency;
layout(location = 5) centroid out float vLayerAlpha;
layout(location = 6) out float vRibbonCoord;  // -1..+1 across AA outline
layout(location = 7) flat out float vOverlayLayer;
// Distance to this row's silhouette in plot-width units. vFrequency can no
// longer serve: past the plot edge it leaves [0,1] and reads as "outside".
layout(location = 8) centroid out float vSideDistance;
layout(location = 9) centroid out float vLight;    // smooth style: diffuse light, 1 = level
layout(location = 10) centroid out float vSheen;   // smooth style: glint strength 0..1

vec4 sampleHistory(float texU, float sourceAge, float rows)
{
    float cappedValidRows = clamp(validRows, 0.0, rows);
    if (sourceAge >= cappedValidRows) {
        return vec4(floorDbm, 0.0, floorDbm, 0.0);
    }

    // Amplitude is never interpolated between history rows. Interpolation
    // morphs one FFT into the next and makes every peak (and especially a
    // zoom-created floor edge) bounce vertically as it scrolls. Move the row's
    // geometry instead and sample its exact retained texture slot.
    return texture(
        heightTex, vec2(texU, fract(rowOffset + sourceAge / rows)));
}

// Perspective narrowing with depth. Unchanged, and still the ONLY thing that
// places a frequency on screen — widening the rows must not touch it.
float dssDepthScale(float geometryV)
{
    return mix(1.0, backWidthFrac, geometryV);
}

// Age in rows -> depth. DssRenderer::depthForRows() is the same formula: the
// first 96 rows (kVisibleRows) are evenly spaced at any history length, and
// older rows recede behind them toward the horizon.
float dssDepthForAge(float ageRows)
{
    float age = ageRows / 96.0;
    float beyond = max(age - 1.0, 0.0) / max(depthTail, 0.0001);
    return min(age, 1.0) + depthTail * beyond / (1.0 + beyond);
}

// Mesh column u (0..1 across the drawn row) -> frequency in viewport units,
// where 0..1 spans the on-screen bandwidth. rowSpanFactor > 1 pushes the ends
// outside that range, into the offscreen overhang served by the supplemental
// (native waterfall tile) channel. Depth-independent: every row covers the same
// frequency range and the perspective decides how wide it lands.
float dssFreqUnit(float meshU)
{
    return 0.5 + (meshU - 0.5) * rowSpanFactor;
}

// Returns (dBm, covered). `covered` is 0 where neither the exact FFT row nor the
// calibrated tile overhang had data for this frequency, which lets the caller
// feather the extended wedge out instead of drawing a flat floor plateau.
vec2 effectiveDbmAt(float geometryU, float sampleAge, float rows)
{
    int frameAge = int(clamp(
        floor(sampleAge + 0.5), 0.0, rows - 1.0));
    vec4 frame = rowFrames[frameAge];
    float rowBandwidthMhz = frame.y > 0.0
        ? frame.y
        : max(targetBandwidthMhz, 0.000001);
    float sourceU =
        0.5 + (targetCenterOffsetMhz - frame.x) / rowBandwidthMhz
        + (geometryU - 0.5) * targetBandwidthMhz / rowBandwidthMhz;
    bool outsideRow = rowFrequencyFrames > 0.5
        && (sourceU < 0.0 || sourceU > 1.0);
    float texU = (texCols > 1.0)
        ? (sourceU * (texCols - 1.0) + 0.5) / texCols
        : 0.5;
    vec4 historySample = outsideRow
        ? vec4(floorDbm, 0.0, floorDbm, 0.0)
        : sampleHistory(texU, sampleAge, rows);
    if (historySample.g > 0.5) {
        return vec2(historySample.r, 1.0);
    }

    float supplementalBandwidthMhz = frame.w;
    if (rowFrequencyFrames > 0.5 && supplementalBandwidthMhz > 0.0) {
        float supplementalU =
            0.5
            + (targetCenterOffsetMhz - frame.z)
                / supplementalBandwidthMhz
            + (geometryU - 0.5) * targetBandwidthMhz
                / supplementalBandwidthMhz;
        if (supplementalU >= 0.0 && supplementalU <= 1.0) {
            float supplementalTexU = (texCols > 1.0)
                ? (supplementalU * (texCols - 1.0) + 0.5) / texCols
                : 0.5;
            vec4 supplementalSample =
                sampleHistory(supplementalTexU, sampleAge, rows);
            if (supplementalSample.a > 0.5) {
                return vec2(supplementalSample.b, 1.0);
            }
        }
    }
    return vec2(floorDbm, 0.0);
}

// Smooth style: position between two stored bins, for whichever channel serves
// this frequency. x = fraction past the lower bin, y = one bin in viewport
// units, so freqUnit - x*y lands exactly on the lower bin.
vec2 binPhaseAt(float freqUnit, float sampleAge)
{
    vec4 frame = rowFrames[int(clamp(
        floor(sampleAge + 0.5), 0.0, max(texRows, 1.0) - 1.0))];
    float target = max(targetBandwidthMhz, 0.000001);
    float bandwidth = frame.y > 0.0 ? frame.y : target;
    float sourceU = 0.5 + (targetCenterOffsetMhz - frame.x) / bandwidth
        + (freqUnit - 0.5) * target / bandwidth;
    if ((sourceU < 0.0 || sourceU > 1.0) && frame.w > 0.0) {
        bandwidth = frame.w;
        sourceU = 0.5 + (targetCenterOffsetMhz - frame.z) / bandwidth
            + (freqUnit - 0.5) * target / bandwidth;
    }
    float bins = max(texCols - 1.0, 1.0);
    return vec2(fract(sourceU * bins), bandwidth / (target * bins));
}

// Straight line between the two bins around freqUnit.
float linearDbmAt(float freqUnit, float sampleAge, float rows)
{
    vec2 phase = binPhaseAt(freqUnit, sampleAge);
    float lower = freqUnit - phase.x * phase.y;
    vec2 a = effectiveDbmAt(lower, sampleAge, rows);
    vec2 b = effectiveDbmAt(lower + phase.y, sampleAge, rows);
    if (a.y < 0.5 || b.y < 0.5) {
        return phase.x < 0.5 ? a.x : b.x;
    }
    return mix(a.x, b.x, phase.x);
}

// Curve through the bins around freqUnit. It passes through every stored bin
// and never leaves the range of the two it joins, so no level is invented.
// Only frequency is interpolated; rows are still never blended in time.
vec2 curvedDbmAt(float freqUnit, float sampleAge, float rows)
{
    vec2 phase = binPhaseAt(freqUnit, sampleAge);
    float t = phase.x;
    float lower = freqUnit - t * phase.y;
    vec2 b = effectiveDbmAt(lower, sampleAge, rows);
    vec2 c = effectiveDbmAt(lower + phase.y, sampleAge, rows);
    if (b.y < 0.5 || c.y < 0.5) {
        return t < 0.5 ? b : c;
    }
    vec2 a = effectiveDbmAt(lower - phase.y, sampleAge, rows);
    vec2 d = effectiveDbmAt(lower + 2.0 * phase.y, sampleAge, rows);
    float p0 = a.y < 0.5 ? b.x : a.x;
    float p3 = d.y < 0.5 ? c.x : d.x;
    float curve = b.x + 0.5 * t * (c.x - p0
        + t * (2.0 * p0 - 5.0 * b.x + 4.0 * c.x - p3
        + t * (3.0 * (b.x - c.x) + p3 - p0)));
    return vec2(clamp(curve, min(b.x, c.x), max(b.x, c.x)), 1.0);
}

// Ridge height at a surface point as a fraction of the plot height.
float surfaceHeightAt(float freqUnit, float sampleAge, float rows)
{
    float dbm = linearDbmAt(freqUnit, sampleAge, rows);
    float strength = clamp((dbm - floorDbm) / max(rangeDb, 1.0), 0.0, 1.0);
    return pow(strength, max(zCurve, 0.05)) * frontMaxRidgeFrac;
}

vec2 ridgeNdcAt(float freqUnit, float dbm, float geometryV)
{
    float strengthLinear = clamp(
        (dbm - floorDbm) / max(rangeDb, 1.0), 0.0, 1.0);
    float strengthHeight =
        pow(strengthLinear, max(zCurve, 0.05));
    float width = dssDepthScale(geometryV);
    float plotX = 0.5 + (freqUnit - 0.5) * width;
    float baselineY =
        mix(1.0, 1.0 - depthSpanFrac, geometryV);
    float ridge =
        strengthHeight * frontMaxRidgeFrac * width;
    float topY = baselineY - ridge;
    return vec2(plotX * 2.0 - 1.0, 1.0 - topY * 2.0);
}

void main()
{
    float u = inVert.x;
    float sourceV = inVert.y;  // discrete retained-row age
    float rows = max(texRows, 1.0);
    float distanceRows = max(scrollDistanceRows, 1.0);
    float depthRows = max(visibleRows, 1.0);
    float encodedEdge = inVert.z;
    bool ribbonOutline = encodedEdge <= -10.0;
    float ribbonCode = -encodedEdge;
    bool overlayLayer = ribbonOutline
        ? ribbonCode >= 20.0
        : (encodedEdge >= 2.0 || encodedEdge <= -2.0);
    float edge = ribbonOutline
        ? -1.0
        : (encodedEdge >= 2.0
               ? encodedEdge - 2.0
               : (encodedEdge <= -2.0 ? -1.0 : encodedEdge));
    float ribbonLocalCode = overlayLayer
        ? ribbonCode - 20.0
        : ribbonCode - 10.0;
    float ribbonSide = ribbonLocalCode < 0.5 ? -1.0 : 1.0;
    vRibbonCoord = ribbonOutline ? ribbonSide : 0.0;
    float sourceAge = sourceV * depthRows;
    float scrollPhase = clamp(
        scrollProgressRows / distanceRows, 0.0, 1.0);
    float remainingRows = clamp(
        distanceRows - scrollProgressRows, 0.0, distanceRows);
    bool boundaryRow =
        sourceAge < 0.5 || sourceAge > depthRows - 1.5;
    float sampleAge;
    float geometryV;
    if (ribbonOutline) {
        // Keep the dense white ridge stack phase-stable. Crossfade whole exact
        // FFT shapes at each fixed depth instead of either morphing their
        // heights or translating their raster coverage through subpixels.
        sampleAge =
            sourceAge + (overlayLayer ? 0.0 : distanceRows);
        geometryV = dssDepthForAge(sourceAge);
        vLayerAlpha =
            overlayLayer ? scrollPhase : 1.0 - scrollPhase;
    } else if (boundaryRow) {
        sampleAge =
            sourceAge + (overlayLayer ? 0.0 : distanceRows);
        geometryV = dssDepthForAge(sourceAge);
        vLayerAlpha = overlayLayer ? scrollPhase : 1.0;
    } else {
        sampleAge = sourceAge;
        geometryV = dssDepthForAge(sourceAge - remainingRows);
        vLayerAlpha = overlayLayer ? 1.0 : 0.0;
    }

    // Smooth style: an interior row is a ribbon of surface reaching to the next
    // nearer row instead of a curtain hanging to the plot floor, so its lower
    // edge IS that row's crest. Both edges keep their exact retained row and
    // move together, so heights are still never interpolated in time. The
    // fixed front and back rows stay curtains and close the surface.
    bool smoothSurface = surfaceSheen.a > 0.5 && !ribbonOutline;
    if (smoothSurface && !boundaryRow) {
        // Whole ages, one formula: the edge two ribbons share is bit-identical,
        // so no hairline can open between them.
        sampleAge = floor(sourceAge + 0.5) - (edge > 0.5 ? 1.0 : 0.0);
        geometryV = dssDepthForAge(sampleAge - remainingRows);
        edge = 0.0;
    }
    if (smoothSurface && vLayerAlpha <= 0.0) {
        // Never visible: skip the sampling and leave the clip volume.
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        vLut = 0.0;
        vDepth = 0.0;
        vEdge = 0.0;
        vBoundaryFade = 0.0;
        vFrequency = 0.0;
        vOverlayLayer = 0.0;
        vSideDistance = 0.0;
        vLight = 1.0;
        vSheen = 0.0;
        return;
    }

    // Sample texel CENTRES on both axes so Nearest filtering can't pick up the
    // neighbouring row/column. rowOffset already carries the row half-texel; the
    // column maps geometry u in [0,1] onto centre (u*(cols-1)+0.5)/cols.
    // A zoom-created gap is not an amplitude measurement. Pin it to the
    // baseline before both height and colour mapping so later range changes
    // cannot recolour or lift it, while leaving row/layer visibility untouched.
    float freqUnit = dssFreqUnit(u);
    if (smoothSurface && u > 0.0 && u < 1.0) {
        // Columns and bins drift in and out of step across the plot. Move the
        // nearest column onto each bin, or a one-bin signal between two
        // columns would be drawn too low.
        vec2 phase = binPhaseAt(freqUnit, sampleAge);
        float toBin = (phase.x < 0.5 ? -phase.x : 1.0 - phase.x) * phase.y;
        float halfColumn = 0.505 * rowSpanFactor / max(meshCols - 1.0, 1.0);
        if (abs(toBin) <= halfColumn) {
            freqUnit += toBin;
        }
    }
    vec2 sampled = smoothSurface
        ? curvedDbmAt(freqUnit, sampleAge, rows)
        : effectiveDbmAt(freqUnit, sampleAge, rows);
    float dbm = sampled.x;
    // Linear strength drives COLOUR (LUT[sLin] = dbmToRgb(floor+sLin*range),
    // matching the CPU path); the zCurve lift applies to HEIGHT only.
    float sLin = clamp((dbm - floorDbm) / max(rangeDb, 1.0), 0.0, 1.0);
    float sH   = pow(sLin, max(zCurve, 0.05));   // non-linear Z: lift floor band
    float colorStrength = clamp(
        (dbm - floorDbm) / max(colorRangeDb, 1.0), 0.0, 1.0);

    // Receding perspective trapezoid in plot space [0,1] (0,0 = top-left).
    // Unchanged: rowSpanFactor widened the frequency range the row COVERS, not
    // the way a frequency maps to screen. A row wider than the viewport simply
    // has its ends fall outside [0,1] and get clipped, which is exactly the
    // near-row overflow that closes the wedge.
    float w = dssDepthScale(geometryV);                // narrows with depth
    float plotX = 0.5 + (freqUnit - 0.5) * w;
    float baseY = mix(1.0, 1.0 - depthSpanFrac,
                      geometryV);                       // baseline rises with depth
    float ridge = sH * frontMaxRidgeFrac * w;          // far ridges shorter
    float topY  = baseY - ridge;                       // up = smaller y
    float plotY = edge > 0.5 ? 1.0 : topY;
    // Distance from this column to the nearer silhouette edge, in plot-width
    // units. It reaches 0 at both mesh ends, so the side fade always applies
    // there; on a widened row those ends sit outside the plot and the fade is
    // clipped away with them, which is why widening shows no fade band inside
    // the viewport.
    vSideDistance = min(u, 1.0 - u) * rowSpanFactor * w;

    vec2 ndc = vec2(plotX * 2.0 - 1.0, 1.0 - plotY * 2.0);
    if (ribbonOutline) {
        // Metal's one-pixel line primitives toggle coverage as the mesh moves
        // through subpixels, producing a whole-surface strobe. Expand each
        // outline into a two-pixel screen-space ribbon; the fragment shader
        // analytically softens its edges.
        // One MESH column, which is no longer one texel: the mesh is wider than
        // the viewport so its column pitch is the tangent's natural step.
        float du = 1.0 / max(meshCols - 1.0, 1.0);
        float previousU = max(u - du, 0.0);
        float nextU = min(u + du, 1.0);
        float previousFreq = dssFreqUnit(previousU);
        float nextFreq = dssFreqUnit(nextU);
        vec2 previousNdc = ridgeNdcAt(
            previousFreq,
            effectiveDbmAt(previousFreq, sampleAge, rows).x, geometryV);
        vec2 nextNdc = ridgeNdcAt(
            nextFreq,
            effectiveDbmAt(nextFreq, sampleAge, rows).x, geometryV);
        vec2 viewportHalf =
            vec2(max(plotWidthPx, 1.0), max(plotHeightPx, 1.0)) * 0.5;
        vec2 tangentPx = (nextNdc - previousNdc) * viewportHalf;
        vec2 normalPx = length(tangentPx) > 0.0001
            ? normalize(vec2(-tangentPx.y, tangentPx.x))
            : vec2(0.0, 1.0);
        vec2 pixelToNdc = 1.0 / viewportHalf;
        if (u <= 0.0 || u >= 1.0) {
            // A perpendicular ribbon offset moves the endpoint sideways by an
            // amount that changes with the last FFT segment's slope. Against
            // the black outside of the perspective surface, the stacked row
            // endpoints then form a crawling one-pixel silhouette. Use a butt
            // boundary at the exact side plane: stable X and a fixed vertical
            // AA width. Interior vertices retain the perpendicular ribbon.
            ndc.y += ribbonSide * pixelToNdc.y;
        } else {
            ndc += normalPx * ribbonSide * pixelToNdc;
        }
    }
    gl_Position = vec4(ndc, 0.0, 1.0);

    // Restore the original curtain palette mapping: ridge = full amplitude
    // colour, floor = a dimmer share of that same amplitude colour.
    vLut = edge > 0.5 ? colorStrength * 0.6 : colorStrength;
    vDepth = clamp(geometryV / max(backDepth, 1.0), 0.0, 1.0);
    vEdge  = edge;
    // Frequency in viewport units, which is what the slice-shadow decals expect.
    // Now leaves [0,1] on a widened row; vSideDistance carries the silhouette.
    vFrequency = freqUnit;
    // Feather the widened wedge where no channel had data, instead of extruding
    // a flat floor plateau out to the plot edge. vBoundaryFade already fades the
    // curtain toward bgFill and dims the ridge, and discards at zero, so folding
    // coverage in here needs no fragment-shader change. Inside the on-screen
    // viewport an uncovered bin keeps its existing floor rendering.
    float insideViewport =
        (freqUnit >= 0.0 && freqUnit <= 1.0) ? 1.0 : 0.0;
    vBoundaryFade = clamp(validRows - sampleAge, 0.0, 1.0)
        * max(insideViewport, sampled.y);
    vOverlayLayer = overlayLayer ? 1.0 : 0.0;

    // Light the crest from the upper left, slightly in front. Slopes come from
    // the retained rows themselves, so the light travels with the surface.
    vLight = 1.0;
    vSheen = 0.0;
    if (smoothSurface && edge < 0.5) {
        float du = 2.0 / max(texCols - 1.0, 1.0);
        float left = surfaceHeightAt(freqUnit - du, sampleAge, rows);
        float right = surfaceHeightAt(freqUnit + du, sampleAge, rows);
        float farther = surfaceHeightAt(freqUnit, sampleAge + 2.0, rows);
        float center = sH * frontMaxRidgeFrac;
        float aspect = max(plotHeightPx, 1.0) / max(plotWidthPx, 1.0);
        // Compress the slopes: noise gets a gentle relief and the cliff beside
        // a strong signal stays colored instead of falling into black.
        float across = (left - right) * aspect / (2.0 * du);
        float along = (center - farther) * 5.0;
        vec3 normal = normalize(vec3(
            across / (1.0 + abs(across)), 1.9, along / (1.0 + abs(along))));
        const vec3 lightDir = vec3(-0.4650, 0.7750, 0.4280);
        float level = 0.7750;
        vLight = 1.0 + (dot(normal, lightDir) - level) * 1.1;
        vSheen = pow(clamp(dot(normal, vec3(-0.5145, 0.7717, 0.3738)), 0.0, 1.0), 24.0);
    }
}
