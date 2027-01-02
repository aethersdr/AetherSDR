#include "SpectrumWidget.h"
#include "RoundedMenu.h"
#include "PanMenuGlass.h"
#include "CanonIndicators.h"
#include "models/DiversityPairPolicy.h"
#include "SpectrumTraceBins.h"
#include "SpectrumChromeGeometry.h"
#include "SmartMtrLabelStrip.h"
#include "SpectrumSquelchLogic.h"
#include "ScopedChildWidget.h"

#include "SliceToneCues.h"
#include "gui/FftHeatMap.h"
#include "gui/FftLineWidth.h"
#include "gui/FftTraceDecomb.h"
#include "gui/FftTraceSmoothing.h"
#include "gui/SpectrumGrid.h"
#include "DbmRangeTransition.h"
#include "DssDcEdgeMath.h"
#include "DssSupplementalCoverage.h"
#include "KiwiSdrTraceMath.h"
#include "NativeWidgetTopology.h"
#include "PanadapterRenderScheduler.h"
#include "PanadapterMessageOverlay.h"
#include "PanViewLockPolicy.h"
#include "SoftwareOpenGlRequest.h"
#include "SpectrumOverlayMenu.h"
#include "RfGainPresentation.h"
#include "WaterfallLevelMap.h"
#include "VfoWidget.h"
#include "DisplaySettings.h"
#include "MacCursorCompat.h"
#include "SliceColors.h"
#include "SliceColorManager.h"
#include "SliceLabel.h"
#include "SpotLabelPolicy.h"
#include "core/EibiClient.h"
#include "core/backends/NoiseFloorAutoAdjustGate.h"
#include "NoiseFloorEstimator.h"
#include "WaterfallImpulseBlanker.h"

#include <functional>
#include <utility>

#include <QVariant>
#include <QVariantAnimation>

#ifdef AETHER_GPU_SPECTRUM
#include <rhi/qrhi.h>
#include <QFile>
#endif

#ifdef Q_OS_MACOS
#include <malloc/malloc.h>
#elif defined(Q_OS_LINUX) && defined(__GLIBC__)
#include <malloc.h>
#endif

#include <QPainter>
#include <QPainterPath>
#include <QResizeEvent>
#include <QScopeGuard>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QNativeGestureEvent>
#include <QGestureEvent>
#include <QPinchGesture>
#include <QMenu>
#include <QAction>
#include <QActionGroup>
#include <QToolTip>
#include <QDialog>
#include <QFormLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLineEdit>
#include <QComboBox>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFrame>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <QApplication>
#include <QAccessible>
#include <QAccessibleValueChangeEvent>
#include <QAccessibleWidget>
#include <QBuffer>
#include <QCoreApplication>
#include <QCursor>
#include <QGuiApplication>
#include <QImageIOHandler>
#include <QImageReader>
#include <QClipboard>
#include <QDesktopServices>
#include <QEvent>
#include <QHelpEvent>
#include <QStringList>
#include <QUrl>
#include "core/AppSettings.h"
#include "WsjtxOverlayConfig.h"
#include "core/DisplayPresence.h"
#include "core/KiwiSdrProtocol.h"
#include "InteractionSettings.h"
#include "models/BandPlanManager.h"
#include "models/BandDefs.h"
#include <QDateTime>
#include <QTimeZone>
#include <QElapsedTimer>
#include <QVarLengthArray>
#include <QtCore/qfloat16.h>
#include "core/LogManager.h"
#include "core/PerfTelemetry.h"
#include <QSoundEffect>
#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <cstring>
#include <limits>
#include <memory>
#include <utility>
#include "core/ThemeManager.h"
#include "core/WaterfallRate.h"

namespace AetherSDR {

bool SpectrumWidget::s_starstruckMode = false;
QSoundEffect* SpectrumWidget::s_starstruckSound = nullptr;

namespace {

constexpr int kDssMaxIncrementalUploadRows = 8;
constexpr qint64 kDssFftPixelScaleSettleMs = 750;

#ifdef AETHER_GPU_SPECTRUM
// std140 float count of the waterfall UBO — must match the Uniforms block in
// texturedquad.frag AND texturedquad_rowframes.frag, the buffer allocs in
// initWaterfallPipeline(), and the uniforms[] writer in renderGpuFrame().
constexpr int kWaterfallUboFloats = 12;

QSize evenAlignedRhiSize(QSize size)
{
    if (size.isEmpty()) {
        return size;
    }
    size.rwidth() += size.width() & 1;
    size.rheight() += size.height() & 1;
    return size;
}

bool waterfallGpuFrequencyPreviewRequested()
{
    if (!qEnvironmentVariableIsSet("AETHER_WF_GPU_PREVIEW")) {
        return true;
    }
    return qEnvironmentVariableIntValue("AETHER_WF_GPU_PREVIEW") != 0;
}

bool waterfallFrameTextureFailureForced()
{
    return qEnvironmentVariableIsSet("AETHER_AUTOMATION")
        && qEnvironmentVariableIntValue(
               "AETHER_AUTOMATION_FORCE_WF_FRAME_TEXTURE_FAILURE") != 0;
}

bool waterfallFrameResizeFailureForced()
{
    return qEnvironmentVariableIsSet("AETHER_AUTOMATION")
        && qEnvironmentVariableIntValue(
               "AETHER_AUTOMATION_FORCE_WF_FRAME_RESIZE_FAILURE") != 0;
}

bool rhiFailureForcedForAutomation()
{
    return qEnvironmentVariableIsSet("AETHER_AUTOMATION")
        && qEnvironmentVariableIntValue(
               "AETHER_AUTOMATION_FORCE_RHI_FAILURE") != 0;
}
#endif

#ifdef AETHER_GPU_SPECTRUM
constexpr bool kGpuSpectrumBuild = true;
#else
constexpr bool kGpuSpectrumBuild = false;
#endif

constexpr int dssVerticesPerStrip(int columns)
{
    // One layer of one row: two triangles per mesh column.
    return (DssRenderer::meshColumns(columns) - 1) * 6;
}

// The surface, stored back to front. Only the fixed back and front rows
// crossfade between two layers; the shader hides the first layer of every
// other row, so it is not stored. At 1536 columns that is about 17 MiB for 96
// rows and 68 MiB for 384. Built when a size changes, never while scrolling.
constexpr int dssFillStrips(int rows)
{
    return rows + 2;
}

// Strips to skip when only the nearest `drawn` rows hold data.
constexpr int dssSkippedFillStrips(int rows, int drawn)
{
    return drawn >= rows ? 0 : 1 + rows - drawn;
}

// Ridge outlines crossfade on every row, so they keep both layers.
constexpr int dssVerticesPerLineRow(int columns)
{
    return dssVerticesPerStrip(columns) * 2;
}

constexpr int kMaxWaterfallRowsPerUpdate = 1;
static_assert(
    kMaxWaterfallRowsPerUpdate <= DssRenderer::kTransitionRows,
    "DSS transition reserve must hold every row in one scroll update");

void appendDssVertex(QVector<float>& vertices, float u, float v, float edge)
{
    vertices << u << v << edge;
}

struct VfoPos {
    int sliceId;
    int x;
    VfoWidget* w;
    int splitPartner;
    const SpectrumWidget::SliceOverlay* overlay;
};

VfoWidget::FlagDir singleVfoFlagDirectionForOverlay(
    const SpectrumWidget::SliceOverlay& overlay,
    VfoWidget* widget,
    int markerX,
    int spectrumWidth)
{
    if (drawsRttyToneCues(overlay.mode, overlay.rttyMarkRelative)) {
        return VfoWidget::ForceRight;
    }

    const bool defaultOnLeft = VfoWidget::defaultFlagOnLeftForMode(overlay.mode);
    const bool previousOnLeft = widget ? widget->onLeft() : defaultOnLeft;
    return VfoWidget::autoDirectionForSingleFlag(
        markerX, widget ? widget->width() : 0, spectrumWidth,
        defaultOnLeft, previousOnLeft);
}

VfoWidget::FlagDir deconflictedVfoFlagDirection(
    const QVector<VfoPos>& vfos, int index, int panelWidth, int spectrumWidth)
{
    const int previousMarkerX = index > 0 ? vfos[index - 1].x : 0;
    const int nextMarkerX = index + 1 < vfos.size() ? vfos[index + 1].x : 0;
    const bool previousOnLeft = vfos[index].w ? vfos[index].w->onLeft() : true;
    return VfoWidget::autoDirectionForDeconflictedFlag(
        index, vfos.size(), vfos[index].x, previousMarkerX, nextMarkerX,
        panelWidth, spectrumWidth, previousOnLeft);
}

bool flagDirectionOnLeft(VfoWidget::FlagDir dir)
{
    return dir == VfoWidget::ForceLeft || dir == VfoWidget::LockLeft;
}

bool overlayIsDiversityPairCandidate(const SpectrumWidget::SliceOverlay& overlay)
{
    return overlay.diversity;
}

bool overlaysAreAttachedDiversityPair(const SpectrumWidget::SliceOverlay* active,
                                      const SpectrumWidget::SliceOverlay& overlay)
{
    if (!active || active->sliceId == overlay.sliceId) {
        return false;
    }
    // Every overlay here is on this widget's pan, so the shared rule's
    // partner index decides. Until both overlays carry a usable index, the
    // same-pan fallback keeps them attached, as before #7448.
    auto view = [](const SpectrumWidget::SliceOverlay& o) {
        DiversityPairPolicy::SliceView v;
        v.sliceId = o.sliceId;
        v.diversity = o.diversity;
        v.parent = o.diversityParent;
        v.child = o.diversityChild;
        v.diversityIndex = o.diversityIndex;
        // Non-empty on purpose, so the policy's same-pan fallback applies
        // and an overlay pair with no role or index metadata stays attached.
        v.panId = QStringLiteral("this-pan");
        return v;
    };
    return DiversityPairPolicy::isSamePair(view(*active), view(overlay));
}

int diversityOrderKeyForVfo(const VfoPos& vfo)
{
    if (!vfo.overlay) {
        return 1000 + std::max(vfo.sliceId, 0);
    }

    return VfoWidget::diversityPairOrderKey(
        vfo.overlay->diversityParent,
        vfo.overlay->diversityChild,
        vfo.sliceId);
}

void assignSplitPairDirections(const QVector<VfoPos>& vfos,
                               QMap<int, VfoWidget::FlagDir>& dirMap)
{
    for (int i = 0; i < vfos.size(); ++i) {
        if (vfos[i].splitPartner < 0) {
            continue;
        }
        if (dirMap.contains(vfos[i].sliceId)) {
            continue;
        }

        int partnerIndex = -1;
        for (int j = 0; j < vfos.size(); ++j) {
            if (vfos[j].sliceId == vfos[i].splitPartner) {
                partnerIndex = j;
                break;
            }
        }
        if (partnerIndex < 0) {
            continue;
        }
        if (dirMap.contains(vfos[partnerIndex].sliceId)) {
            continue;
        }

        // Split partners stay locked to opposite sides regardless of edge
        // proximity (#2663).  Flipping a partner near an edge collapses both
        // panels onto the same side and makes the RX/TX pair overlap.
        const int leftIndex = (vfos[i].x <= vfos[partnerIndex].x) ? i : partnerIndex;
        const int rightIndex = (leftIndex == i) ? partnerIndex : i;
        dirMap[vfos[leftIndex].sliceId] = VfoWidget::LockLeft;
        dirMap[vfos[rightIndex].sliceId] = VfoWidget::LockRight;
    }
}

void assignDiversityPairDirections(const QVector<VfoPos>& vfos,
                                   QMap<int, VfoWidget::FlagDir>& dirMap)
{
    QVector<int> diversityIndices;
    for (int i = 0; i < vfos.size(); ++i) {
        if (!vfos[i].overlay || dirMap.contains(vfos[i].sliceId)) {
            continue;
        }
        if (!overlayIsDiversityPairCandidate(*vfos[i].overlay)) {
            continue;
        }
        diversityIndices.append(i);
    }

    std::sort(diversityIndices.begin(), diversityIndices.end(),
              [&vfos](int lhs, int rhs) {
        const int lhsKey = diversityOrderKeyForVfo(vfos[lhs]);
        const int rhsKey = diversityOrderKeyForVfo(vfos[rhs]);
        if (lhsKey != rhsKey) {
            return lhsKey < rhsKey;
        }
        return vfos[lhs].sliceId < vfos[rhs].sliceId;
    });

    // One pan can hold more than one pair (#7468). In sort order, the first of
    // a pair is its DIV parent when the radio reports one, else the lower slice
    // ID: it locks LEFT to match SmartSDR, its partner RIGHT (#7640).
    for (int i = 0; i < diversityIndices.size(); ++i) {
        const VfoPos& first = vfos[diversityIndices[i]];
        if (dirMap.contains(first.sliceId)) {
            continue;
        }
        for (int j = i + 1; j < diversityIndices.size(); ++j) {
            const VfoPos& second = vfos[diversityIndices[j]];
            // Two parents or two children are never a pair, even before the
            // radio has sent partner indices.
            const bool sameRole =
                (first.overlay->diversityParent && second.overlay->diversityParent)
                || (first.overlay->diversityChild && second.overlay->diversityChild);
            if (dirMap.contains(second.sliceId) || sameRole
                || !overlaysAreAttachedDiversityPair(first.overlay, *second.overlay)) {
                continue;
            }
            dirMap[first.sliceId] = VfoWidget::diversityPairFlagDir(0);
            dirMap[second.sliceId] = VfoWidget::diversityPairFlagDir(1);
            break;
        }
    }
}

void assignModeForcedDirections(const QVector<SpectrumWidget::SliceOverlay>& overlays,
                                QMap<int, VfoWidget::FlagDir>& dirMap)
{
    for (const SpectrumWidget::SliceOverlay& overlay : overlays) {
        if (drawsRttyToneCues(overlay.mode, overlay.rttyMarkRelative)) {
            // Runs after the diversity and split passes: a pair lock wins (#7215).
            const auto locked = dirMap.constFind(overlay.sliceId);
            const bool isLocked = locked != dirMap.constEnd();
            dirMap[overlay.sliceId] = VfoWidget::rttyFlagDir(
                isLocked, isLocked ? *locked : VfoWidget::Auto);
        }
    }
}

} // namespace

inline QColor kAetherBrandBlue() { return AetherSDR::ThemeManager::instance().color("color.accent"); }
inline QColor kAetherBrandGreen() { return AetherSDR::ThemeManager::instance().color("color.accent.success"); }
inline QColor kConnectionTextColor() { return AetherSDR::ThemeManager::instance().color("color.text.primary"); }
static constexpr float kMinDisplayDbm = -180.0f;
static constexpr float kMaxDisplayDbm = 80.0f;
static constexpr float kMinDisplayRangeDb = 10.0f;
static constexpr float kMaxDisplayRangeDb = 180.0f;
// The WtrFall Rate control's bounds. Four local constants used to spell these
// out — two named …LineDurationMs and two named …RatePercent — for one 1..100
// range that is a RATE either way. Aliasing them onto the single definition in
// core/WaterfallRate.h is the point of that header: the pacer, the time axis and
// this widget cannot disagree about the range if there is only one of it. (#4606)
static constexpr int kWaterfallRateMin = AetherSDR::WaterfallRate::kMin;
static constexpr int kWaterfallRateMax = AetherSDR::WaterfallRate::kMax;
// A real millisecond floor, for the fallback repaint timers below — deliberately
// NOT the rate minimum, which used to stand in for it and happened to share the
// value 1.
static constexpr int kWaterfallFallbackMinIntervalMs = 1;
static constexpr float kKiwiSdrWaterfallMinDbm = -255.0f;
static constexpr float kKiwiSdrWaterfallMaxDbm = 0.0f;
static constexpr int kNativeWaterfallFallbackMinTimeoutMs = 2000;
static constexpr int kNativeWaterfallFallbackMaxTimeoutMs = 20000;
static constexpr int kNativeWaterfallRateChangeGraceMaxMs = 14000;
static constexpr int kPanDragFrameMs = 33;
static constexpr int kPanDragCommandMs = 33;
static constexpr int kPanDragSettleMs = 160;
static constexpr int kFrequencyRangeCommandMs = 33;
static constexpr int kFrequencyRangeSettleMs = 300;
static constexpr int kResizeBufferSettleMs = 120;
// Receiver AGC recovery window after TX→RX (#2117). Frames inside it read
// several dB hot, so they neither feed waterfall history nor anchor a scale.
static constexpr qint64 kPostTxAgcSettleMs = 400;
static constexpr float kDbmReleasePreviewChangeThresholdDb = 0.05f;
static constexpr float kDbmReleaseRebaseMinImprovementDb = 0.75f;
static constexpr int kFilterEdgeGrabPx = 8;
static constexpr int kFilterPassbandMinBodyPx = 6;
static constexpr int kMaxFftDisplayTracePoints = 8192;
static constexpr int kFftDisplayOversample = 4;
static constexpr float kFftDisplaySpatialSmoothBlend = 0.75f;
static constexpr float kFftLineFeatherPx = 1.0f;
static constexpr float kFftLineFeatherAlpha = 0.22f;
static constexpr float kFftLineCoreAlpha = 0.90f;
static constexpr const char* kSliceCursorOverrideActiveProperty =
    "_aetherSliceCursorOverrideActive";
static constexpr const char* kSliceCursorOverrideHadCursorProperty =
    "_aetherSliceCursorOverrideHadCursor";
static constexpr const char* kSliceCursorOverrideShapeProperty =
    "_aetherSliceCursorOverrideShape";

static bool mhzNearlyEqual(double a, double b)
{
    return std::abs(a - b) <= 1.0e-6;
}

static float clampDbmBottom(float bottomDbm)
{
    if (!std::isfinite(bottomDbm)) {
        return kMinDisplayDbm;
    }
    return std::clamp(bottomDbm,
                      kMinDisplayDbm,
                      kMaxDisplayDbm - kMinDisplayRangeDb);
}

static float clampDbmRangeForBottom(float bottomDbm, float rangeDb)
{
    bottomDbm = clampDbmBottom(bottomDbm);
    if (!std::isfinite(rangeDb)) {
        rangeDb = kMinDisplayRangeDb;
    }
    const float maxRangeForBottom =
        std::min(kMaxDisplayRangeDb, kMaxDisplayDbm - bottomDbm);
    return std::clamp(rangeDb,
                      kMinDisplayRangeDb,
                      std::max(kMinDisplayRangeDb, maxRangeForBottom));
}

static float clampDbmRefForRange(float refDbm, float rangeDb)
{
    if (!std::isfinite(rangeDb)) {
        rangeDb = kMinDisplayRangeDb;
    }
    rangeDb = std::clamp(rangeDb, kMinDisplayRangeDb, kMaxDisplayRangeDb);
    if (!std::isfinite(refDbm)) {
        return kMinDisplayDbm + rangeDb;
    }
    return std::clamp(refDbm,
                      kMinDisplayDbm + rangeDb,
                      kMaxDisplayDbm);
}

static bool clampDbmRange(float& minDbm, float& maxDbm)
{
    if (!std::isfinite(minDbm) || !std::isfinite(maxDbm)) {
        return false;
    }

    minDbm = std::max(minDbm, kMinDisplayDbm);
    maxDbm = std::min(maxDbm, kMaxDisplayDbm);
    if (maxDbm - minDbm > kMaxDisplayRangeDb) {
        minDbm = maxDbm - kMaxDisplayRangeDb;
    }
    if (maxDbm - minDbm < kMinDisplayRangeDb) {
        maxDbm = std::min(kMaxDisplayDbm, minDbm + kMinDisplayRangeDb);
        minDbm = std::min(minDbm, maxDbm - kMinDisplayRangeDb);
        minDbm = std::max(minDbm, kMinDisplayDbm);
    }
    return true;
}

struct FftFloorClipStats {
    int finiteBins{0};
    int minValueBins{0};
    int longestMinRunBins{0};
};

static FftFloorClipStats fftFloorClipStats(const QVector<float>& bins)
{
    FftFloorClipStats stats;
    float frameMinDbm = std::numeric_limits<float>::infinity();
    for (const float value : bins) {
        if (!std::isfinite(value)) {
            continue;
        }
        frameMinDbm = std::min(frameMinDbm, value);
        ++stats.finiteBins;
    }
    if (stats.finiteBins == 0) {
        return stats;
    }

    int currentMinRunBins = 0;
    for (const float value : bins) {
        if (std::isfinite(value)
            && std::abs(value - frameMinDbm) <= 0.01f) {
            ++stats.minValueBins;
            ++currentMinRunBins;
            stats.longestMinRunBins =
                std::max(stats.longestMinRunBins, currentMinRunBins);
        } else {
            currentMinRunBins = 0;
        }
    }
    return stats;
}

static Qt::CursorShape normalizedSpectrumCursorShape(Qt::CursorShape shape)
{
#ifdef Q_OS_MACOS
    // Preserve SpectrumWidget's established vertical split appearance.
    if (shape == Qt::SplitVCursor) {
        return Qt::SizeVerCursor;
    }
#endif
    return macSafeCursorShape(shape);
}

static void setCursorOverride(QWidget* widget, Qt::CursorShape shape)
{
    if (!widget) {
        return;
    }
    if (!widget->property(kSliceCursorOverrideActiveProperty).toBool()) {
        widget->setProperty(kSliceCursorOverrideHadCursorProperty,
                            widget->testAttribute(Qt::WA_SetCursor));
        widget->setProperty(kSliceCursorOverrideShapeProperty,
                            static_cast<int>(widget->cursor().shape()));
        widget->setProperty(kSliceCursorOverrideActiveProperty, true);
    }
    widget->setCursor(normalizedSpectrumCursorShape(shape));
}

static void clearCursorOverride(QWidget* widget)
{
    if (!widget
        || !widget->property(kSliceCursorOverrideActiveProperty).toBool()) {
        return;
    }

    const bool hadCursor =
        widget->property(kSliceCursorOverrideHadCursorProperty).toBool();
    const Qt::CursorShape previousShape = static_cast<Qt::CursorShape>(
        widget->property(kSliceCursorOverrideShapeProperty).toInt());
    widget->setProperty(kSliceCursorOverrideActiveProperty, false);
    widget->setProperty(kSliceCursorOverrideHadCursorProperty, QVariant());
    widget->setProperty(kSliceCursorOverrideShapeProperty, QVariant());
    if (hadCursor) {
        widget->setCursor(previousShape);
    } else {
        widget->unsetCursor();
    }
}

static int filterInteriorGrabPx(int loX, int hiX, int grabPx)
{
    const int widthPx = std::abs(hiX - loX);
    if (widthPx <= kFilterPassbandMinBodyPx) {
        return 0;
    }
    return std::min(grabPx, (widthPx - kFilterPassbandMinBodyPx - 1) / 2);
}

static int filterEdgeHitAtPixel(int mx, int loX, int hiX, int grabPx)
{
    const int left = std::min(loX, hiX);
    const int right = std::max(loX, hiX);
    const bool insidePassband = mx >= left && mx <= right;
    if (insidePassband && right - left <= kFilterPassbandMinBodyPx) {
        return 0;
    }

    const int insideGrabPx = filterInteriorGrabPx(loX, hiX, grabPx);
    const bool lowIsLeft = loX <= hiX;
    const bool lowHit = lowIsLeft
        ? (mx >= loX - grabPx && mx <= loX + insideGrabPx)
        : (mx >= loX - insideGrabPx && mx <= loX + grabPx);
    const bool highHit = lowIsLeft
        ? (mx >= hiX - insideGrabPx && mx <= hiX + grabPx)
        : (mx >= hiX - grabPx && mx <= hiX + insideGrabPx);

    if (lowHit && highHit) {
        return (std::abs(mx - loX) <= std::abs(mx - hiX)) ? -1 : 1;
    }
    if (lowHit) {
        return -1;
    }
    if (highHit) {
        return 1;
    }
    return 0;
}

static bool filterPassbandBodyHitAtPixel(int mx, int loX, int hiX, int grabPx)
{
    const int left = std::min(loX, hiX);
    const int right = std::max(loX, hiX);
    return mx >= left && mx <= right
        && filterEdgeHitAtPixel(mx, loX, hiX, grabPx) == 0;
}

// One clamp, because there is one value. This used to be a pair —
// lineDurationToRatePercent / ratePercentToLineDuration — modelling a conversion
// between a duration and a percent; both were identity clamps over 1..100 and
// the static_asserts below pinned the identity. Keeping two names for it was
// what let "line duration" read as a unit rather than as a wire field name.
// (#4606)
static constexpr int clampWaterfallRate(int rate)
{
    return std::clamp(rate, kWaterfallRateMin, kWaterfallRateMax);
}

static float clampedCatmullRom(float p0, float p1, float p2, float p3, float t)
{
    const float t2 = t * t;
    const float t3 = t2 * t;
    const float value = 0.5f * ((2.0f * p1)
        + (-p0 + p2) * t
        + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2
        + (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
    const float lo = std::min(p1, p2);
    const float hi = std::max(p1, p2);
    return std::clamp(value, lo, hi);
}

// 1 is the slowest end of the control and 100 the fastest; the value travels to
// a Flex verbatim as `line_duration`, and is converted for a self-shaping
// backend through core/WaterfallRate.h. Neither end is a millisecond.
static_assert(clampWaterfallRate(1) == 1);
static_assert(clampWaterfallRate(100) == 100);
static_assert(clampWaterfallRate(0) == 1);
static_assert(clampWaterfallRate(101) == 100);

// The rate-to-cadence laws live in core/WaterfallRate.h so RadioModel's row
// pacer lands on the same cadence. `shapedLocally` picks the law; the two
// differ by >10x mid-slider, and a wrong seed (before measured row timestamps
// take over) is a visible time-axis jump on every rate change.
static float lineDurationToVisualMsPerRow(int lineDurationMs, bool shapedLocally)
{
    return shapedLocally
        ? AetherSDR::WaterfallRate::localMsPerRow(lineDurationMs)
        : AetherSDR::WaterfallRate::flexMsPerRow(lineDurationMs);
}

static bool spotMarkersVisuallyEqual(const QVector<SpectrumWidget::SpotMarker>& lhs,
                                     const QVector<SpectrumWidget::SpotMarker>& rhs)
{
    constexpr double kFrequencyEpsilonMhz = 1.0e-6;

    if (lhs.size() != rhs.size()) {
        return false;
    }

    for (qsizetype i = 0; i < lhs.size(); ++i) {
        const SpectrumWidget::SpotMarker& a = lhs.at(i);
        const SpectrumWidget::SpotMarker& b = rhs.at(i);
        if (a.callsign != b.callsign || a.mode != b.mode
            || std::abs(a.freqMhz - b.freqMhz) > kFrequencyEpsilonMhz
            || a.color != b.color
            || a.backgroundColor != b.backgroundColor
            || a.dxccColor != b.dxccColor
            || a.source != b.source) {
            return false;
        }
    }

    return true;
}

static bool spotMarkersVisuallyEqualInRange(
    const QVector<SpectrumWidget::SpotMarker>& lhs,
    const QVector<SpectrumWidget::SpotMarker>& rhs,
    double minFreqMhz,
    double maxFreqMhz)
{
    constexpr double kFrequencyEpsilonMhz = 1.0e-6;
    const auto inRange = [minFreqMhz, maxFreqMhz](const SpectrumWidget::SpotMarker& m) {
        return m.freqMhz >= minFreqMhz && m.freqMhz <= maxFreqMhz;
    };

    qsizetype i = 0;
    qsizetype j = 0;
    while (true) {
        while (i < lhs.size() && !inRange(lhs.at(i))) {
            ++i;
        }
        while (j < rhs.size() && !inRange(rhs.at(j))) {
            ++j;
        }
        if (i >= lhs.size() && j >= rhs.size()) {
            return true;
        }
        // Hit rectangles address the original vectors by index. An offscreen
        // insertion ahead of a visible spot invalidates that index, even if
        // the visible text, color and frequency match.
        if (i >= lhs.size() || j >= rhs.size() || i != j) {
            return false;
        }
        const SpectrumWidget::SpotMarker& a = lhs.at(i++);
        const SpectrumWidget::SpotMarker& b = rhs.at(j++);
        if (a.callsign != b.callsign || a.mode != b.mode
            || std::abs(a.freqMhz - b.freqMhz) > kFrequencyEpsilonMhz
            || a.color != b.color
            || a.backgroundColor != b.backgroundColor
            || a.dxccColor != b.dxccColor
            || a.source != b.source) {
            return false;
        }
    }
}

static QImage coverCrop(const QImage& image, const QSize& targetSize)
{
    const QImage expanded = image.scaled(
        targetSize, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
    const int cx = std::max(0, (expanded.width() - targetSize.width()) / 2);
    const int cy = std::max(0, (expanded.height() - targetSize.height()) / 2);
    return expanded.copy(cx, cy, targetSize.width(), targetSize.height());
}

static QImage decodeBackgroundImage(const QByteArray& encoded)
{
    QBuffer buffer;
    buffer.setData(encoded);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    reader.setAutoTransform(true);
    return reader.read();
}

static QImage loadScaledBackgroundImage(const QByteArray& encoded, const QSize& targetSize)
{
    if (encoded.isEmpty() || targetSize.isEmpty()) {
        return {};
    }
    QBuffer buffer;
    buffer.setData(encoded);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    reader.setAutoTransform(true);
    const QSize origSize = reader.size();
    if (origSize.isValid() && !origSize.isEmpty()) {
        // The decoder scales and clips in encoded coordinates before it
        // applies EXIF orientation. A quarter turn swaps the target axes.
        const QSize crop = reader.transformation().testFlag(QImageIOHandler::TransformationRotate90)
            ? targetSize.transposed() : targetSize;
        const QSize expandedSize = origSize.scaled(crop, Qt::KeepAspectRatioByExpanding);
        reader.setScaledSize(expandedSize);
        const int cx = std::max(0, (expandedSize.width() - crop.width()) / 2);
        const int cy = std::max(0, (expandedSize.height() - crop.height()) / 2);
        reader.setScaledClipRect(QRect(QPoint(cx, cy), crop));
        QImage img = reader.read();
        if (img.size() == targetSize) {
            return img;
        }
    }
    const QImage fallback = decodeBackgroundImage(encoded);
    if (fallback.isNull()) {
        return {};
    }
    return coverCrop(fallback, targetSize);
}

class PerfInputScope {
public:
    explicit PerfInputScope(const char* kind)
        : m_kind(kind),
          m_enabled(PerfTelemetry::instance().enabled()),
          m_startNs(m_enabled ? PerfTelemetry::nowNs() : 0)
    {
    }

    ~PerfInputScope()
    {
        if (!m_enabled)
            return;
        PerfTelemetry::instance().recordInputEvent(
            m_kind,
            static_cast<double>(PerfTelemetry::nowNs() - m_startNs) / 1000000.0);
    }

private:
    const char* m_kind;
    bool m_enabled;
    qint64 m_startNs;
};

class PerfUpdateScope {
public:
    enum class Kind {
        Panadapter,
        Waterfall
    };

    explicit PerfUpdateScope(Kind kind)
        : m_kind(kind),
          m_enabled(PerfTelemetry::instance().enabled()),
          m_startNs(m_enabled ? PerfTelemetry::nowNs() : 0)
    {
    }

    ~PerfUpdateScope()
    {
        if (!m_enabled)
            return;
        const double durationMs = static_cast<double>(PerfTelemetry::nowNs() - m_startNs) / 1000000.0;
        if (m_kind == Kind::Waterfall)
            PerfTelemetry::instance().recordWaterfallUpdate(durationMs);
        else
            PerfTelemetry::instance().recordPanUpdate(durationMs);
    }

private:
    Kind m_kind;
    bool m_enabled;
    qint64 m_startNs;
};

template <typename F>
class ScopeExit {
public:
    explicit ScopeExit(F&& fn)
        : m_fn(std::forward<F>(fn))
    {
    }

    ~ScopeExit()
    {
        m_fn();
    }

    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;

private:
    F m_fn;
};

template <typename F>
ScopeExit<F> makeScopeExit(F&& fn)
{
    return ScopeExit<F>(std::forward<F>(fn));
}

static QString formatFlagFrequency(double freqMhz)
{
    const long long hz = static_cast<long long>(std::llround(freqMhz * 1.0e6));
    const int mhzPart = static_cast<int>(hz / 1000000);
    const int khzPart = static_cast<int>((hz / 1000) % 1000);
    const int hzPart = static_cast<int>(hz % 1000);
    return QString("%1.%2.%3")
        .arg(mhzPart)
        .arg(khzPart, 3, 10, QChar('0'))
        .arg(hzPart, 3, 10, QChar('0'));
}

static QString formatFreqScaleLabel(double freqMhz, int decimals)
{
    QString label = QString::number(freqMhz, 'f', decimals);
    const qsizetype dot = label.indexOf(QLatin1Char('.'));
    if (dot < 0) {
        return label;
    }

    const qsizetype minDecimals = std::min(decimals, 3);
    const qsizetype minLength = dot + 1 + minDecimals;
    while (label.size() > minLength && label.endsWith(QLatin1Char('0'))) {
        label.chop(1);
    }
    return label;
}

// Waterfall colour scheme gradient cache. Presets resolve through ThemeManager
// `color.waterfall.colormap.*` gradient tokens, cached per theme load because
// intensityToRgb/fftDbmToRgb run per pixel. Invalidated on
// ThemeManager::themeChanged (connected in the constructor); lazily populated.

namespace {

struct WfStopsCache {
    std::array<std::vector<WfGradientStop>, static_cast<int>(WfColorScheme::Count)> stops;
    bool initialized = false;
    // Bumped whenever the theme reloads the stops. Combined with the selected
    // scheme it identifies the exact 256-entry LUT a run of RGB rows was
    // rendered with — see SpectrumWidget::waterfallPaletteToken().
    quint64 generation = 0;
};

WfStopsCache& wfStopsCache()
{
    static WfStopsCache c;
    return c;
}

const char* wfSchemeToken(WfColorScheme s)
{
    switch (s) {
    case WfColorScheme::Grayscale: return "color.waterfall.colormap.grayscale";
    case WfColorScheme::BlueGreen: return "color.waterfall.colormap.blueGreen";
    case WfColorScheme::Fire:      return "color.waterfall.colormap.fire";
    case WfColorScheme::Plasma:    return "color.waterfall.colormap.plasma";
    case WfColorScheme::Purple:    return "color.waterfall.colormap.purple";
    case WfColorScheme::Glacier:   return "color.waterfall.colormap.glacier";
    default:                       return "color.waterfall.colormap.default";
    }
}

bool sameWfStops(const std::vector<WfGradientStop>& a,
                 const std::vector<WfGradientStop>& b)
{
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].pos != b[i].pos || a[i].r != b[i].r
            || a[i].g != b[i].g || a[i].b != b[i].b) {
            return false;
        }
    }
    return true;
}

void rebuildWfStopsCacheFromTheme()
{
    auto& c = wfStopsCache();
    auto& tm = ThemeManager::instance();
    bool changed = !c.initialized;
    for (int i = 0; i < static_cast<int>(WfColorScheme::Count); ++i) {
        const QBrush br = tm.brush(QString::fromLatin1(
            wfSchemeToken(static_cast<WfColorScheme>(i))));
        std::vector<WfGradientStop> v;
        if (br.gradient()) {
            for (const auto& gs : br.gradient()->stops()) {
                WfGradientStop s;
                s.pos = static_cast<float>(gs.first);
                s.r   = gs.second.red();
                s.g   = gs.second.green();
                s.b   = gs.second.blue();
                v.push_back(s);
            }
        }
        // Fallback so a missing/malformed token still produces a usable
        // black→white ramp instead of a divide-by-zero on the first paint.
        if (v.size() < 2)
            v = { {0.0f, 0, 0, 0}, {1.0f, 255, 255, 255} };
        if (!sameWfStops(v, c.stops[i])) {
            changed = true;
        }
        c.stops[i] = std::move(v);
    }
    c.initialized = true;
    // Bump only on a real stop change. Every SpectrumWidget rebuilds this
    // shared cache on themeChanged, so an unconditional bump would leave each
    // widget's palette token stale the moment the next widget's handler ran.
    if (changed) {
        ++c.generation;
    }
}

quint64 wfStopsCacheGeneration()
{
    return wfStopsCache().generation;
}

} // namespace

const WfGradientStop* wfSchemeStops(WfColorScheme scheme, int& count)
{
    auto& c = wfStopsCache();
    if (!c.initialized)
        rebuildWfStopsCacheFromTheme();
    const auto& v = c.stops[static_cast<int>(scheme)];
    count = static_cast<int>(v.size());
    return v.data();
}

// Interpolate a normalized value t (0–1) through the given gradient stops.
static QRgb interpolateGradient(float t, const WfGradientStop* stops, int n)
{
    int i = 0;
    while (i < n - 2 && stops[i + 1].pos < t) ++i;
    const float seg = (t - stops[i].pos) / (stops[i + 1].pos - stops[i].pos);
    const int r = static_cast<int>(stops[i].r + seg * (stops[i + 1].r - stops[i].r));
    const int g = static_cast<int>(stops[i].g + seg * (stops[i + 1].g - stops[i].g));
    const int b = static_cast<int>(stops[i].b + seg * (stops[i + 1].b - stops[i].b));
    return qRgb(qBound(0, r, 255), qBound(0, g, 255), qBound(0, b, 255));
}

#ifdef AETHER_GPU_SPECTRUM
static bool qrhiDeviceNameLooksSoftware(const QString& deviceName)
{
    const QString lower = deviceName.toLower();
    return lower.contains(QStringLiteral("llvmpipe"))
        || lower.contains(QStringLiteral("softpipe"))
        || lower.contains(QStringLiteral("swiftshader"))
        || lower.contains(QStringLiteral("software"))
        || lower.contains(QStringLiteral("warp"))
        || lower.contains(QStringLiteral("microsoft basic render"));
}
#endif

static void reclaimUnusedLargeHeapPages()
{
#ifdef Q_OS_MACOS
    // Return empty Malloc Large / small-magazine pages to the kernel after
    // tearing down 3D mesh VBOs/textures so 3D -> 2D releases physical RAM.
    malloc_zone_pressure_relief(nullptr, 0);
#elif defined(Q_OS_LINUX) && defined(__GLIBC__)
    // glibc can retain the freed 256-row chunks in its heap arenas.
    malloc_trim(0);
#endif
}

QString SpectrumWidget::rendererDescription() const
{
#ifdef AETHER_GPU_SPECTRUM
    if (m_rhiFailure.failed()) {
        return m_rhiFailure.rendererDescription();
    }

    QRhi* currentRhi = rhi();
    if (!currentRhi) {
        return QStringLiteral("QRhi initializing");
    }

    const QString backendName = QString::fromLatin1(currentRhi->backendName());
    const QRhiDriverInfo driverInfo = currentRhi->driverInfo();
    const QString deviceName = QString::fromUtf8(driverInfo.deviceName).trimmed();
    const bool softwareOpenGl = currentRhi->backend() == QRhi::OpenGLES2
        && softwareOpenGlRequested();
    const bool cpuDevice = driverInfo.deviceType == QRhiDriverInfo::CpuDevice
        || softwareOpenGl
        || qrhiDeviceNameLooksSoftware(deviceName);

    QStringList details;
    details << backendName;
    if (!deviceName.isEmpty()) {
        details << deviceName;
    }
    if (softwareOpenGl) {
        details << QStringLiteral("software OpenGL");
    }

    return QStringLiteral("%1 QRhi (%2)")
        .arg(cpuDevice ? QStringLiteral("CPU") : QStringLiteral("GPU"),
             details.join(QStringLiteral("; ")));
#else
    return QStringLiteral("CPU QPainter");
#endif
}

void SpectrumWidget::setRenderScheduler(PanadapterRenderScheduler* scheduler)
{
    if (m_renderScheduler == scheduler) {
        return;
    }

    m_renderScheduler = scheduler;
    m_presentPending = false;
    m_presentCoalesceClock.invalidate();
}

QVariantMap SpectrumWidget::automationRhiSnapshot() const
{
    QVariantMap m;
    m[QStringLiteral("panIndex")] = m_panIndex;
    m[QStringLiteral("name")] = objectName();
    m[QStringLiteral("visible")] = isVisible();
    const qreal dpr = devicePixelRatioF();
    m[QStringLiteral("widthPx")] = width();
    m[QStringLiteral("heightPx")] = height();
    m[QStringLiteral("dpr")] = dpr;
#ifdef Q_OS_MACOS
    appendNativeWidgetTopology(m, *this);
#endif
#ifdef AETHER_GPU_SPECTRUM
    m[QStringLiteral("gpu")] = true;
    m[QStringLiteral("renderer")] = rendererDescription();
    m[QStringLiteral("rendererFailed")] = m_rhiFailure.failed();
    m[QStringLiteral("rendererFailureReason")] = m_rhiFailure.reason();
    const QSize fixed = fixedColorBufferSize();
    // Qt treats fixedColorBufferSize() as automatic when either dimension is
    // non-positive; normalize every such representation to the bridge's
    // -1,-1 sentinel.
    const bool autoSized = fixed.isEmpty();
    m[QStringLiteral("colorBufferAutoSized")] = autoSized;
    m[QStringLiteral("colorBufferW")] = autoSized ? -1 : fixed.width();
    m[QStringLiteral("colorBufferH")] = autoSized ? -1 : fixed.height();
    // QSize() is already (-1,-1); keep the JSON sentinel explicit so the
    // automation contract cannot be mistaken for a real zero-sized texture.
    const QSize unsetTextureSize(-1, -1);
    const QSize overlaySize = m_ovGpuTex ? m_ovGpuTex->pixelSize() : unsetTextureSize;
    const QSize backgroundSize = m_bgGpuTex ? m_bgGpuTex->pixelSize() : unsetTextureSize;
    const QSize waterfallTextureSize =
        m_wfGpuTex ? m_wfGpuTex->pixelSize() : unsetTextureSize;
    const QSize waterfallImageSize = m_waterfall.size();
    m[QStringLiteral("overlayTextureW")] = overlaySize.width();
    m[QStringLiteral("overlayTextureH")] = overlaySize.height();
    m[QStringLiteral("backgroundTextureW")] = backgroundSize.width();
    m[QStringLiteral("backgroundTextureH")] = backgroundSize.height();
    m[QStringLiteral("waterfallTextureW")] = waterfallTextureSize.width();
    m[QStringLiteral("waterfallTextureH")] = waterfallTextureSize.height();
    m[QStringLiteral("waterfallImageW")] = waterfallImageSize.width();
    m[QStringLiteral("waterfallImageH")] = waterfallImageSize.height();
    // The upload is safe whenever the GPU texture can hold the CPU image, i.e.
    // texture >= image in both dimensions. initWaterfallPipeline floors the
    // texture at 64x64, so a smaller retained image is still a safe (larger)
    // texture; asserting exact equality here would false-negative that safe
    // pop-out case, so report the fits-within invariant the field documents.
    m[QStringLiteral("waterfallTextureMatchesImage")] =
        !waterfallImageSize.isEmpty()
        && waterfallTextureSize.width() >= waterfallImageSize.width()
        && waterfallTextureSize.height() >= waterfallImageSize.height();
    m[QStringLiteral("fullFrameTexturesEvenAligned")] =
        !overlaySize.isEmpty() && !backgroundSize.isEmpty()
        && (overlaySize.width() % 2 == 0) && (overlaySize.height() % 2 == 0)
        && (backgroundSize.width() % 2 == 0) && (backgroundSize.height() % 2 == 0);
#else
    m[QStringLiteral("gpu")] = false;
#endif
    return m;
}

QVariantMap SpectrumWidget::panstatsSnapshot(bool reset)
{
    const double secs = std::max(0.001, m_panStats.sinceMs() / 1000.0);
    const auto msPerSec = [secs](quint64 us) { return (us / 1000.0) / secs; };

    QVariantMap m;
    m[QStringLiteral("panIndex")] = m_panIndex;
    m[QStringLiteral("name")] = objectName();
    m[QStringLiteral("visible")] = isVisible();
    m[QStringLiteral("widthPx")] = width();
    m[QStringLiteral("heightPx")] = height();
    m[QStringLiteral("dpr")] = devicePixelRatioF();
    m[QStringLiteral("renderMode")] =
        m_spectrumRenderMode == SpectrumRenderMode::Mode3D
            ? QStringLiteral("3D") : QStringLiteral("2D");
    m[QStringLiteral("renderer")] = rendererDescription();
    m[QStringLiteral("sinceMs")] = static_cast<qlonglong>(m_panStats.sinceMs());
    m[QStringLiteral("fftAverage")] = m_fftAverage;
    m[QStringLiteral("fftFps")] = m_fftFps;
    m[QStringLiteral("fftWeightedAverage")] = m_fftWeightedAvg;
    m[QStringLiteral("fftSmoothing")] = m_fftSmoothing;
    m[QStringLiteral("fftDecombHz")] = m_fftDecombHz;
    // The 1..100 rate control value, not milliseconds — the key used to say
    // Ms and carried a rate, which is the misreport #4606 exists to end.
    m[QStringLiteral("waterfallRate")] = m_wfLineDuration;
    m[QStringLiteral("waterfallSource")] = m_kiwiSdrWaterfallActive
        ? QStringLiteral("kiwi") : QStringLiteral("flex");

    m[QStringLiteral("fftFramesPerSec")] = m_panStats.updateSpectrumCalls / secs;
    m[QStringLiteral("ingestMsPerSec")] = msPerSec(m_panStats.updateSpectrumUs);
    m[QStringLiteral("gpuFramesPerSec")] = m_panStats.gpuFrames / secs;
    // Main-thread budget consumed preparing + encoding GPU frames, in
    // "ms per wall second" — the single number to compare before/after.
    m[QStringLiteral("gpuFrameMsPerSec")] = msPerSec(m_panStats.gpuFrameUs);
    m[QStringLiteral("avgGpuFrameUs")] = m_panStats.gpuFrames
        ? static_cast<double>(m_panStats.gpuFrameUs) / m_panStats.gpuFrames : 0.0;
    m[QStringLiteral("fftBuildMsPerSec")] = msPerSec(m_panStats.fftBuildUs);
    m[QStringLiteral("fftVboBytesPerSec")] =
        static_cast<double>(m_panStats.fftVboBytes) / secs;
    m[QStringLiteral("overlayRebuildsPerSec")] = m_panStats.overlayRebuilds / secs;
    m[QStringLiteral("overlayRebuildMsPerSec")] = msPerSec(m_panStats.overlayRebuildUs);
    m[QStringLiteral("overlayFrequencyRebuildsPerSec")] =
        m_panStats.overlayFrequencyRebuilds / secs;
    m[QStringLiteral("overlayFrequencyRebuildMsPerSec")] =
        msPerSec(m_panStats.overlayFrequencyRebuildUs);
    m[QStringLiteral("overlayUploadBytesPerSec")] =
        static_cast<double>(m_panStats.overlayUploadBytes) / secs;
    m[QStringLiteral("previewOverlayTransformsPerSec")] =
        m_panStats.previewOverlayTransforms / secs;
    m[QStringLiteral("previewOverlayCommitRefreshes")] =
        static_cast<qulonglong>(m_panStats.previewOverlayCommitRefreshes);
    m[QStringLiteral("previewScaleRefreshesPerSec")] =
        m_panStats.previewScaleRefreshes / secs;
    m[QStringLiteral("previewScalePaintMsPerSec")] =
        msPerSec(m_panStats.previewScalePaintUs);
    m[QStringLiteral("previewScaleUploadBytesPerSec")] =
        static_cast<double>(m_panStats.previewScaleUploadBytes) / secs;
    m[QStringLiteral("wfUploadBytesPerSec")] =
        static_cast<double>(m_panStats.wfUploadBytes) / secs;
    m[QStringLiteral("nativeWaterfallUpdatesPerSec")] =
        m_panStats.nativeWaterfallCalls / secs;
    m[QStringLiteral("nativeWaterfallUpdateMsPerSec")] =
        msPerSec(m_panStats.nativeWaterfallUs);
    m[QStringLiteral("nativeWaterfallHiddenUpdatesPerSec")] =
        m_panStats.nativeWaterfallHiddenCalls / secs;
    m[QStringLiteral("kiwiWaterfallUpdatesPerSec")] =
        m_panStats.kiwiWaterfallCalls / secs;
    m[QStringLiteral("kiwiWaterfallUpdateMsPerSec")] =
        msPerSec(m_panStats.kiwiWaterfallUs);
    m[QStringLiteral("kiwiWaterfallHiddenUpdatesPerSec")] =
        m_panStats.kiwiWaterfallHiddenCalls / secs;
    m[QStringLiteral("waterfallVisibleRowsPerSec")] =
        m_panStats.waterfallVisibleRows / secs;
    m[QStringLiteral("waterfallVisibleRowMsPerSec")] =
        msPerSec(m_panStats.waterfallVisibleRowUs);
    m[QStringLiteral("waterfallHistoryRowsPerSec")] =
        m_panStats.waterfallHistoryRows / secs;
    m[QStringLiteral("waterfallHistoryRowMsPerSec")] =
        msPerSec(m_panStats.waterfallHistoryRowUs);
    m[QStringLiteral("dssLiveRowsPerSec")] = m_panStats.dssLiveRows / secs;
    m[QStringLiteral("dssLiveMsPerSec")] = msPerSec(m_panStats.dssLiveUs);
    m[QStringLiteral("dssHiddenLiveRowsPerSec")] =
        m_panStats.dssHiddenLiveRows / secs;
    m[QStringLiteral("dssHistoryRowsPerSec")] = m_panStats.dssHistoryRows / secs;
    m[QStringLiteral("dssHistoryMsPerSec")] = msPerSec(m_panStats.dssHistoryUs);
    m[QStringLiteral("paintsPerSec")] = m_panStats.paintEvents / secs;
    m[QStringLiteral("paintMsPerSec")] = msPerSec(m_panStats.paintUs);

    quint64 cachedWaterfallVisibleBytes = 0;
    quint64 cachedWaterfallHistoryBytes = 0;
    quint64 dssFixedBytes = m_dss.fixedStorageBytes();
    quint64 dssHistoryBytes = m_dss.historyStorageBytes();
    quint64 dssCacheBytes = m_dss.cacheStorageBytes();
    int dssRendererCount = 1;
    auto accountState = [&](const WaterfallStreamState& state) {
        cachedWaterfallVisibleBytes += state.waterfall.isNull()
            ? 0 : static_cast<quint64>(state.waterfall.sizeInBytes());
        cachedWaterfallVisibleBytes += state.waterfallSupplemental.isNull()
            ? 0
            : static_cast<quint64>(
                state.waterfallSupplemental.sizeInBytes());
        cachedWaterfallVisibleBytes += static_cast<quint64>(
            state.visibleValues.allocatedBytes());
        cachedWaterfallHistoryBytes += static_cast<quint64>(
            state.waterfallHistory.allocatedBytes());
        cachedWaterfallHistoryBytes += static_cast<quint64>(
            state.waterfallSupplementalHistory.allocatedBytes());
        if (!state.dss.isNull()) {
            dssFixedBytes += state.dss->fixedStorageBytes();
            dssHistoryBytes += state.dss->historyStorageBytes();
            dssCacheBytes += state.dss->cacheStorageBytes();
            ++dssRendererCount;
        }
    };
    accountState(m_nativeWaterfallState);
    accountState(m_kiwiWaterfallState);
    for (auto it = m_kiwiProfileWaterfallStates.cbegin();
         it != m_kiwiProfileWaterfallStates.cend(); ++it) {
        accountState(it.value());
    }
    const quint64 currentWaterfallVisibleBytes = m_waterfall.isNull()
        ? 0 : static_cast<quint64>(m_waterfall.sizeInBytes());
    const quint64 currentWaterfallSupplementalVisibleBytes =
        m_waterfallSupplemental.isNull()
        ? 0
        : static_cast<quint64>(m_waterfallSupplemental.sizeInBytes());
    const quint64 currentWaterfallHistoryBytes = static_cast<quint64>(
        m_waterfallHistory.allocatedBytes()
        + m_waterfallSupplementalHistory.allocatedBytes());
    m[QStringLiteral("currentWaterfallVisibleBytes")] =
        static_cast<qulonglong>(
            currentWaterfallVisibleBytes
            + currentWaterfallSupplementalVisibleBytes
            + static_cast<quint64>(m_wfVisibleValues.allocatedBytes()));
    m[QStringLiteral("currentWaterfallHistoryBytes")] =
        static_cast<qulonglong>(currentWaterfallHistoryBytes);
    m[QStringLiteral("cachedWaterfallVisibleBytes")] =
        static_cast<qulonglong>(cachedWaterfallVisibleBytes);
    m[QStringLiteral("cachedWaterfallHistoryBytes")] =
        static_cast<qulonglong>(cachedWaterfallHistoryBytes);
    m[QStringLiteral("waterfallAllocatedBytes")] = static_cast<qulonglong>(
        currentWaterfallVisibleBytes
        + currentWaterfallSupplementalVisibleBytes
        + currentWaterfallHistoryBytes
        + cachedWaterfallVisibleBytes + cachedWaterfallHistoryBytes);
    m[QStringLiteral("dssRendererCount")] = dssRendererCount;
    m[QStringLiteral("dssFixedBytes")] = static_cast<qulonglong>(dssFixedBytes);
    m[QStringLiteral("dssHistoryBytes")] = static_cast<qulonglong>(dssHistoryBytes);
    m[QStringLiteral("dssCacheBytes")] = static_cast<qulonglong>(dssCacheBytes);
    m[QStringLiteral("dssAllocatedBytes")] = static_cast<qulonglong>(
        dssFixedBytes + dssHistoryBytes + dssCacheBytes);

    QVariantMap causes;
    for (auto it = m_panStats.dirtyCauses.cbegin();
         it != m_panStats.dirtyCauses.cend(); ++it)
        causes[QString::fromLatin1(it.key())] = static_cast<qulonglong>(it.value());
    m[QStringLiteral("overlayDirtyCauses")] = causes;

    if (!m_submissionIntervalsNs.isEmpty()) {
        QVector<qint64> sorted = m_submissionIntervalsNs;
        std::sort(sorted.begin(), sorted.end());
        const auto percentileMs = [&sorted](double p) {
            const qsizetype index = std::min(sorted.size() - 1,
                static_cast<qsizetype>(std::ceil(p * sorted.size()) - 1));
            return sorted[index] / 1.0e6;
        };
        m[QStringLiteral("submissionIntervalP50Ms")] = percentileMs(0.50);
        m[QStringLiteral("submissionIntervalP95Ms")] = percentileMs(0.95);
        m[QStringLiteral("submissionIntervalP99Ms")] = percentileMs(0.99);
        m[QStringLiteral("submissionIntervalMaxMs")] = sorted.last() / 1.0e6;
        m[QStringLiteral("submissionIntervalSamples")] = sorted.size();
        m[QStringLiteral("submissionIntervalSaturated")] =
            sorted.size() >= kMaxSubmissionIntervals;
    }
    if (reset) {
        m_panStats.reset();
        m_submissionIntervalsNs.clear();
        m_submissionClock.invalidate();
    }
    return m;
}

QVariantMap SpectrumWidget::renderSchedulerStatsSnapshot(bool reset)
{
    if (!m_renderScheduler) {
        QVariantMap stats;
        stats[QStringLiteral("enabled")] = false;
        return stats;
    }

    return m_renderScheduler->statsSnapshot(reset);
}

QVariantMap SpectrumWidget::automationDssSnapshot() const
{
    QVariantMap m;
    m[QStringLiteral("ok")] = true;
    m[QStringLiteral("panIndex")] = m_panIndex;
    m[QStringLiteral("visible")] = isVisible();
    m[QStringLiteral("kiwiActive")] = m_kiwiSdrWaterfallActive;
    m[QStringLiteral("live")] = m_wfLive;
    m[QStringLiteral("centerMhz")] = m_centerMhz;
    m[QStringLiteral("bandwidthMhz")] = m_bandwidthMhz;
    m[QStringLiteral("frequencyPreviewAvailable")] = frequencyPreviewAvailable();
    m[QStringLiteral("frequencyPreviewActive")] = m_frequencyPreviewActive;
    m[QStringLiteral("frequencyPreviewBaseCenterMhz")] =
        m_frequencyPreviewBaseCenterMhz;
    m[QStringLiteral("frequencyPreviewBaseBandwidthMhz")] =
        m_frequencyPreviewBaseBandwidthMhz;
    m[QStringLiteral("frequencyPreviewTargetCenterMhz")] =
        m_frequencyPreviewTargetCenterMhz;
    m[QStringLiteral("frequencyPreviewTargetBandwidthMhz")] =
        m_frequencyPreviewTargetBandwidthMhz;
    const FrequencyPreviewTransform previewTransform =
        frequencyPreviewTransform(
            FrequencyFrame{m_frequencyPreviewBaseCenterMhz,
                           m_frequencyPreviewBaseBandwidthMhz},
            FrequencyFrame{m_frequencyPreviewTargetCenterMhz,
                           m_frequencyPreviewTargetBandwidthMhz});
    m[QStringLiteral("frequencyPreviewScale")] = previewTransform.valid
        ? previewTransform.scale : 1.0;
    m[QStringLiteral("frequencyPreviewOffset")] = previewTransform.valid
        ? previewTransform.offset : 0.0;
    m[QStringLiteral("frequencyPreviewUpdateCount")] =
        static_cast<qulonglong>(m_frequencyPreviewUpdateCount);
    m[QStringLiteral("frequencyPreviewPresentCount")] =
        static_cast<qulonglong>(m_frequencyPreviewPresentCount);
    m[QStringLiteral("frequencyPreviewCommitCount")] =
        static_cast<qulonglong>(m_frequencyPreviewCommitCount);
    m[QStringLiteral("frequencyPreviewNativeVisibleRows")] =
        static_cast<qulonglong>(m_frequencyPreviewNativeVisibleRows);
    m[QStringLiteral("frequencyPreviewRemappedDssRows")] =
        static_cast<qulonglong>(m_frequencyPreviewRemappedDssRows);
    m[QStringLiteral("frequencyPreviewSuppressedViewportRebuilds")] =
        static_cast<qulonglong>(m_frequencyPreviewSuppressedViewportRebuilds);
    m[QStringLiteral("frequencyPreviewOverlayTransformCount")] =
        static_cast<qulonglong>(m_frequencyPreviewOverlayTransformCount);
    m[QStringLiteral("frequencyPreviewOverlayCommitRefreshCount")] =
        static_cast<qulonglong>(m_frequencyPreviewOverlayCommitRefreshCount);
    m[QStringLiteral("frequencyPreviewCommitLastMs")] =
        static_cast<double>(m_frequencyPreviewCommitLastNs) / 1000000.0;
    m[QStringLiteral("frequencyPreviewCommitMaxMs")] =
        static_cast<double>(m_frequencyPreviewCommitMaxNs) / 1000000.0;
#ifdef AETHER_GPU_SPECTRUM
    m[QStringLiteral("waterfallRowFrequencyFrames")] =
        m_wfPipelineMode == WaterfallPipelineMode::RowFrequencyFrames
        && m_wfFrameTexReady
        && m_wfSupplementalGpuTex != nullptr;
    m[QStringLiteral("waterfallPipelineReady")] =
        m_wfPipeline != nullptr && m_wfSrb != nullptr;
    m[QStringLiteral("waterfallPipelineMode")] =
        m_wfPipelineMode == WaterfallPipelineMode::RowFrequencyFrames
        ? QStringLiteral("rowFrequencyFrames")
        : QStringLiteral("legacy");
    m[QStringLiteral("waterfallPipelineFallbackReason")] =
        m_wfPipelineFallbackReason;
#endif
    if (m_wfVisibleRowCenterMhz.size() == m_waterfall.height()
        && !m_wfVisibleRowCenterMhz.isEmpty()) {
        double minCenterMhz = std::numeric_limits<double>::infinity();
        double maxCenterMhz = -std::numeric_limits<double>::infinity();
        int currentFrameRows = 0;
        int supplementalRows = 0;
        double supplementalMaxBandwidthMhz = 0.0;
        for (int row = 0; row < m_wfVisibleRowCenterMhz.size(); ++row) {
            const double rowCenterMhz = m_wfVisibleRowCenterMhz[row];
            const double rowBandwidthMhz = m_wfVisibleRowBwMhz[row];
            minCenterMhz = std::min(minCenterMhz, rowCenterMhz);
            maxCenterMhz = std::max(maxCenterMhz, rowCenterMhz);
            if (mhzNearlyEqual(rowCenterMhz, m_centerMhz)
                && mhzNearlyEqual(rowBandwidthMhz, m_bandwidthMhz)) {
                ++currentFrameRows;
            }
            if (row < m_wfVisibleSupplementalCenterMhz.size()
                && row < m_wfVisibleSupplementalBwMhz.size()
                && m_wfVisibleSupplementalCenterMhz[row] > 0.0
                && m_wfVisibleSupplementalBwMhz[row] > 0.0) {
                ++supplementalRows;
                supplementalMaxBandwidthMhz = std::max(
                    supplementalMaxBandwidthMhz,
                    m_wfVisibleSupplementalBwMhz[row]);
            }
        }
        m[QStringLiteral("waterfallVisibleFrameMinCenterMhz")] = minCenterMhz;
        m[QStringLiteral("waterfallVisibleFrameMaxCenterMhz")] = maxCenterMhz;
        m[QStringLiteral("waterfallVisibleCurrentFrameRows")] = currentFrameRows;
        m[QStringLiteral("waterfallVisibleSupplementalRows")] =
            supplementalRows;
        m[QStringLiteral("waterfallVisibleSupplementalMaxBandwidthMhz")] =
            supplementalMaxBandwidthMhz;
    }
    m[QStringLiteral("frequencyRangeCommandPending")] =
        m_frequencyRangeCommandThrottle.hasPending();
    m[QStringLiteral("frequencyRangeCommandCount")] =
        static_cast<qulonglong>(m_frequencyRangeCommandCount);
    m[QStringLiteral("historyOffsetRows")] = m_wfHistoryOffsetRows;
    m[QStringLiteral("maxHistoryOffsetRows")] = maxWaterfallHistoryOffsetRows();
    m[QStringLiteral("waterfallTimeMarkerSeconds")] = m_wfTimeMarkerSeconds;
    QVariantList timeMarkers;
    for (const WaterfallTimeMarker& marker : visibleWaterfallTimeMarkers(m_waterfall.height())) {
        timeMarkers.append(QVariantMap{
            {QStringLiteral("timestampMs"), marker.timestampMs},
            {QStringLiteral("y"), marker.y}});
    }
    m[QStringLiteral("waterfallTimeMarkers")] = timeMarkers;
    m[QStringLiteral("waterfallRows")] = m_waterfall.height();
    m[QStringLiteral("waterfallWidth")] = m_waterfall.width();
    m[QStringLiteral("waterfallWriteRow")] = m_wfWriteRow;
    m[QStringLiteral("waterfallScrollProgressRows")] =
        waterfallScrollProgressRows();
    m[QStringLiteral("waterfallScrollDistanceRows")] =
        m_waterfallScrollDistanceRows;
    m[QStringLiteral("waterfallPresentationMsPerRow")] =
        waterfallPresentationMsPerRow();
    m[QStringLiteral("waterfallTimeScaleMsPerRow")] =
        waterfallTimeScaleMsPerRow();
    m[QStringLiteral("flexWaterfallMsPerRow")] = m_wfMsPerRow;
    const auto kiwiCadence =
        m_kiwiWaterfallCadenceByProfile.constFind(m_kiwiSdrWaterfallProfileId);
    m[QStringLiteral("kiwiWaterfallCadenceValid")] =
        kiwiCadence != m_kiwiWaterfallCadenceByProfile.constEnd()
        && kiwiCadence.value().valid;
    m[QStringLiteral("kiwiWaterfallCadenceSamples")] =
        kiwiCadence != m_kiwiWaterfallCadenceByProfile.constEnd()
        ? kiwiCadence.value().sampleCount : 0;
    const auto kiwiTimeScaleAnchor =
        m_kiwiTimeScaleAnchorsByProfile.constFind(m_kiwiSdrWaterfallProfileId);
    m[QStringLiteral("kiwiWaterfallTimeScaleLocked")] =
        kiwiTimeScaleAnchor != m_kiwiTimeScaleAnchorsByProfile.constEnd()
        && kiwiTimeScaleAnchor.value().locked;
    m[QStringLiteral("waterfallScrollAnimating")] =
        m_waterfallScrollTimer && m_waterfallScrollTimer->isActive();
    m[QStringLiteral("waterfallHistoryRows")] = m_wfHistoryRowCount;
    m[QStringLiteral("waterfallScrollbackEnabled")] = m_wfScrollback.enabled;
    m[QStringLiteral("waterfallScrollbackMinutes")] = m_wfScrollback.minutes;
    m[QStringLiteral("waterfallSampleBits")] = m_wfScrollback.enabled ? 8 : 16;
    m[QStringLiteral("waterfallHistorySpanMs")] =
        m_wfHistoryRowCount > 0
        ? m_wfHistoryTimestamps.value(historyRowIndexForAge(0))
            - m_wfHistoryTimestamps.value(
                historyRowIndexForAge(m_wfHistoryRowCount - 1))
        : qint64{0};
#ifdef AETHER_GPU_SPECTRUM
    m[QStringLiteral("waterfallValuePipeline")] =
        m_wfValuePathActive && !m_wfScrollback.enabled;
    m[QStringLiteral("waterfallValueFallbackReason")] =
        m_wfValueFallbackReason;
#endif
    m[QStringLiteral("waterfallHistoryCapacityRows")] =
        m_waterfallHistory.capacityRows();
    m[QStringLiteral("waterfallHistoryWidth")] = m_waterfallHistory.width();
    m[QStringLiteral("waterfallHistoryAllocatedChunks")] =
        m_waterfallHistory.allocatedChunkCount();
    m[QStringLiteral("waterfallSupplementalHistoryAllocatedChunks")] =
        m_waterfallSupplementalHistory.allocatedChunkCount();
    m[QStringLiteral("resizeEventCount")] =
        static_cast<qulonglong>(m_resizeEventCount);
    m[QStringLiteral("resizeBufferCommitCount")] =
        static_cast<qulonglong>(m_resizeBufferCommitCount);
    m[QStringLiteral("resizeFrameHoldCount")] =
        static_cast<qulonglong>(m_resizeFrameHoldCount);
    m[QStringLiteral("resizePreviewFrameCount")] =
        static_cast<qulonglong>(m_resizePreviewFrameCount);
    m[QStringLiteral("resizeBufferPending")] =
        m_resizeBufferSettleTimer && m_resizeBufferSettleTimer->isActive();
    m[QStringLiteral("resizeBufferCommitLastMs")] =
        static_cast<double>(m_resizeBufferCommitLastNs) / 1000000.0;
    m[QStringLiteral("resizeBufferCommitMaxMs")] =
        static_cast<double>(m_resizeBufferCommitMaxNs) / 1000000.0;
#ifdef AETHER_GPU_SPECTRUM
    const QSize resizeRenderTargetSize =
        renderTarget() ? renderTarget()->pixelSize() : QSize(-1, -1);
    m[QStringLiteral("resizeRenderBufferWidth")] =
        resizeRenderTargetSize.width();
    m[QStringLiteral("resizeRenderBufferHeight")] =
        resizeRenderTargetSize.height();
#endif
    m[QStringLiteral("dssVisibleRows")] = m_dss.visibleRowCount();
    double dssFrameMinCenterMhz =
        std::numeric_limits<double>::infinity();
    double dssFrameMaxCenterMhz =
        -std::numeric_limits<double>::infinity();
    int dssFramedRows = 0;
    int dssCurrentFrameRows = 0;
    int dssSupplementalRows = 0;
    double dssSupplementalMaxBandwidthMhz = 0.0;
    int peakBin = -1;
    float peakDbm = -1000.0f;
    float frontMinDbm = -1000.0f;
    float frontMaxDbm = -1000.0f;
    float frontSpanDb = 0.0f;
    int frontMinValueBins = 0;
    int frontLongestFlatRunBins = 0;
    int maxMinValueBins = 0;
    int maxLongestFlatRunBins = 0;
    int flatRows = 0;
    int nonFlatRows = 0;
    for (int age = 0; age < m_dss.visibleRowCount(); ++age) {
        const double rowCenterMhz = m_dss.rowCenterMhzAtAge(age);
        const double rowBandwidthMhz = m_dss.rowBandwidthMhzAtAge(age);
        if (std::isfinite(rowCenterMhz)
            && std::isfinite(rowBandwidthMhz)
            && rowCenterMhz > 0.0 && rowBandwidthMhz > 0.0) {
            dssFrameMinCenterMhz =
                std::min(dssFrameMinCenterMhz, rowCenterMhz);
            dssFrameMaxCenterMhz =
                std::max(dssFrameMaxCenterMhz, rowCenterMhz);
            ++dssFramedRows;
            if (mhzNearlyEqual(rowCenterMhz, m_centerMhz)
                && mhzNearlyEqual(rowBandwidthMhz, m_bandwidthMhz)) {
                ++dssCurrentFrameRows;
            }
            const double supplementalCenterMhz =
                m_dss.rowSupplementalCenterMhzAtAge(age);
            const double supplementalBandwidthMhz =
                m_dss.rowSupplementalBandwidthMhzAtAge(age);
            if (std::isfinite(supplementalCenterMhz)
                && std::isfinite(supplementalBandwidthMhz)
                && supplementalCenterMhz > 0.0
                && supplementalBandwidthMhz > 0.0) {
                ++dssSupplementalRows;
                dssSupplementalMaxBandwidthMhz = std::max(
                    dssSupplementalMaxBandwidthMhz,
                    supplementalBandwidthMhz);
            }
        }

        const DssRenderer::RowStats rowStats = m_dss.rowStats(age);
        if (age == 0) {
            const int ring = m_dss.headRing();
            const float* row = m_dss.rowDataRing(ring);
            for (int column = 0; column < m_dss.cols(); ++column) {
                if (std::isfinite(row[column])
                    && (peakBin < 0 || row[column] > peakDbm)) {
                    peakBin = column;
                    peakDbm = row[column];
                }
            }
        }
        if (rowStats.finiteBins == 0) {
            continue;
        }
        const float rowSpanDb = rowStats.maxDbm - rowStats.minDbm;
        if (age == 0) {
            frontMinDbm = rowStats.minDbm;
            frontMaxDbm = rowStats.maxDbm;
            frontSpanDb = rowSpanDb;
            frontMinValueBins = rowStats.minValueBins;
            frontLongestFlatRunBins = rowStats.longestFlatRunBins;
        }
        maxMinValueBins = std::max(maxMinValueBins, rowStats.minValueBins);
        maxLongestFlatRunBins =
            std::max(maxLongestFlatRunBins, rowStats.longestFlatRunBins);
        if (rowSpanDb > 0.01f) {
            ++nonFlatRows;
        } else {
            ++flatRows;
        }
    }
    m[QStringLiteral("dssVisibleFramedRows")] = dssFramedRows;
    m[QStringLiteral("dssVisibleCurrentFrameRows")] =
        dssCurrentFrameRows;
    m[QStringLiteral("dssVisibleSupplementalRows")] =
        dssSupplementalRows;
    m[QStringLiteral("dssVisibleSupplementalMaxBandwidthMhz")] =
        dssSupplementalMaxBandwidthMhz;
    if (dssFramedRows > 0) {
        m[QStringLiteral("dssVisibleFrameMinCenterMhz")] =
            dssFrameMinCenterMhz;
        m[QStringLiteral("dssVisibleFrameMaxCenterMhz")] =
            dssFrameMaxCenterMhz;
    }
    m[QStringLiteral("dssRowGeneration")] =
        static_cast<qulonglong>(m_dss.rowGeneration());
    m[QStringLiteral("dssHistoryRows")] = m_dss.historyRowCount();
    m[QStringLiteral("dssHistoryCapacityRows")] = m_dss.historyCapacityRows();
    m[QStringLiteral("dssFftScaleSettling")] = flexDssFftScaleSettling();
    m[QStringLiteral("dssZoomFloorSyncQueued")] =
        m_dssZoomFloorSync.bandwidthChangeQueued();
    m[QStringLiteral("dssZoomFloorSyncWaiting")] =
        m_dssZoomFloorSync.waitingForFreshFrame();
    m[QStringLiteral("dssZoomFloorSyncAdjustmentAttempts")] =
        m_dssZoomFloorSync.adjustmentAttempts();
    m[QStringLiteral("dssDbmRangeEchoPending")] = m_pendingDbmRangeEcho;
    m[QStringLiteral("dssDbmRangeRebaseActive")] =
        m_dbmReleaseRebaseUntilMs
        > QDateTime::currentMSecsSinceEpoch();
    m[QStringLiteral("threeDSliceDepth")] = m_threeDSliceDepth;
    const QRect depthSpecRect(0, 0, width(), spectrumPixelHeight());
    const DssDepthGeometry depthGeometry =
        buildDssDepthGeometry(depthSpecRect, peekDssFloorDbm());
    m[QStringLiteral("dssDepthBandCount")] = depthGeometry.bands.size();
    m[QStringLiteral("dssDepthLineCount")] = depthGeometry.lines.size();
    if (depthGeometry.hasFirstProjection) {
        m[QStringLiteral("dssDepthFirstFrontX")] =
            depthGeometry.firstProjection.p1().x();
        m[QStringLiteral("dssDepthFirstFrontY")] =
            depthGeometry.firstProjection.p1().y();
        m[QStringLiteral("dssDepthFirstBackX")] =
            depthGeometry.firstProjection.p2().x();
        m[QStringLiteral("dssDepthFirstBackY")] =
            depthGeometry.firstProjection.p2().y();
    }
    m[QStringLiteral("dssFixedBytes")] =
        static_cast<qulonglong>(m_dss.fixedStorageBytes());
    m[QStringLiteral("dssHistoryBytes")] =
        static_cast<qulonglong>(m_dss.historyStorageBytes());
    m[QStringLiteral("dssCacheBytes")] =
        static_cast<qulonglong>(m_dss.cacheStorageBytes());
    m[QStringLiteral("dssAllocatedBytes")] =
        static_cast<qulonglong>(m_dss.allocatedBytes());
    m[QStringLiteral("waterfallHistoryBytes")] =
        static_cast<qulonglong>(m_waterfallHistory.allocatedBytes());

    // In inject's bin units, whatever the current style's column count.
    m[QStringLiteral("dssVisiblePeakBin")] = peakBin < 0
        ? peakBin : peakBin * DssRenderer::kCols / m_dss.cols();
    m[QStringLiteral("dssVisiblePeakDbm")] = peakDbm;
    m[QStringLiteral("dssVisibleFrontMinDbm")] = frontMinDbm;
    m[QStringLiteral("dssVisibleFrontMaxDbm")] = frontMaxDbm;
    m[QStringLiteral("dssVisibleFrontSpanDb")] = frontSpanDb;
    m[QStringLiteral("dssVisibleFrontMinValueBins")] = frontMinValueBins;
    m[QStringLiteral("dssVisibleFrontLongestFlatRunBins")] =
        frontLongestFlatRunBins;
    m[QStringLiteral("dssVisibleMaxMinValueBins")] = maxMinValueBins;
    m[QStringLiteral("dssVisibleMaxLongestFlatRunBins")] =
        maxLongestFlatRunBins;
    m[QStringLiteral("dssVisibleFlatRows")] = flatRows;
    m[QStringLiteral("dssVisibleNonFlatRows")] = nonFlatRows;

    const auto appendFftStats = [&m](const QString& prefix,
                                     const QVector<float>& bins) {
        if (bins.isEmpty()) {
            m[prefix + QStringLiteral("Bins")] = 0;
            return;
        }
        float minDbm = std::numeric_limits<float>::infinity();
        float maxDbm = -std::numeric_limits<float>::infinity();
        for (const float value : bins) {
            if (std::isfinite(value)) {
                minDbm = std::min(minDbm, value);
                maxDbm = std::max(maxDbm, value);
            }
        }
        int minValueBins = 0;
        int longestFlatRunBins = 0;
        int currentRun = 0;
        float previous = 0.0f;
        bool havePrevious = false;
        for (const float value : bins) {
            if (!std::isfinite(value)) {
                currentRun = 0;
                havePrevious = false;
                continue;
            }
            if (std::abs(value - minDbm) <= 0.01f) {
                ++minValueBins;
            }
            currentRun = havePrevious
                && std::abs(value - previous) <= 0.01f
                ? currentRun + 1 : 1;
            longestFlatRunBins = std::max(longestFlatRunBins, currentRun);
            previous = value;
            havePrevious = true;
        }
        m[prefix + QStringLiteral("Bins")] = bins.size();
        m[prefix + QStringLiteral("MinDbm")] = minDbm;
        m[prefix + QStringLiteral("MaxDbm")] = maxDbm;
        m[prefix + QStringLiteral("MinValueBins")] = minValueBins;
        m[prefix + QStringLiteral("LongestFlatRunBins")] =
            longestFlatRunBins;
    };
    appendFftStats(QStringLiteral("dssInputFft"), m_bins);
    appendFftStats(QStringLiteral("dssDisplayFft"), displaySpectrumBins());
    m[QStringLiteral("dssDisplayMinDbm")] = m_refLevel - m_dynamicRange;
    m[QStringLiteral("dssDisplayMaxDbm")] = m_refLevel;
    m[QStringLiteral("dssFloorAnchorDbm")] = m_dssFloorAnchorDbm;
    m[QStringLiteral("dssFloorAnchorValid")] = m_dssFloorAnchorValid;
    m[QStringLiteral("dssFloorDbm")] = peekDssFloorDbm();
    return m;
}

QVariantMap SpectrumWidget::automationDssReset(bool kiwiStream)
{
    if (!qEnvironmentVariableIsSet("AETHER_AUTOMATION")) {
        return QVariantMap{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("AETHER_AUTOMATION is not enabled")},
        };
    }

    clearFrequencyPreview();
    if (m_frequencyRangeSettleTimer) {
        m_frequencyRangeSettleTimer->stop();
    }
    if (m_frequencyRangeCommandTimer) {
        m_frequencyRangeCommandTimer->stop();
    }
    if (m_dssZoomFloorSyncTimer) {
        m_dssZoomFloorSyncTimer->stop();
    }
    m_frequencyRangeSettlePending = false;
    m_frequencyRangePendingValid = false;
    m_frequencyRangeCommandThrottle.clear();
    m_frequencyRangeCommandClock.invalidate();
    m_dssZoomFloorSync.clear();
    m_dssZoomFloorSyncNotBeforeMs = 0;
    m_frequencyPreviewUpdateCount = 0;
    m_frequencyPreviewPresentCount = 0;
    m_frequencyPreviewCommitCount = 0;
    m_frequencyPreviewNativeVisibleRows = 0;
    m_frequencyPreviewRemappedDssRows = 0;
    m_frequencyPreviewSuppressedViewportRebuilds = 0;
    m_frequencyPreviewOverlayTransformCount = 0;
    m_frequencyPreviewOverlayCommitRefreshCount = 0;
    m_frequencyPreviewCommitLastNs = 0;
    m_frequencyPreviewCommitMaxNs = 0;
    m_frequencyRangeCommandCount = 0;

    const int desiredWidth = !m_waterfall.isNull()
        ? m_waterfall.width()
        : std::max(512, contentWidth());
    const int chromeH = freqScaleH() + DIVIDER_H;
    const int desiredHeight = !m_waterfall.isNull()
        ? m_waterfall.height()
        : std::max(96, static_cast<int>(
              std::max(160, height() - chromeH) * (1.0f - m_spectrumFrac)));

    m_nativeWaterfallState = WaterfallStreamState{};
    m_kiwiWaterfallState = WaterfallStreamState{};
    m_kiwiProfileWaterfallStates.clear();
    m_kiwiSdrWaterfallAvailable = kiwiStream;
    m_kiwiSdrWaterfallActive = kiwiStream;
    resetCurrentWaterfallRowsForSize(
        QSize(desiredWidth, desiredHeight),
        QSize(desiredWidth, waterfallHistoryCapacityRows()));
    clearCurrentWaterfallRows();
    m_kiwiSdrWaterfallAvailable = kiwiStream;
    m_kiwiSdrWaterfallActive = kiwiStream;
    m_hasNativeWaterfall = !kiwiStream;
    m_lastNativeTileMs = m_hasNativeWaterfall
        ? QDateTime::currentMSecsSinceEpoch()
        : 0;
    m_waterfallFallbackActive = false;
    m_nextFallbackWaterfallRowMs = 0;
    m_nativeWaterfallFallbackHoldUntilMs = m_hasNativeWaterfall
        ? m_lastNativeTileMs + 60'000
        : 0;
    resetWfBlankerState();
    resetDssUploadState();
    update();

    QVariantMap snap = automationDssSnapshot();
    snap[QStringLiteral("reset")] = true;
    return snap;
}

QVariantMap SpectrumWidget::automationDssInjectRows(int count,
                                                    int firstPeakBin,
                                                    int stepBin,
                                                    bool kiwiStream,
                                                    double rowLowMhz,
                                                    double rowHighMhz)
{
    if (!qEnvironmentVariableIsSet("AETHER_AUTOMATION")) {
        return QVariantMap{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("AETHER_AUTOMATION is not enabled")},
        };
    }
    if (count <= 0) {
        return QVariantMap{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("row count must be positive")},
        };
    }
    const int maxRows = waterfallHistoryCapacityRows();
    if (count > maxRows) {
        return QVariantMap{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("row count exceeds retained waterfall history capacity")},
            {QStringLiteral("maxRows"), maxRows},
        };
    }

    if (m_waterfall.isNull() || m_waterfall.width() <= 0 || m_waterfall.height() <= 1) {
        const QVariantMap reset = automationDssReset(kiwiStream);
        if (!reset.value(QStringLiteral("ok")).toBool()) {
            return reset;
        }
    }

    if (kiwiStream) {
        setKiwiSdrWaterfallAvailable(true);
        setKiwiSdrWaterfallActive(true);
    } else if (m_kiwiSdrWaterfallActive) {
        setKiwiSdrWaterfallActive(false);
    }

    const int waterfallHistoryRowsBefore = m_wfHistoryRowCount;
    const int dssHistoryRowsBefore = m_dss.historyRowCount();
    const bool hasKiwiFrameOverride =
        kiwiStream && rowLowMhz >= 0.0 && rowHighMhz > rowLowMhz;
    const double kiwiRowLowMhz = hasKiwiFrameOverride
        ? rowLowMhz
        : m_centerMhz - m_bandwidthMhz * 0.5;
    const double kiwiRowHighMhz = hasKiwiFrameOverride
        ? rowHighMhz
        : m_centerMhz + m_bandwidthMhz * 0.5;
    for (int i = 0; i < count; ++i) {
        QVector<float> bins(DssRenderer::kCols, -120.0f);
        const qint64 peakValue = static_cast<qint64>(firstPeakBin)
            + static_cast<qint64>(i) * static_cast<qint64>(stepBin);
        const int peak = static_cast<int>(
            std::clamp<qint64>(peakValue, 0, DssRenderer::kCols - 1));
        bins[peak] = -30.0f;

        if (kiwiStream) {
            updateKiwiSdrWaterfallRow(bins,
                                      kiwiRowLowMhz,
                                      kiwiRowHighMhz,
                                      static_cast<quint32>(i));
        } else {
            pushWaterfallRow(bins, m_waterfall.width());
        }
    }

    QVariantMap snap = automationDssSnapshot();
    snap[QStringLiteral("injectedRows")] = count;
    snap[QStringLiteral("waterfallHistoryRowsBefore")] = waterfallHistoryRowsBefore;
    snap[QStringLiteral("waterfallHistoryRowsAdded")] =
        m_wfHistoryRowCount - waterfallHistoryRowsBefore;
    snap[QStringLiteral("dssHistoryRowsBefore")] = dssHistoryRowsBefore;
    snap[QStringLiteral("dssHistoryRowsAdded")] =
        m_dss.historyRowCount() - dssHistoryRowsBefore;
    snap[QStringLiteral("stream")] = kiwiStream
        ? QStringLiteral("kiwi")
        : QStringLiteral("native");
    if (kiwiStream) {
        snap[QStringLiteral("rowLowMhz")] = kiwiRowLowMhz;
        snap[QStringLiteral("rowHighMhz")] = kiwiRowHighMhz;
        const double viewLowMhz = m_centerMhz - m_bandwidthMhz * 0.5;
        const double viewHighMhz = m_centerMhz + m_bandwidthMhz * 0.5;
        const double overlapMhz = std::max(
            0.0,
            std::min(kiwiRowHighMhz, viewHighMhz)
                - std::max(kiwiRowLowMhz, viewLowMhz));
        snap[QStringLiteral("viewCoverage")] = m_bandwidthMhz > 0.0
            ? overlapMhz / m_bandwidthMhz
            : 0.0;
    }
    return snap;
}

QVariantMap SpectrumWidget::automationDssSetScrollback(bool live,
                                                       int offsetRows)
{
    if (!qEnvironmentVariableIsSet("AETHER_AUTOMATION")) {
        return QVariantMap{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("AETHER_AUTOMATION is not enabled")},
        };
    }

    if (!live && !m_wfScrollback.enabled) {
        return QVariantMap{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("waterfall scrollback is off")},
        };
    }

    if (live) {
        setWaterfallLive(true);
    } else {
        stopWaterfallScrollAnimation();
        m_wfLive = false;
        m_wfHistoryOffsetRows =
            std::clamp(offsetRows, 0, maxWaterfallHistoryOffsetRows());
        rebuildWaterfallViewport();
        markStaticOverlayDirty("dssScrollback");
    }

    QVariantMap snap = automationDssSnapshot();
    snap[QStringLiteral("scrollbackSet")] = true;
    return snap;
}

QVariantMap SpectrumWidget::automationDisplaySettingsSnapshot() const
{
    // Grouped in the same order as the Display panel's headers so a failing
    // field points straight at the control that owns it. Colours are hex
    // strings (`#rrggbb`) — the same spelling AppSettings persists, so a
    // bridge assertion and a settings dump compare byte-for-byte.
    QVariantMap snap;
    snap[QStringLiteral("panIndex")] = m_panIndex;
    snap[QStringLiteral("objectName")] = objectName();

    // PANADAPTER
    snap[QStringLiteral("fftAverage")] = m_fftAverage;
    snap[QStringLiteral("fftFps")] = m_fftFps;
    snap[QStringLiteral("fftWeightedAvg")] = m_fftWeightedAvg;
    snap[QStringLiteral("fftHeatMap")] = m_fftHeatMap;
    snap[QStringLiteral("showGrid")] = m_showGrid;
    snap[QStringLiteral("fftLineWidth")] = m_fftLineWidth;
    snap[QStringLiteral("fftSmoothing")] = m_fftSmoothing;
    snap[QStringLiteral("fftDecombHz")] = m_fftDecombHz;
    snap[QStringLiteral("fftLineColor")] = m_fftLineColor.name();
    snap[QStringLiteral("fftFillAlpha")] = m_fftFillAlpha;
    snap[QStringLiteral("fftFillColor")] = m_fftFillColor.name();
    snap[QStringLiteral("noiseFloorEnable")] = m_noiseFloorEnable;
    snap[QStringLiteral("noiseFloorPosition")] = m_noiseFloorPosition;
    snap[QStringLiteral("viewLocked")] = m_viewLocked;

    // WATERFALL
    snap[QStringLiteral("wfBlankerEnabled")] = m_wfBlankerEnabled;
    snap[QStringLiteral("wfBlankerThreshold")] = m_wfBlankerThreshold;
    snap[QStringLiteral("wfBlankerMode")] = m_wfBlankerMode;
    snap[QStringLiteral("wfScrollbackEnabled")] = m_wfScrollback.enabled;
    snap[QStringLiteral("wfScrollbackMinutes")] = m_wfScrollback.minutes;
    snap[QStringLiteral("wfBlackLevel")] = m_wfBlackLevel;
    snap[QStringLiteral("wfAutoBlack")] = m_wfAutoBlack;
    snap[QStringLiteral("wfAutoBlackOffset")] = m_wfAutoBlackOffset;
    // Intent and effect are separate on purpose (#4606): a clone must copy the
    // intent, while what renders is the intent masked by this radio.
    snap[QStringLiteral("wfAutoBlackRadioSide")] = m_wfAutoBlackRadioSide;
    snap[QStringLiteral("effectiveWfAutoBlackRadioSide")] =
        effectiveWfAutoBlackRadioSide();
    snap[QStringLiteral("wfColorGain")] = m_wfColorGain;
    snap[QStringLiteral("wfLineDuration")] = m_wfLineDuration;

    // BACKGROUND
    snap[QStringLiteral("backgroundImage")] = m_bgImagePath;
    snap[QStringLiteral("backgroundOpacity")] = m_bgOpacity;
    snap[QStringLiteral("backgroundFillColor")] = m_bgFillColor.name();

    // APPEARANCE
    snap[QStringLiteral("freqGridSpacing")] = m_freqGridSpacingKhz;
    snap[QStringLiteral("freqScaleFontPt")] = m_freqScaleFontPt;
    snap[QStringLiteral("wfColorScheme")] = static_cast<int>(m_wfColorScheme);

    // 3D VIEW
    snap[QStringLiteral("spectrumRenderMode")] =
        static_cast<int>(m_spectrumRenderMode);
    snap[QStringLiteral("dssFloorDepth")] = dssFloorDepth();
    snap[QStringLiteral("dssGain")] = m_dssGain;
    snap[QStringLiteral("dssRowSpan")] = m_dssRowSpanPct;
    snap[QStringLiteral("dssTilt")] = m_dssTiltPct;
    snap[QStringLiteral("dssHistory")] = m_dssHistoryPct;

    // Which display source the per-source values above resolved from, so a
    // Flex-vs-Kiwi mismatch reads as a labelled difference rather than a
    // mysterious floor-depth failure.
    snap[QStringLiteral("kiwiWaterfallActive")] = m_kiwiSdrWaterfallActive;
    return snap;
}

void SpectrumWidget::noteTraceGeometryRequest(double centerMhz, double bandwidthMhz)
{
    if (panGeometryConfirmationRequired()) {
        m_traceCapture.noteRequestSent(centerMhz, bandwidthMhz);
    } else {
        noteTraceGeometryChange();
    }
}

bool SpectrumWidget::traceGeometryInFlight() const
{
    return m_draggingPan || m_draggingBandwidth || m_panDragPendingCenterValid
        || m_frequencyRangeSettlePending || m_frequencyRangeCommandThrottle.hasPending();
}

QVariantMap SpectrumWidget::traceBinsSnapshot() const
{
    // The last decoded radio frame as received (never smoothed, reprojected or
    // cropped) with the geometry shown when it arrived, or a refusal while
    // that geometry cannot be trusted. It stays the radio's frame while a
    // Kiwi source is displayed.
    const bool panAnimationRunning =
        m_panCenterAnim && m_panCenterAnim->state() != QAbstractAnimation::Stopped;
    const QString refusal = m_traceCapture.refusal(m_centerMhz, m_bandwidthMhz,
                                                   panAnimationRunning,
                                                   traceGeometryInFlight());
    QVariantMap m;
    if (refusal.isEmpty()) {
        m = m_traceCapture.snapshot();
    } else {
        m[QStringLiteral("refusal")] = refusal;
    }
    m[QStringLiteral("panIndex")] = m_panIndex;
    m[QStringLiteral("name")] = objectName();
    m[QStringLiteral("kiwiWaterfallActive")] = m_kiwiSdrWaterfallActive;
    return m;
}

QVariantMap SpectrumWidget::traceDebugSnapshot()
{
    const auto vectorStats = [this](const QVector<float>& bins) {
        QVariantMap stats;
        stats[QStringLiteral("count")] = bins.size();
        if (bins.isEmpty()) {
            stats[QStringLiteral("finiteCount")] = 0;
            stats[QStringLiteral("minDbm")] = -1000.0;
            stats[QStringLiteral("maxDbm")] = -1000.0;
            stats[QStringLiteral("noiseFloorDbm")] = -1000.0;
            return stats;
        }

        float minDbm = std::numeric_limits<float>::infinity();
        float maxDbm = -std::numeric_limits<float>::infinity();
        int finiteCount = 0;
        for (float v : bins) {
            if (!std::isfinite(v)) {
                continue;
            }
            minDbm = std::min(minDbm, v);
            maxDbm = std::max(maxDbm, v);
            ++finiteCount;
        }
        stats[QStringLiteral("finiteCount")] = finiteCount;
        stats[QStringLiteral("minDbm")] = finiteCount > 0 ? minDbm : -1000.0f;
        stats[QStringLiteral("maxDbm")] = finiteCount > 0 ? maxDbm : -1000.0f;
        stats[QStringLiteral("noiseFloorDbm")] =
            finiteCount > 0 ? estimateNoiseFloorDbm(bins) : -1000.0f;
        return stats;
    };

    const QVector<float>& flexTrace =
        !m_smoothed.isEmpty() ? m_smoothed : m_bins;

    QVariantMap m;
    m[QStringLiteral("panIndex")] = m_panIndex;
    m[QStringLiteral("name")] = objectName();
    m[QStringLiteral("visible")] = isVisible();
    m[QStringLiteral("widthPx")] = width();
    m[QStringLiteral("heightPx")] = height();
    m[QStringLiteral("renderMode")] =
        m_spectrumRenderMode == SpectrumRenderMode::Mode3D
            ? QStringLiteral("3D") : QStringLiteral("2D");
    m[QStringLiteral("kiwiWaterfallAvailable")] = m_kiwiSdrWaterfallAvailable;
    m[QStringLiteral("kiwiWaterfallActive")] = m_kiwiSdrWaterfallActive;
    m[QStringLiteral("centerMhz")] = m_centerMhz;
    m[QStringLiteral("bandwidthMhz")] = m_bandwidthMhz;
    m[QStringLiteral("refLevelDbm")] = m_refLevel;
    m[QStringLiteral("dynamicRangeDb")] = m_dynamicRange;
    m[QStringLiteral("encoderRangeValid")] = m_encoderRangeValid;
    m[QStringLiteral("encoderMinDbm")] = m_encoderMinDbm;
    m[QStringLiteral("encoderMaxDbm")] = m_encoderMaxDbm;
    m[QStringLiteral("encoderYPixels")] = m_encoderYPixels;
    m[QStringLiteral("encoderRangeGeneration")] = QVariant::fromValue(m_encoderRangeGeneration);
    m[QStringLiteral("fftFrameSequence")] = QVariant::fromValue(m_fftFrameSequence);
    m[QStringLiteral("noiseFloorReacquiring")] = m_noiseFloorReacquisition.active();
    QVariantMap rendered;
    rendered[QStringLiteral("valid")] = m_renderedTraceMs > 0
        && !m_kiwiSdrWaterfallActive && m_spectrumRenderMode == SpectrumRenderMode::Mode2D;
    rendered[QStringLiteral("timestampMs")] = m_renderedTraceMs;
    rendered[QStringLiteral("fftFrameSequence")] = QVariant::fromValue(m_renderedFftFrameSequence);
    rendered[QStringLiteral("encoderRangeGeneration")] = QVariant::fromValue(m_renderedEncoderRangeGeneration);
    rendered[QStringLiteral("refLevelDbm")] = m_renderedRefLevelDbm;
    rendered[QStringLiteral("dynamicRangeDb")] = m_renderedDynamicRangeDb;
    rendered[QStringLiteral("floorDbm")] = m_renderedFloorDbm;
    m[QStringLiteral("renderedTrace")] = rendered;

    m[QStringLiteral("noiseFloorPosition")] = m_noiseFloorPosition;
    m[QStringLiteral("flexNoiseFloorPosition")] = m_flexNoiseFloorPosition;
    m[QStringLiteral("kiwiNoiseFloorPosition")] = m_kiwiNoiseFloorPosition;
    m[QStringLiteral("noiseFloorEnabled")] = m_noiseFloorEnable;
    m[QStringLiteral("measuredNoiseFloorDbm")] = m_measuredNoiseFloorDbm;
    m[QStringLiteral("displayFloorDbm")] = displayFloorDbm();

    m[QStringLiteral("dssFloorDepth")] = dssFloorDepth();
    m[QStringLiteral("flexDssFloorDepth")] = m_flexDssFloorDepth;
    m[QStringLiteral("kiwiDssFloorDepth")] = m_kiwiDssFloorDepth;
    m[QStringLiteral("dssFloorOffsetDb")] = m_dssFloorOffsetDb;
    m[QStringLiteral("dssFloorDbm")] = peekDssFloorDbm();
    m[QStringLiteral("dssSpanDb")] = dssSpanDb();
    m[QStringLiteral("dssFloorAnchorDbm")] = m_dssFloorAnchorDbm;
    m[QStringLiteral("dssFloorAnchorValid")] = m_dssFloorAnchorValid;
    m[QStringLiteral("dssRows")] = m_dss.visibleRowCount();
    m[QStringLiteral("dssCapacityRows")] = m_dss.rows();
    const int flexDssRows = m_kiwiSdrWaterfallActive
        ? (!m_nativeWaterfallState.dss.isNull()
            ? m_nativeWaterfallState.dss->visibleRowCount() : 0)
        : m_dss.visibleRowCount();
    m[QStringLiteral("flexDssRows")] = flexDssRows;
    const WaterfallStreamState* kiwiState = activeKiwiWaterfallStateConst();
    m[QStringLiteral("kiwiDssRows")] = m_kiwiSdrWaterfallActive
        ? m_dss.visibleRowCount()
        : (kiwiState && !kiwiState->dss.isNull()
            ? kiwiState->dss->visibleRowCount() : 0);

    m[QStringLiteral("kiwiDisplayRangeValid")] = m_kiwiSdrDisplayRangeValid;
    m[QStringLiteral("kiwiDisplayRangeAutoRange")] =
        m_kiwiSdrDisplayRangeAutoRange;
    m[QStringLiteral("kiwiDisplayFloorDbm")] = m_kiwiSdrDisplayFloorDbm;
    m[QStringLiteral("kiwiDisplayCeilDbm")] = m_kiwiSdrDisplayCeilDbm;
    m[QStringLiteral("kiwiFftTraceFloorDbm")] = m_kiwiSdrFftTraceFloorDbm;
    m[QStringLiteral("kiwiFftTraceFloorValid")] =
        m_kiwiSdrFftTraceFloorValid;
    const auto kiwiDssFloorAnchor =
        m_kiwiDssFloorAnchorsByProfile.constFind(m_kiwiSdrWaterfallProfileId);
    m[QStringLiteral("kiwiDssFloorAnchorDbm")] =
        kiwiDssFloorAnchor != m_kiwiDssFloorAnchorsByProfile.constEnd()
        && kiwiDssFloorAnchor.value().hasValue
        ? kiwiDssFloorAnchor.value().value : -1000.0f;
    m[QStringLiteral("kiwiDssFloorAnchorLocked")] =
        kiwiDssFloorAnchor != m_kiwiDssFloorAnchorsByProfile.constEnd()
        && kiwiDssFloorAnchor.value().locked;
    m[QStringLiteral("kiwiDssFloorAnchorSamples")] =
        kiwiDssFloorAnchor != m_kiwiDssFloorAnchorsByProfile.constEnd()
        ? kiwiDssFloorAnchor.value().sampleCount : 0;
    m[QStringLiteral("kiwiFftTraceEstimatedFloorDbm")] =
        m_kiwiSdrFftTrace.isEmpty()
            ? -1000.0f
            : estimateKiwiSdrTraceFloorDbm(m_kiwiSdrFftTrace);

    m[QStringLiteral("activeBins")] = vectorStats(noiseFloorAutoLevelBins());
    m[QStringLiteral("flexBins")] = vectorStats(flexTrace);
    m[QStringLiteral("nativeInputBins")] = vectorStats(m_bins);
    m[QStringLiteral("kiwiBins")] = vectorStats(m_kiwiSdrFftTrace);
    return m;
}

void SpectrumWidget::applyNativeWindowIsolationPolicy()
{
#if defined(AETHER_GPU_SPECTRUM) && defined(Q_OS_MACOS)
    if (nativeWindowPreferred()) {
        // Order matters: block ancestor promotion *before* requesting the native
        // window, so realizing the leaf's NSView can't drag its QWidget tree
        // native (redundant window-sized Core Animation backing stores, #4339).
        // Both attributes are set here, as one unit, so a reparent that
        // re-realizes the native window can never reassert WA_NativeWindow
        // without the paired ancestor isolation.
        setAttribute(Qt::WA_DontCreateNativeAncestors);
        setAttribute(Qt::WA_NativeWindow);
    }
#endif
}

namespace {

bool hasAdaptiveFilterMarkers(const SpectrumWidget::SliceOverlay& overlay)
{
    return overlay.adaptiveEnabled && (overlay.mode == QLatin1String("USB")
                                    || overlay.mode == QLatin1String("LSB"));
}

class SpectrumWidgetAccessible final : public QAccessibleWidget {
public:
    explicit SpectrumWidgetAccessible(SpectrumWidget* spectrum)
        : QAccessibleWidget(spectrum, QAccessible::Graphic) {}

    QString text(QAccessible::Text kind) const override
    {
        const auto* spectrum = static_cast<const SpectrumWidget*>(widget());
        if (kind == QAccessible::Value && spectrum) {
            return spectrum->accessibleAdaptiveFilterSummary();
        }
#ifdef Q_OS_LINUX
        // AT-SPI carries the text readout through Description, since Value is numeric.
        if (kind == QAccessible::Description && spectrum) {
            const QString description = QAccessibleWidget::text(kind);
            const QString readout = spectrum->accessibleAdaptiveFilterSummary();
            return description.isEmpty() ? readout : readout + QLatin1Char(' ') + description;
        }
#endif
        return QAccessibleWidget::text(kind);
    }
};

QAccessibleInterface* spectrumAccessibleFactory(const QString& key, QObject* object)
{
    if (key == QLatin1String("AetherSDR::SpectrumWidget")) {
        if (auto* spectrum = qobject_cast<SpectrumWidget*>(object)) {
            return new SpectrumWidgetAccessible(spectrum);
        }
    }
    return nullptr;
}

} // namespace

SpectrumWidget::SpectrumWidget(QWidget* parent)
    : SPECTRUM_BASE_CLASS(parent)
{
    static const bool accessibleFactoryInstalled = [] {
        QAccessible::installFactory(spectrumAccessibleFactory);
        return true;
    }();
    Q_UNUSED(accessibleFactoryInstalled);
    m_spotFilterRefresh.setSingleShot(true);
    m_spotFilterRefresh.setTimerType(Qt::PreciseTimer);
    connect(&m_spotFilterRefresh, &QTimer::timeout, this, [this]() {
        if (m_spotMarkersOnPan && m_showSpots && m_smartSpotFilter) {
            markFrequencyOverlayDirty("spots");
        }
    });
    m_adaptiveAccessibilityTimer.setSingleShot(true);
    m_adaptiveAccessibilityTimer.setInterval(250);
    connect(&m_adaptiveAccessibilityTimer, &QTimer::timeout, this, [this]() {
        if (!isVisible() || !QAccessible::isActive()) {
            return;
        }
        const QString value = accessibleAdaptiveFilterSummary();
        if (value == m_lastAdaptiveAccessibilityValue) {
            return;
        }
        m_lastAdaptiveAccessibilityValue = value;
#ifdef Q_OS_LINUX
        QAccessibleEvent event(this, QAccessible::DescriptionChanged);
#else
        QAccessibleValueChangeEvent event(this, value);
#endif
        QAccessible::updateAccessibility(&event);
    });

    // Container declaration — every token lookup made by this widget or
    // any of its children (without their own declaration) resolves
    // through the "spectrum" scope chain.  Token migration into this
    // scope happens in step 4 of the refactor.
    theme::setContainer(this, QStringLiteral("spectrum"));

    m_panStats.clock.start();  // panstats rates are meaningless without an epoch

    // A requested range can reach the radio before the widget shows it.
    connect(this, &SpectrumWidget::frequencyRangeChangeRequested, this,
            [this](double centerMhz, double bandwidthMhz) {
                noteTraceGeometryRequest(centerMhz, bandwidthMhz);
            });
    connect(this, &SpectrumWidget::centerChangeRequested, this,
            [this](double centerMhz) { noteTraceGeometryRequest(centerMhz, m_bandwidthMhz); });
    // An unchanged centre is a slice tune only (driveVfoDragTune); MainWindow
    // sends no pan command for it, so it is no geometry request.
    connect(this, &SpectrumWidget::edgePanTuneRequested, this,
            [this](double centerMhz, double) {
                if (!qFuzzyCompare(centerMhz, m_centerMhz)) {
                    noteTraceGeometryRequest(centerMhz, m_bandwidthMhz);
                }
            });

#ifdef AETHER_GPU_SPECTRUM
    connect(this, &QRhiWidget::frameSubmitted, this, [this] {
        if (m_submissionClock.isValid() && m_submissionIntervalsNs.size() < kMaxSubmissionIntervals) {
            m_submissionIntervalsNs.append(m_submissionClock.nsecsElapsed());
        }
        m_submissionClock.restart();
    });
#endif
    setMinimumHeight(100);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setAutoFillBackground(false);
    // SpectrumWidget paints every output pixel, including the background under
    // its internally-composited transparent overlay textures.  Tell QWidget's
    // repaint manager it does not need to paint ancestors or siblings behind
    // this QRhiWidget whenever a 60 Hz data/preview frame is presented.
    setAttribute(Qt::WA_OpaquePaintEvent);
    setAccessibleName(tr("Panadapter spectrum display"));
    // Touch pinch-to-zoom on the pan, delivered as QEvent::Gesture and handled
    // in event() alongside the macOS trackpad ZoomNativeGesture. Both funnel
    // through applyAnchoredZoom() so a two-finger pinch on the Maestro panel
    // zooms the spectrum exactly as a trackpad pinch does on a laptop.
    grabGesture(Qt::PinchGesture);
#ifdef AETHER_GPU_SPECTRUM
    // SpectrumWidget uses no depth/stencil testing anywhere; disable the
    // automatic DepthStencil renderbuffer and manage a color-only render target.
    setAutoRenderTarget(false);
    m_rhiFailureForcedForAutomation = rhiFailureForcedForAutomation();
    connect(this, &QRhiWidget::renderFailed, this, [this]() {
        reportRhiFailure(tr("Qt could not create or present the spectrum renderer."));
    });

    // Explicitly request Metal on macOS.
#  ifdef Q_OS_MACOS
    setApi(QRhiWidget::Api::Metal);
    // Share top-level Metal composition on the required Qt 6.12 stack.
    // The native diagnostic override stays paired with ancestor isolation (#4339).
    applyNativeWindowIsolationPolicy();
#  else
    // AETHER_NO_GPU / QT_OPENGL=software: force the OpenGL QRhi backend so the
    // software OpenGL rasterizer requested in main.cpp actually takes effect.
    // Without this, QRhiWidget defaults to D3D11 on Windows and ignores
    // QT_OPENGL entirely, making the flag a silent no-op there (#3597). On Linux
    // the default backend is already OpenGL, so this is a harmless explicit
    // restatement that keeps the two platforms on the same code path.
    if (softwareOpenGlRequested()) {
        setApi(QRhiWidget::Api::OpenGL);
        qInfo() << "SpectrumWidget: AETHER_NO_GPU/QT_OPENGL=software — forcing "
                   "OpenGL QRhi backend (software rasterizer) instead of D3D11";
    }
    // Warn if running under XWayland — GLX context switching between the main
    // window and child dialogs (e.g. Radio Setup) can trigger BadAccess (#1233).
    // main.cpp normally forces native Wayland, but log it if we ended up here.
    if (QGuiApplication::platformName() == QLatin1String("xcb")
        && qEnvironmentVariable("XDG_SESSION_TYPE") == QLatin1String("wayland")) {
        if (AetherSDR::detectedDisplayPresence()
            == AetherSDR::DisplayPresence::Headless) {
            // main.cpp deliberately prefers xcb on a headless Wayland session
            // (#4747) — with no DRM scanout, native-Wayland GL cannot allocate a
            // window surface (the panadapter renders black under an
            // EGL_BAD_MATCH storm). This is the intended, working path, NOT a
            // plugin failure — so don't tell this user their Wayland plugin is
            // missing, and above all don't send them to "wayland;xcb", which is
            // the #4747 bug. #1233 (GLX child-dialog BadAccess) can still bite
            // under XWayland but was verified clean on labwc.
            qInfo() << "SpectrumWidget: headless Wayland session — using XWayland "
                       "by design (#4747; no DRM scanout for a native-Wayland GL "
                       "surface). If a real display is attached and you want "
                       "native Wayland, set QT_QPA_PLATFORM='wayland;xcb' (#1233).";
        } else {
            // Display present (or user-forced xcb). Don't advise "set
            // QT_QPA_PLATFORM=wayland" here: reaching this line means either
            // main.cpp asked for "wayland;xcb" and the Wayland plugin would not
            // load, or the user forced xcb — so the old advice was a no-op in the
            // first case and a startup abort in the second, which is how #1389
            // happened. Name the workaround that always applies, and the override
            // only where it helps.
            qWarning() << "SpectrumWidget: running under XWayland with OpenGL — "
                          "GLX context issues may occur. The Wayland platform "
                          "plugin is unavailable or overridden; set "
                          "AETHER_NO_GPU=1 to work around, or "
                          "QT_QPA_PLATFORM='wayland;xcb' if you forced xcb "
                          "yourself (#1233)";
        }
    }
#  endif
#endif
    setSpectrumCursor(Qt::CrossCursor);
    setMouseTracking(true);

    // Floating overlay menu (child widget, stays on top)
    m_overlayMenu = new SpectrumOverlayMenu(this);
    // Start the 3D Span row disabled and let the GPU path prove itself below.
    // A build without AETHER_GPU_SPECTRUM never reaches that code at all, so
    // defaulting to enabled would leave the control permanently inert there.
    m_overlayMenu->setDssRowSpanSupported(
        AetherSDR::dssRowSpanSupported(kGpuSpectrumBuild, false));
    m_overlayMenu->raise();

    m_tnfHoverPopup = new QLabel(this);
    theme::setContainer(m_tnfHoverPopup, QStringLiteral("spectrum/tnfPopup"));
    m_tnfHoverPopup->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_tnfHoverPopup->setMargin(6);
    m_tnfHoverPopup->hide();
    m_tnfHoverPopup->raise();

    m_panadapterMessageOverlay = new PanadapterMessageOverlay(this);
    m_panadapterMessageOverlay->hide();

    // Tune guide auto-hide timer (2-second inactivity timeout)
    m_tuneGuideTimer = new QTimer(this);
    m_tuneGuideTimer->setSingleShot(true);
    m_tuneGuideTimer->setInterval(4000);
    connect(m_tuneGuideTimer, &QTimer::timeout, this, [this]() {
        if (!m_tuneGuideVisible) {
            return;
        }
        m_tuneGuideVisible = false;
        markStaticOverlayDirty("tuneGuide");
    });

    // SQL threshold line auto-hide (manual SQL only — see setSquelchLine).
    // Shows for 3 s on enable or slider movement; slider re-adjust resets it.
    // Auto SQL pins the line at the tracked level so the timer is skipped.
    m_squelchLineHideTimer = new QTimer(this);
    m_squelchLineHideTimer->setSingleShot(true);
    m_squelchLineHideTimer->setInterval(3000);
    connect(m_squelchLineHideTimer, &QTimer::timeout, this, [this]() {
        bool changed = false;
        if (m_kiwiSdrWaterfallActive && m_kiwiSdrSquelchLineVisible) {
            m_kiwiSdrSquelchLineVisible = false;
            changed = true;
        } else if (m_flexSquelchLineVisible) {
            m_flexSquelchLineVisible = false;
            changed = true;
        }
        if (changed) {
            markStaticOverlayDirty("squelchHide");
        }
    });

    m_connectionAnimationTimer = new QTimer(this);
    m_connectionAnimationTimer->setInterval(40);
    connect(m_connectionAnimationTimer, &QTimer::timeout, this, [this]() {
        if (m_connectionAnimationVisible) {
            markStaticOverlayDirty("connectionAnim");
        }
    });

    m_waterfallScrollTimer = new QTimer(this);
    m_waterfallScrollTimer->setTimerType(Qt::PreciseTimer);
    m_waterfallScrollTimer->setInterval(kPresentCoalesceMs);
    connect(m_waterfallScrollTimer, &QTimer::timeout, this, [this]() {
        if (!m_wfLive || !m_waterfallWriteVisible || !isVisible()
            || !m_waterfallScrollClock.isValid()) {
            stopWaterfallScrollAnimation();
            return;
        }

        if (!deferPresentToFft()) {
            coalescedUpdate();
        }
        if (waterfallScrollProgressRows() >= m_waterfallScrollDistanceRows) {
            // Keep the completed phase so the viewport remains one full row
            // advanced until the next radio row resets the clock.
            m_waterfallScrollTimer->stop();
        }
    });

    m_fftPresentWake = new QTimer(this);
    m_fftPresentWake->setSingleShot(true);
    m_fftPresentWake->setTimerType(Qt::PreciseTimer);
    connect(m_fftPresentWake, &QTimer::timeout, this, [this]() {
        // An FFT frame since the deferral already presented the state.
        if (presentNeededBesideFft()) {
            coalescedUpdate();
        }
    });

    m_fpsMeterTimer = new QTimer(this);
    m_fpsMeterTimer->setInterval(1000);
    connect(m_fpsMeterTimer, &QTimer::timeout, this, [this]() {
        updateFpsMeterValues();
    });
    createFpsMeterLabels();

    // Continuous edge auto-pan while dragging a slice (user-reported).  While the
    // cursor sits in the edge zone this timer drives a real pan velocity (see
    // edgePanVelocityStep) so the band keeps scrolling without further
    // mouse-move events.  Velocity knobs are env-tunable so the feel can be
    // swept without rebuilding; AETHER_NO_DRAG_EDGEPAN=1 disables the whole
    // thing (restores the legacy reveal-only behaviour for A/B testing).
    m_vfoDragEdgePanDisabled = qEnvironmentVariableIntValue("AETHER_NO_DRAG_EDGEPAN") != 0;
    if (int v = qEnvironmentVariableIntValue("AETHER_DRAG_EDGEPAN_VMAX"); v > 0) {
        m_edgePanVmaxPctBw = v;
    }
    if (int v = qEnvironmentVariableIntValue("AETHER_DRAG_EDGEPAN_RAMP"); v > 0) {
        m_edgePanRampMs = v;
    }
    if (int v = qEnvironmentVariableIntValue("AETHER_DRAG_EDGEPAN_INTERVAL"); v > 0) {
        m_edgePanIntervalMs = v;
    }
    m_vfoDragEdgePanTimer = new QTimer(this);
    m_vfoDragEdgePanTimer->setInterval(m_edgePanIntervalMs);
    connect(m_vfoDragEdgePanTimer, &QTimer::timeout, this, [this]() {
        if (m_draggingVfo) {
            edgePanVelocityStep();
        } else {
            m_vfoDragEdgePanTimer->stop();
        }
    });
    m_panDragSettleTimer = new QTimer(this);
    m_panDragSettleTimer->setSingleShot(true);
    m_panDragSettleTimer->setInterval(kPanDragSettleMs);
    connect(m_panDragSettleTimer, &QTimer::timeout, this, [this]() {
        if (m_draggingPan) {
            // A pause with the mouse button still down is a radio-command
            // settle point, not the end of the visual gesture. Keep the GPU
            // preview alive; committing here used to rebuild the full visible
            // waterfall synchronously and caused a hitch before dragging
            // resumed.
            emit panDragSettled(m_centerMhz, m_bandwidthMhz);
        }
    });
    m_frequencyRangeSettleTimer = new QTimer(this);
    m_frequencyRangeSettleTimer->setSingleShot(true);
    m_frequencyRangeSettleTimer->setInterval(kFrequencyRangeSettleMs);
    connect(m_frequencyRangeSettleTimer, &QTimer::timeout,
            this, &SpectrumWidget::finishFrequencyRangeSettleUpdate);
    m_frequencyRangeCommandTimer = new QTimer(this);
    m_frequencyRangeCommandTimer->setSingleShot(true);
    connect(m_frequencyRangeCommandTimer, &QTimer::timeout, this, [this]() {
        const std::optional<FrequencyRangeCommand> command =
            m_frequencyRangeCommandThrottle.takePending();
        if (!command.has_value()) {
            return;
        }
        m_frequencyRangeCommandClock.restart();
        ++m_frequencyRangeCommandCount;
        emit frequencyRangeChangeRequested(command->centerMhz,
                                           command->bandwidthMhz);
    });
    m_dssZoomFloorSyncTimer = new QTimer(this);
    m_dssZoomFloorSyncTimer->setSingleShot(true);
    m_dssZoomFloorSyncTimer->setInterval(kFrequencyRangeSettleMs);
    connect(m_dssZoomFloorSyncTimer, &QTimer::timeout,
            this, &SpectrumWidget::armDssZoomFloorSyncAfterSettle);
    m_resizeBufferSettleTimer = new QTimer(this);
    m_resizeBufferSettleTimer->setSingleShot(true);
    m_resizeBufferSettleTimer->setInterval(kResizeBufferSettleMs);
    connect(m_resizeBufferSettleTimer, &QTimer::timeout,
            this, &SpectrumWidget::applySettledResizeBuffers);

    // Load display settings (panIndex 0 by default — loadSettings() can be
    // called again after setPanIndex() for multi-pan)
    loadSettings();

    // VFO widgets are created per-slice via addVfoWidget().
    // m_vfoWidget is set by setActiveVfoWidget() as an alias to the active one.

    // Bottom-left waterfall zoom buttons
    // An explicit :disabled rule is required here, not optional -- a custom
    // QPushButton { ... } base rule takes over the cascade for every state,
    // including disabled, so without one setEnabled(false) alone leaves a
    // disabled button visually identical to an enabled one (Qt's own default
    // grayed-out rendering never gets a chance to apply). Dimmer text and a
    // more transparent background than the base rule, matching the same
    // "communicate inactive without hiding the control" intent as
    // setBandSegmentZoomAvailable()'s explanatory tooltip.
    static const QString kZoomBtnStyle =
        "QPushButton { background: rgba(15,15,26,180); border: 1px solid #304050;"
        " border-radius: 2px; color: #90a0b0; font-size: 11px; font-weight: bold;"
        " padding: 0; margin: 0; min-width: 0; }"
        "QPushButton:hover { background: rgba(30,50,70,200); color: #c8d8e8; }"
        "QPushButton:checked { background: rgba(0,180,216,210); color: #000; }"
        "QPushButton:pressed { background: #00b4d8; color: #000; }"
        // Own token role, not {{color.text.disabled}}: this button always paints its
        // own dark backdrop regardless of theme, so disabled colours are the enabled
        // RGB at reduced alpha (the alpha is the dimming; identical in both themes).
        // ThemeManager converts translucent ARGB token values to rgba() here.
        "QPushButton:disabled { background: {{color.spectrum.zoomButton.disabled.background}};"
        " border-color: {{color.spectrum.zoomButton.disabled.border}};"
        " color: {{color.spectrum.zoomButton.disabled.text}}; }";
    // On glass themes, the keys of the button strip beside them (PanMenuGlass.h).
    const auto zoomStyle = [this] {
        return glassMenus() ? panmenu::floatingKeySheet(this, 11) + QStringLiteral(
                                  "QPushButton { margin: 0; min-width: 0; }")
                            : kZoomBtnStyle;
    };

    // objectName + accessibleName let the automation bridge target these by a
    // stable handle instead of the visible label \u2014 notably zoom-out, whose glyph
    // is a U+2212 minus sign that is awkward to send as button text. (#3646)
    auto makeBtn = [&](const QString& text, const QString& objName, const QString& a11y) {
        auto* btn = new QPushButton(text, this);
        btn->setObjectName(objName);
        btn->setAccessibleName(a11y);
        btn->setFixedSize(22, 22);
        applyCanonSheet(btn, zoomStyle);
        btn->setCursor(Qt::PointingHandCursor);
        return btn;
    };
    m_kiwiSdrDisplaySourceBtn = new QPushButton(QStringLiteral("Flex"), this);
    m_kiwiSdrDisplaySourceBtn->setObjectName(QStringLiteral("panDisplaySourceBtn"));
    m_kiwiSdrDisplaySourceBtn->setAccessibleName(tr("Panadapter spectrum and waterfall source"));
    m_kiwiSdrDisplaySourceBtn->setAccessibleDescription(
        tr("Switches the displayed spectrum and waterfall between Flex and KiwiSDR. Audio and meters are unchanged."));
    m_kiwiSdrDisplaySourceBtn->setCheckable(true);
    m_kiwiSdrDisplaySourceBtn->setFixedSize(46, 22);
    applyCanonSheet(m_kiwiSdrDisplaySourceBtn, zoomStyle);
    m_kiwiSdrDisplaySourceBtn->setCursor(Qt::PointingHandCursor);
    m_kiwiSdrDisplaySourceBtn->setToolTip(
        tr("Show Flex or KiwiSDR spectrum/waterfall. Audio and meters are unchanged."));
    m_kiwiSdrDisplaySourceBtn->hide();
    connect(m_kiwiSdrDisplaySourceBtn, &QPushButton::clicked,
            this, [this](bool checked) {
        emit kiwiSdrDisplaySourceRequested(checked);
    });

    m_zoomSegBtn  = makeBtn("S", QStringLiteral("panZoomSegBtn"),  QStringLiteral("Zoom to segment"));
    m_zoomBandBtn = makeBtn("B", QStringLiteral("panZoomBandBtn"), QStringLiteral("Zoom to band"));
    m_zoomOutBtn  = makeBtn("\u2212", QStringLiteral("panZoomOutBtn"), QStringLiteral("Zoom out"));  // minus sign U+2212
    m_zoomInBtn   = makeBtn("+", QStringLiteral("panZoomInBtn"),   QStringLiteral("Zoom in"));

    // setBandSegmentZoomAvailable() disables these two on non-Flex radios so
    // the click is a real no-op instead of a silent one -- but Qt's default
    // QWidget::event() skips QEvent::ToolTip on a disabled widget by design
    // (confirmed: Qt does not auto-show tooltips for disabled widgets), which
    // would silently defeat the very tooltip explaining WHY they're grayed
    // out. eventFilter() answers QEvent::ToolTip for these two directly,
    // bypassing that skip -- the QHelpEvent itself still arrives at a
    // disabled widget, only the base class's auto-display is what's skipped.
    m_zoomSegBtn->installEventFilter(this);
    m_zoomBandBtn->installEventFilter(this);
    // Same workaround for the -/+ span pair: setSpanControlPlacement() dims it
    // on every pane but one when the span is radio-wide, and the tooltip
    // saying why must still show on the dimmed buttons. (#5750)
    m_zoomOutBtn->installEventFilter(this);
    m_zoomInBtn->installEventFilter(this);

    // Lock view: hold this pan's visible range while tuning (PanViewLockPolicy.h).
    // Checkable so its state is always on screen; the glyph mirrors the VFO
    // lock button's open/closed padlock.
    m_viewLockBtn = makeBtn(QString::fromUtf8("\xF0\x9F\x94\x93"),  // 🔓
                            QStringLiteral("panViewLockBtn"), tr("Lock view"));
    m_viewLockBtn->setCheckable(true);
    m_viewLockBtn->installEventFilter(this);
    setViewLockAvailable(true);
    // toggled, not clicked: keyboard, accessibility and the bridge's toggle
    // reach the button through QAbstractButton::toggle(), which never emits
    // clicked. setViewLocked() blocks this signal, so only operator input lands.
    connect(m_viewLockBtn, &QPushButton::toggled, this, [this](bool checked) {
        setViewLocked(checked);
        emit viewLockToggled(checked);
    });

    // SmartSDR pcap: B sends "band_zoom=1", S sends "segment_zoom=1"
    connect(m_zoomBandBtn, &QPushButton::clicked, this, [this]() {
        emit bandZoomRequested();
    });
    connect(m_zoomSegBtn, &QPushButton::clicked, this, [this]() {
        emit segmentZoomRequested();
    });

    // Bandwidth zoom: − zooms out (wider BW), + zooms in (narrower BW)
    // Send both bandwidth AND current center to prevent the radio from
    // auto-centering the panadapter (which causes band jumps).
    auto emitZoom = [this](double factor) {
        if (m_spanControlFixed) {
            return;
        }
        // Clamp to limits so the final click always reaches the exact min/max,
        // matching mouse-drag which uses std::clamp (#1458).
        const double newBw = std::clamp(m_bandwidthMhz * factor, m_minBwMhz, m_maxBwMhz);
        if (newBw == m_bandwidthMhz) return;  // already at the hard limit

        // When zooming in, center on the active VFO so repeated clicks do not
        // push it toward the panadapter edge (#1932).
        double newCenter = m_centerMhz;
        if (factor < 1.0) {  // zooming in
            const auto* ao = activeOverlay();
            if (ao)
                newCenter = ao->freqMhz;
        }
        newCenter = std::max(newCenter, newBw / 2.0);

        if (panGeometryConfirmationRequired()) {
            scheduleFrequencyRangeSettleUpdate(newCenter, newBw);
            requestFrequencyRangeChange(newCenter, newBw);
            return;
        }
        const bool previewed = updateFrequencyPreview(
            m_centerMhz, m_bandwidthMhz, newCenter, newBw);
        if (!previewed) {
            handleWaterfallFrequencyFrameChange(m_centerMhz, m_bandwidthMhz,
                                                newCenter, newBw);
        }
        if (!reprojectSpectrum(m_centerMhz, m_bandwidthMhz, newCenter, newBw)) {
            m_bins.clear();
            m_smoothed.clear();
            m_resetFftSmoothingOnNextFrame = true;
        }
        m_centerMhz = newCenter;
        m_bandwidthMhz = newBw;
        noteTraceGeometryChange();
        resetNoiseFloorBaseline();
        if (previewed) {
            scheduleFrequencyPreviewFrame();
        } else {
            markOverlayDirty("zoomBtn");
        }
        scheduleFrequencyRangeSettleUpdate(newCenter, newBw);
        requestFrequencyRangeChange(newCenter, newBw);
    };
    connect(m_zoomOutBtn, &QPushButton::clicked, this, [emitZoom]() { emitZoom(1.5); });
    connect(m_zoomInBtn,  &QPushButton::clicked, this, [emitZoom]() { emitZoom(1.0 / 1.5); });

    connect(&SliceColorManager::instance(), &SliceColorManager::colorsChanged,
            this, [this]() { markFrequencyOverlayDirty("sliceColors"); });

    // Refresh the waterfall colormap cache when the theme changes, then
    // recolour retained history through the new stops. The theme owns the
    // gradient behind every Scheme preset (#3122), so a theme switch changes
    // exactly the same 256-entry LUT the Scheme: dropdown does — leaving
    // history on the old palette here would band the waterfall at the switch
    // point. The cost is one viewport repaint, the same work a pan already
    // does; the retained scrollback stays palette-independent intensity and
    // recolours as it is scrolled back in.
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
            this, [this]() {
        m_wfTimeMarkerAtlasDirty = true;
        rebuildWfStopsCacheFromTheme();
        refreshDssSurfaceStyle();
        recolorWaterfallViewport();
        markOverlayDirty("theme");
        update();
    });
    refreshDssSurfaceStyle();

    // Phase 5 PR 3 — inspector coverage.  SpectrumWidget paints through
    // raw QPainter calls keyed off ThemeManager::instance().color(),
    // bypassing the applyStyleSheet reverse-map.  Declare the tokens it
    // reads so an Inspect-mode click anywhere on the panadapter or
    // waterfall surfaces a meaningful (if coarse) hit-list.  Sub-region
    // splits (trace vs grid vs waterfall vs slice triangles) come in a
    // follow-up PR via declareWidgetRegions().
    ThemeManager::instance().declareWidgetTokens(this, QStringList{
        "color.background.0",
        "color.background.1",
        "color.background.2",
        "color.background.3",
        "color.background.spectrum",
        "color.waterfall.timeMarker.foreground",
        "color.waterfall.timeMarker.background",
        "color.spectrum.trace",
        "color.spectrum.peakHold",
        "color.spectrum.average",
        "color.spectrum.grid",
        "color.text.primary",
        "color.text.secondary",
        "color.text.label",
        "color.accent",
        "color.accent.bright",
        "color.accent.dim",
        "color.accent.warning",
        "color.accent.success",
        "color.waterfall.colormap",
        "color.slice.a", "color.slice.b", "color.slice.c", "color.slice.d",
        "color.slice.e", "color.slice.f", "color.slice.g", "color.slice.h",
        "color.slice.tx",
    });
}

SpectrumWidget::~SpectrumWidget()
{
    prepareForShutdown();
}

void SpectrumWidget::prepareForTopLevelChange()
{
#ifdef AETHER_GPU_SPECTRUM
    // Deregister QRhiWidget's cleanup callback from the old top-level QRhi before
    // a reparent; a missed notification leaves a stale callback that crashes when
    // that QRhi is torn down (#2495, #3714). Needed on every GPU platform. Sent
    // exactly once, here; refreshAfterReparent must not re-send (PanadapterStack.cpp).
    QEvent event(QEvent::WindowAboutToChangeInternal);
    QCoreApplication::sendEvent(this, &event);
#endif
}

void SpectrumWidget::prepareForShutdown()
{
    if (m_shutdownPrepared) {
        return;
    }
    m_shutdownPrepared = true;

    prepareForTopLevelChange();
    setUpdatesEnabled(false);
    hide();

#ifdef AETHER_GPU_SPECTRUM
    releaseResources();
#ifdef Q_OS_MACOS
    // Drop the native child window while its parent backing store is still
    // alive, so any remaining platform resources are gone before QWidgetWindow
    // destruction runs on app exit.
    destroy(true, true);
#endif
#endif
}

// ── Multi-VfoWidget management ────────────────────────────────────────────────

VfoWidget* SpectrumWidget::vfoWidget(int sliceId) const
{
    return m_vfoWidgets.value(sliceId, nullptr);
}

bool SpectrumWidget::sliceHasSplitPartner(int sliceId) const
{
    for (const auto& so : m_sliceOverlays) {
        if (so.sliceId == sliceId)
            return so.splitPartnerId >= 0;
    }
    return false;
}

bool SpectrumWidget::vfoFlagOnLeftForSlice(
    int sliceId, double freqMhz, int panelWidth, bool previousOnLeft) const
{
    QVector<VfoPos> vfos;
    for (const SliceOverlay& overlay : m_sliceOverlays) {
        if (VfoWidget* widget = m_vfoWidgets.value(overlay.sliceId, nullptr)) {
            const double markerMhz = overlay.sliceId == sliceId ? freqMhz : overlay.freqMhz;
            int x = mhzToX(markerMhz);
            if (drawsRttyToneCues(overlay.mode, overlay.rttyMarkRelative)) {
                const double hiMhz = markerMhz + overlay.filterHighHz / 1.0e6;
                x = mhzToX(hiMhz) + VfoWidget::kRttyFlagEdgeGapPx;
            }
            vfos.append({overlay.sliceId, x, widget, overlay.splitPartnerId, &overlay});
        }
    }
    if (vfos.isEmpty()) {
        return previousOnLeft;
    }
    std::sort(vfos.begin(), vfos.end(), [](const VfoPos& a, const VfoPos& b) {
        return a.x < b.x;
    });

    int targetIndex = -1;
    for (int i = 0; i < vfos.size(); ++i) {
        if (vfos[i].sliceId == sliceId) {
            targetIndex = i;
            break;
        }
    }
    if (targetIndex < 0 || !vfos[targetIndex].overlay) {
        return previousOnLeft;
    }

    QMap<int, VfoWidget::FlagDir> dirMap;
    assignDiversityPairDirections(vfos, dirMap);
    assignSplitPairDirections(vfos, dirMap);
    assignModeForcedDirections(m_sliceOverlays, dirMap);

    const SliceOverlay& overlay = *vfos[targetIndex].overlay;
    if (dirMap.contains(sliceId)) {
        return flagDirectionOnLeft(dirMap[sliceId]);
    }

    VfoWidget::FlagDir dir = VfoWidget::Auto;
    // contentWidth(), not width(): the renderer flips flags at the content
    // edge (repositionVfoFlags / the paintEvent copy), so the predictor must
    // use the same edge — a width() prediction disagrees with the rendered
    // side for markers in the right DBM_STRIP_W band, and panFollowVfo then
    // extends the flag-width trigger on the wrong side (#3482).
    if (vfos.size() == 1) {
        const bool defaultOnLeft = VfoWidget::defaultFlagOnLeftForMode(overlay.mode);
        dir = VfoWidget::autoDirectionForSingleFlag(
            vfos[targetIndex].x, panelWidth, contentWidth(), defaultOnLeft,
            previousOnLeft);
    } else {
        const int deconflictPanelWidth = vfos.first().w ? vfos.first().w->width() : panelWidth;
        dir = deconflictedVfoFlagDirection(
            vfos, targetIndex, deconflictPanelWidth, contentWidth());
    }
    return flagDirectionOnLeft(dir);
}

QString SpectrumWidget::settingsKey(const QString& base) const
{
    if (m_panIndex == 0)
        return base;  // backward compat — no suffix for pan 0
    return QString("%1_%2").arg(base).arg(m_panIndex);
}

void SpectrumWidget::setPanIndex(int idx)
{
    m_panIndex = idx;
    m_wfTimeMarkerSeconds = DisplaySettings::waterfallTimeMarkerSeconds(idx);
    update();
    // Let the overlay menu (the +RX/+TNF/Band/ANT/Display/Memory/DAX button
    // rail) key its persisted collapsed/expanded state to this slot.
    if (m_overlayMenu) {
        m_overlayMenu->setPanSlotIndex(idx);
    }
}

void SpectrumWidget::loadSettings()
{
    m_wfTimeMarkerSeconds = DisplaySettings::waterfallTimeMarkerSeconds(m_panIndex);
    auto& s = AppSettings::instance();
    DisplaySettings::retireRadioOwnedPanSettings(m_panIndex);

    m_spectrumFrac   = std::clamp(s.value(settingsKey("SpectrumSplitRatio"), "0.40").toFloat(), 0.10f, 0.90f);
    m_fftFillAlpha   = s.value(settingsKey("DisplayFftFillAlpha"), "0.70").toFloat();
    const QString fillColorStr = s.value(settingsKey("DisplayFftFillColor"), "#00e5ff").toString();
    QColor parsed(fillColorStr);
    if (parsed.isValid())
        m_fftFillColor = parsed;
    // Trace line color is independent of the fill (#4239). Default matches the
    // legacy look where the line was drawn in the fill color (cyan).
    const QString lineColorStr = s.value(settingsKey("DisplayFftLineColor"), "#00e5ff").toString();
    QColor parsedLine(lineColorStr);
    if (parsedLine.isValid())
        m_fftLineColor = parsedLine;
    m_wfColorGain    = s.value(settingsKey("DisplayWfColorGain"), "50").toInt();
    m_wfBlackLevel   = s.value(settingsKey("DisplayWfBlackLevel"), "15").toInt();
    m_wfAutoBlack    = s.value(settingsKey("DisplayWfAutoBlack"), "True").toString() == "True";
    m_wfAutoBlackOffset = s.value(settingsKey("DisplayWfAutoBlackOffset"), "50").toInt();
    // Auto-black source defaults to client-side (legacy look); radio-side opt-in.
    m_wfAutoBlackRadioSide = s.value(settingsKey("DisplayWfAutoBlackRadioSide"), "False").toString() == "True";
    PerfTelemetry::instance().setWaterfallRate(m_wfLineDuration);
    resetWfTimeScale();
    // NB Waterfall Blanker (#277)
    m_wfBlankerEnabled   = s.value(settingsKey("WaterfallBlankingEnabled"), "False").toString() == "True";
    m_wfBlankerMode      = s.value(settingsKey("WaterfallBlankingMode"), "0").toInt();
    m_wfBlankerThreshold = std::clamp(
        s.value(settingsKey("WaterfallBlankingThreshold"), "1.15").toFloat(), 1.05f, 2.0f);
    const WaterfallScrollback::Settings scrollback = WaterfallScrollback::fromJson(
        s.value(wfScrollbackSettingsKey(), QString()).toString());
    m_wfScrollback.minutes = scrollback.minutes;
    applyWfScrollbackEnabled(scrollback.enabled);
    // Migrate old ShowBandPlan bool → BandPlanFontSize int
    if (s.value("BandPlanFontSize").toString().isEmpty()) {
        m_bandPlanFontSize = s.value("ShowBandPlan", "True").toString() == "True" ? 6 : 0;
    } else {
        m_bandPlanFontSize = s.value("BandPlanFontSize", "6").toInt();
    }
    m_bandPlanShowSpots = s.value("BandPlanShowSpots", "True").toString() == "True";
    m_showKiwiDxSpots = s.value("ShowKiwiDxSpots", "False").toString() == "True";
    m_fftHeatMap     = s.value(settingsKey("DisplayFftHeatMap"), "True").toString() == "True";
    m_showGrid       = s.value(settingsKey("DisplayShowGrid"), "True").toString() == "True";
    m_freqGridSpacingKhz = s.value(settingsKey("DisplayFreqGridSpacing"), "0").toInt();
    m_freqScaleFontPt = std::clamp(
        s.value(settingsKey("DisplayFreqScaleFontPt"), "8").toInt(), 8, 14);
    m_fftLineWidth   = s.value(settingsKey("DisplayFftLineWidth"), "1.0").toFloat();
    loadFftTraceShaping();
    m_noiseFloorEnable = s.value(settingsKey("DisplayNoiseFloorEnable"), "False").toString() == "True";
    const int legacyNoiseFloorPosition = std::clamp(
        s.value(settingsKey("DisplayNoiseFloorPosition"), "75").toInt(), 1, 99);
    const int legacyDssFloorDepth = std::clamp(
        s.value(settingsKey("Display3DFloorDepth"), "6").toInt(), 0, 24);
    loadDisplaySourceTraceSettings(legacyNoiseFloorPosition,
                                   legacyDssFloorDepth);
    m_noiseFloorPosition = m_kiwiSdrWaterfallActive
        ? m_kiwiNoiseFloorPosition
        : m_flexNoiseFloorPosition;
    // Match the enable-time fresh-frame seed used by setNoiseFloorEnable so a
    // restored Floor=on locks onto the current floor without smoothing from a
    // stale value.
    if (m_noiseFloorEnable) {
        armNoiseFloorFastLock(5, 1);
    }
    applyFpsMeterVisibility(
        s.value("DisplayFpsMeters", "False").toString() == "True");
    m_wfColorScheme  = static_cast<WfColorScheme>(
        std::clamp(s.value(settingsKey("DisplayWfColorScheme"), "0").toInt(),
                   0, static_cast<int>(WfColorScheme::Count) - 1));
    // Principle V: the 3D view's controls live in one owned object. The legacy
    // flat Display3DGain key is grandfathered and only seeds the first load.
    loadDisplay3DSettings(s.value(settingsKey("Display3DGain"), "70").toInt());
    m_spectrumRenderMode = static_cast<SpectrumRenderMode>(
        std::clamp(s.value(settingsKey("DisplaySpectrumRenderMode"), "0").toInt(),
                   0, static_cast<int>(SpectrumRenderMode::Count) - 1));
    m_dssFloorOffsetDb = -static_cast<float>(
        m_kiwiSdrWaterfallActive ? m_kiwiDssFloorDepth : m_flexDssFloorDepth);
    m_singleClickTune = s.value("SingleClickTune", "False").toString() == "True";
    m_showTuneGuides  = s.value("ShowTuneGuides", "False").toString() == "True";
    // Per-pan (not global like the flat keys above) — see setShowWsjtxFreq().
    // Read from the Principle V config object, not a flat key.
    m_showWsjtxFreq   = wsjtxOverlayShowFreq(m_panIndex);
    m_extendedFrequencyLine = s.value("ExtendedFrequencyLine", "False").toString() == "True";
    m_extendedPassband = DisplaySettings::extendedPassband();
    m_extendedTnf = DisplaySettings::extendedTnf();
    m_threeDSliceDepth = DisplaySettings::threeDSliceDepth();

    // Background image: the bundled default on every theme until the operator
    // picks one; "none" = explicitly cleared.
    QString bgPath = s.value(settingsKey("BackgroundImage"), kDefaultBackground).toString();
    if (bgPath != "none" && !bgPath.isEmpty())
        setBackgroundImage(bgPath);
    m_bgOpacity = s.value(settingsKey("BackgroundOpacity"), "80").toInt();
    {
        const QString hex = s.value(settingsKey("BackgroundFillColor"), "#0a0a14").toString();
        QColor c(hex);
        if (c.isValid()) m_bgFillColor = c;
    }

    // Sync overlay menu sliders with restored settings
    if (m_overlayMenu) {
        m_overlayMenu->syncDisplaySettings(m_fftAverage, m_fftFps,
            static_cast<int>(m_fftFillAlpha * 100), m_fftWeightedAvg, m_fftFillColor,
            m_wfColorGain, m_wfBlackLevel, m_wfAutoBlack, m_wfAutoBlackOffset,
            m_wfLineDuration,
            m_noiseFloorPosition, m_noiseFloorEnable,
            m_fftHeatMap, static_cast<int>(m_wfColorScheme), m_showGrid,
            m_fftLineWidth, m_wfAutoBlackRadioSide,
            static_cast<int>(m_spectrumRenderMode), dssFloorDepth(),
            m_dssGain, m_fftLineColor, m_dssRowSpanPct, m_dssTiltPct,
            m_dssHistoryPct);
        m_overlayMenu->syncExtraDisplaySettings(m_wfBlankerEnabled,
            m_wfBlankerThreshold, m_bgOpacity, m_freqGridSpacingKhz, m_bgFillColor,
            m_freqScaleFontPt, m_fftSmoothing, m_fftDecombHz);
        m_overlayMenu->syncWaterfallScrollback(m_wfScrollback.enabled,
                                               m_wfScrollback.minutes);
    }
    // Refresh the noise-floor target so the slider position takes effect
    // even when the overlay menu is built but not yet shown.
    refreshNoiseFloorTarget();
}

VfoWidget* SpectrumWidget::addVfoWidget(int sliceId)
{
    if (m_vfoWidgets.contains(sliceId))
        return m_vfoWidgets[sliceId];

    auto* w = new VfoWidget(this);
    w->setProperty("sliceId", sliceId);
    installVfoCursorEventFilter(w);
    // The flag's SmartMTR value labels are painted in our overlay pass; refresh
    // the overlay whenever they change or the flag moves.
    // While FFT frames are presenting, the next one redraws the labels; a
    // render of their own is another whole-window composite (#6883).
    connect(w, &VfoWidget::smartMtrLabelsChanged, this, [this]() {
        invalidateSmartMtrLabels();
    });
    m_vfoWidgets[sliceId] = w;
    w->show();
    w->raise();
    applyActiveVfoZOrder();
    m_overlayMenu->raiseAll();  // keep overlay + panels on top of all VFO widgets
    raisePanadapterMessageOverlay();
    return w;
}

VfoWidget* SpectrumWidget::takeVfoWidget(int sliceId)
{
    VfoWidget* w = m_vfoWidgets.take(sliceId);
    if (!w) {
        return nullptr;
    }
    if (m_vfoWidget == w) {
        m_vfoWidget = nullptr;
    }
    disconnect(w, nullptr, this, nullptr);
    w->removeEventFilter(this);
    const QList<QWidget*> children = w->findChildren<QWidget*>();
    for (QWidget* child : children) {
        child->removeEventFilter(this);
    }
    w->setParent(nullptr);
    return w;
}

void SpectrumWidget::adoptVfoWidget(int sliceId, VfoWidget* widget)
{
    if (!widget) {
        return;
    }
    if (VfoWidget* existing = m_vfoWidgets.value(sliceId, nullptr)) {
        if (existing == widget) {
            return;
        }
        removeVfoWidget(sliceId);
    }
    widget->setParent(this);
    // The flag's close/lock/record/play buttons and collapsed freq label are
    // siblings parented to the SPECTRUM (so they render outside the flag's
    // bounds) — they must move with the flag or they ghost on the old pan
    // (#4037 review).
    widget->reparentFlagSatellites(this);
    widget->setProperty("sliceId", sliceId);
    installVfoCursorEventFilter(widget);
    connect(widget, &VfoWidget::smartMtrLabelsChanged, this,
            [this]() { invalidateSmartMtrLabels(); });
    m_vfoWidgets[sliceId] = widget;
    widget->show();
    widget->raise();
    applyActiveVfoZOrder();
    m_overlayMenu->raiseAll();
    raisePanadapterMessageOverlay();
}

void SpectrumWidget::installVfoCursorEventFilter(VfoWidget* widget)
{
    if (!widget) {
        return;
    }

    widget->setMouseTracking(true);
    widget->installEventFilter(this);
    const QList<QWidget*> children = widget->findChildren<QWidget*>();
    for (QWidget* child : children) {
        child->setMouseTracking(true);
        child->installEventFilter(this);
    }
}

void SpectrumWidget::setVfoCursorOverride(Qt::CursorShape shape)
{
    for (QMap<int, VfoWidget*>::const_iterator it = m_vfoWidgets.cbegin();
         it != m_vfoWidgets.cend(); ++it) {
        VfoWidget* widget = it.value();
        if (!widget) {
            continue;
        }
        setCursorOverride(widget, shape);
        const QList<QWidget*> children = widget->findChildren<QWidget*>();
        for (QWidget* child : children) {
            setCursorOverride(child, shape);
        }
    }
}

void SpectrumWidget::clearVfoCursorOverride()
{
    for (QMap<int, VfoWidget*>::const_iterator it = m_vfoWidgets.cbegin();
         it != m_vfoWidgets.cend(); ++it) {
        VfoWidget* widget = it.value();
        if (!widget) {
            continue;
        }
        clearCursorOverride(widget);
        const QList<QWidget*> children = widget->findChildren<QWidget*>();
        for (QWidget* child : children) {
            clearCursorOverride(child);
        }
    }
}

void SpectrumWidget::removeVfoWidget(int sliceId)
{
    if (auto* w = m_vfoWidgets.take(sliceId)) {
        if (m_vfoWidget == w)
            m_vfoWidget = nullptr;
        delete w;
    }
}

void SpectrumWidget::setActiveVfoWidget(int sliceId)
{
    m_vfoWidget = m_vfoWidgets.value(sliceId, nullptr);
    applyActiveVfoZOrder();
}

void SpectrumWidget::applyActiveVfoZOrder()
{
    const SliceOverlay* active = activeOverlay();
    if (active && active->diversity) {
        for (const SliceOverlay& overlay : m_sliceOverlays) {
            if (overlay.sliceId == active->sliceId) {
                continue;
            }
            if (overlaysAreAttachedDiversityPair(active, overlay)) {
                if (VfoWidget* partner = m_vfoWidgets.value(overlay.sliceId, nullptr)) {
                    partner->raise();
                }
            }
        }
    }

    if (m_vfoWidget) {
        m_vfoWidget->raise();
    }

    if (m_overlayMenu) {
        m_overlayMenu->raiseAll();  // keep overlay above VFO
    }
    raisePanadapterMessageOverlay();
}

// ── Display control setters ──────────────────────────────────────────────────

void SpectrumWidget::setBandPlanManager(BandPlanManager* mgr) {
    m_bandPlanMgr = mgr;
    if (m_overlayMenu) {
        m_overlayMenu->setBandPlanManager(mgr);
    }
    if (mgr) {
        connect(mgr, &BandPlanManager::planChanged, this, [this]() {
            markFrequencyOverlayDirty("bandPlan");
        });
        connect(mgr, &BandPlanManager::kiwiDxSpotsChanged, this, [this]() {
            markFrequencyOverlayDirty("kiwiDxSpots");
        });
    }
}

void SpectrumWidget::setFftAverage(int frames) {
    m_fftAverage = frames;
    if (m_overlayMenu) {
        m_overlayMenu->syncPanProcessingSettings(
            m_fftAverage, m_fftFps, m_fftWeightedAvg);
    }
}

QString SpectrumWidget::fftTraceShapingKey() const
{
    return settingsKey(QStringLiteral("DisplayFftTraceShaping"));
}

void SpectrumWidget::loadFftTraceShaping()
{
    // Defaults first: both off, so an absent or unreadable object leaves the
    // trace exactly as drawn without them.
    m_fftSmoothing = 0;
    m_fftDecombHz = 0;

    const QString raw = AppSettings::instance()
        .value(fftTraceShapingKey(), QString()).toString();
    if (raw.trimmed().isEmpty()) {
        return;
    }
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8(), &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) {
        // Keep the defaults and do not overwrite: see loadDisplay3DSettings().
        qCWarning(lcGui).noquote()
            << "SpectrumWidget: ignoring invalid DisplayFftTraceShaping"
            << fftTraceShapingKey() << error.errorString();
        return;
    }
    const QJsonObject obj = doc.object();
    m_fftSmoothing = std::clamp(obj.value(QStringLiteral("smoothPx")).toInt(0),
                                0, AetherSDR::kFftSmoothingMaxHalfWidthPx);
    m_fftDecombHz = std::clamp(obj.value(QStringLiteral("decombHz")).toInt(0),
                               0, AetherSDR::kFftDecombMaxHz);
}

void SpectrumWidget::saveFftTraceShaping()
{
    QJsonObject obj;
    obj.insert(QStringLiteral("version"), 1);
    obj.insert(QStringLiteral("smoothPx"), m_fftSmoothing);
    obj.insert(QStringLiteral("decombHz"), m_fftDecombHz);

    // One setValue + save for the whole object (Principle XIV).
    auto& s = AppSettings::instance();
    s.setValue(fftTraceShapingKey(), QString::fromUtf8(
        QJsonDocument(obj).toJson(QJsonDocument::Compact)));
    s.save();
}

QString SpectrumWidget::display3DSettingsKey() const
{
    return settingsKey(QStringLiteral("Display3DSettings"));
}

void SpectrumWidget::loadDisplay3DSettings(int legacyGain)
{
    // Defaults first, so an absent or unreadable object still leaves the
    // feature fully configured — the "one place to default" Principle V wants.
    m_dssGain = std::clamp(legacyGain, 0, 100);
    m_dssRowSpanPct = 100;
    m_dssTiltPct = DssRenderer::kDefaultTiltPct;
    m_dssHistoryPct = DssRenderer::kMinHistoryPct;

    const QString raw = AppSettings::instance()
        .value(display3DSettingsKey(), QString()).toString();
    if (raw.trimmed().isEmpty()) {
        // No object yet: this is the one-time migration off the grandfathered
        // flat Display3DGain key. Persist it NOW, otherwise the flat key would
        // be re-read on every launch and "the object owns the value" would only
        // become true once the operator happened to touch a control.
        saveDisplay3DSettings();
    } else {
        QJsonParseError error;
        const QJsonDocument doc =
            QJsonDocument::fromJson(raw.toUtf8(), &error);
        if (error.error != QJsonParseError::NoError || !doc.isObject()) {
            // Keep the defaults rather than half-applying a damaged object, and
            // deliberately do NOT write: overwriting here would destroy the
            // evidence and whatever a future version may have stored.
            qCWarning(lcGui).noquote()
                << "SpectrumWidget: ignoring invalid Display3DSettings"
                << display3DSettingsKey() << error.errorString();
        } else {
            const QJsonObject obj = doc.object();
            if (obj.contains(QStringLiteral("gain"))) {
                m_dssGain = std::clamp(
                    obj.value(QStringLiteral("gain")).toInt(m_dssGain),
                    0, 100);
            }
            if (obj.contains(QStringLiteral("span"))) {
                m_dssRowSpanPct = std::clamp(
                    obj.value(QStringLiteral("span")).toInt(m_dssRowSpanPct),
                    0, 100);
            }
            m_dssTiltPct = std::clamp(
                obj.value(QStringLiteral("tilt")).toInt(m_dssTiltPct),
                DssRenderer::kMinTiltPct, DssRenderer::kMaxTiltPct);
            m_dssHistoryPct = DssRenderer::historyPctStep(
                obj.value(QStringLiteral("history")).toInt(m_dssHistoryPct));
            // An existing object is left exactly as written, including one from
            // a newer version carrying fields this build does not know about.
        }
    }

#ifdef AETHER_GPU_SPECTRUM
    m_dssLutToken = ~0ull;  // gain feeds the GPU palette LUT
#endif
    m_dss.invalidate();     // and the CPU fallback surface colours
}

void SpectrumWidget::saveDisplay3DSettings()
{
    QJsonObject obj;
    obj.insert(QStringLiteral("version"), 1);
    obj.insert(QStringLiteral("gain"), std::clamp(m_dssGain, 0, 100));
    obj.insert(QStringLiteral("span"), std::clamp(m_dssRowSpanPct, 0, 100));
    obj.insert(QStringLiteral("tilt"), m_dssTiltPct);
    obj.insert(QStringLiteral("history"), m_dssHistoryPct);

    // One setValue + save for the whole object (Principle XIV): a crash cannot
    // leave the 3D view half-configured the way per-key writes could.
    auto& s = AppSettings::instance();
    s.setValue(display3DSettingsKey(), QString::fromUtf8(
        QJsonDocument(obj).toJson(QJsonDocument::Compact)));
    s.save();
}

void SpectrumWidget::resetDisplay3DSettings()
{
    m_dssGain = 70;
    m_dssRowSpanPct = 100;
    m_dssTiltPct = DssRenderer::kDefaultTiltPct;
    m_dssHistoryPct = DssRenderer::kMinHistoryPct;
    saveDisplay3DSettings();
#ifdef AETHER_GPU_SPECTRUM
    m_dssLutToken = ~0ull;
#endif
    m_dss.invalidate();
    update();
}

QString SpectrumWidget::displaySourceTraceSettingsKey() const
{
    return settingsKey(QStringLiteral("DisplaySourceTraceSettings"));
}

void SpectrumWidget::loadDisplaySourceTraceSettings(int legacyNoiseFloorPosition,
                                                    int legacyDssFloorDepth)
{
    m_flexNoiseFloorPosition = std::clamp(legacyNoiseFloorPosition, 1, 99);
    m_kiwiNoiseFloorPosition = m_flexNoiseFloorPosition;
    m_flexDssFloorDepth = static_cast<float>(
        std::clamp(legacyDssFloorDepth, 0, 24));
    m_kiwiDssFloorDepth = m_flexDssFloorDepth;

    const QString raw = AppSettings::instance()
        .value(displaySourceTraceSettingsKey(), QString()).toString();
    if (raw.trimmed().isEmpty()) {
        return;
    }

    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8(), &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) {
        qCWarning(lcGui).noquote()
            << "SpectrumWidget: ignoring invalid DisplaySourceTraceSettings"
            << displaySourceTraceSettingsKey() << error.errorString();
        return;
    }

    const auto applySource = [](const QJsonObject& source,
                                int& noiseFloorPosition,
                                float& dssFloorDepth) {
        if (source.contains(QStringLiteral("noiseFloorPosition"))) {
            noiseFloorPosition = std::clamp(
                source.value(QStringLiteral("noiseFloorPosition")).toInt(
                    noiseFloorPosition),
                1, 99);
        }
        if (source.contains(QStringLiteral("dssFloorDepth"))) {
            dssFloorDepth = std::clamp(
                static_cast<float>(source.value(
                    QStringLiteral("dssFloorDepth")).toDouble(dssFloorDepth)),
                0.0f, 24.0f);
        }
    };

    const QJsonObject obj = doc.object();
    applySource(obj.value(QStringLiteral("flex")).toObject(),
                m_flexNoiseFloorPosition, m_flexDssFloorDepth);
    applySource(obj.value(QStringLiteral("kiwi")).toObject(),
                m_kiwiNoiseFloorPosition, m_kiwiDssFloorDepth);
}

void SpectrumWidget::saveDisplaySourceTraceSettings()
{
    auto sourceObject = [](int noiseFloorPosition, float dssFloorDepth) {
        QJsonObject source;
        source.insert(QStringLiteral("noiseFloorPosition"),
                      std::clamp(noiseFloorPosition, 1, 99));
        source.insert(QStringLiteral("dssFloorDepth"),
                      static_cast<double>(
                          std::clamp(dssFloorDepth, 0.0f, 24.0f)));
        return source;
    };

    QJsonObject obj;
    obj.insert(QStringLiteral("version"), 1);
    obj.insert(QStringLiteral("flex"),
               sourceObject(m_flexNoiseFloorPosition, m_flexDssFloorDepth));
    obj.insert(QStringLiteral("kiwi"),
               sourceObject(m_kiwiNoiseFloorPosition, m_kiwiDssFloorDepth));

    auto& s = AppSettings::instance();
    s.setValue(displaySourceTraceSettingsKey(), QString::fromUtf8(
        QJsonDocument(obj).toJson(QJsonDocument::Compact)));
    s.save();
}

void SpectrumWidget::setNoiseFloorPositionForSource(bool kiwiSource,
                                                    int pos,
                                                    bool persist)
{
    const int clampedPosition = std::clamp(pos, 1, 99);
    if (kiwiSource) {
        m_kiwiNoiseFloorPosition = clampedPosition;
    } else {
        m_flexNoiseFloorPosition = clampedPosition;
    }

    if (kiwiSource == m_kiwiSdrWaterfallActive) {
        m_noiseFloorPosition = clampedPosition;
    }

    if (persist) {
        saveDisplaySourceTraceSettings();
    }
}

void SpectrumWidget::restoreNoiseFloorPositionForCurrentSource(bool syncMenu)
{
    m_noiseFloorPosition = m_kiwiSdrWaterfallActive
        ? m_kiwiNoiseFloorPosition
        : m_flexNoiseFloorPosition;
    refreshNoiseFloorTarget();
    if (syncMenu) {
        emit noiseFloorPositionResolved(m_noiseFloorPosition);
    }
}

void SpectrumWidget::setNoiseFloorPosition(int pos) {
    setNoiseFloorPositionForSource(m_kiwiSdrWaterfallActive, pos, true);
    m_pendingDbmRangeEcho = false;
    m_pendingDbmRangeEchoFromAutoFloor = false;
    m_pendingDbmRangeEchoStartMs = 0;
    refreshNoiseFloorTarget();
    if (m_noiseFloorEnable) {
        const QVector<float>& baselineBins = noiseFloorAutoLevelBins();
        if (!m_noiseFloorBaselineValid && !baselineBins.isEmpty()) {
            const float baselineDbm = estimateNoiseFloorDbm(baselineBins);
            if (baselineDbm > -500.0f) {
                m_noiseFloorBaselineDbm = baselineDbm;
                m_noiseFloorBaselineValid = true;
                m_noiseFloorLastSampleMs = QDateTime::currentMSecsSinceEpoch();
                m_noiseFloorCandidateValid = false;
                m_noiseFloorCandidateFrames = 0;
            }
        }
        applyNoiseFloorAutoAdjust(QDateTime::currentMSecsSinceEpoch());
    }
}
void SpectrumWidget::setNoiseFloorEnable(bool on) {
    m_pendingDbmRangeEcho = false;
    m_pendingDbmRangeEchoFromAutoFloor = false;
    m_pendingDbmRangeEchoStartMs = 0;
    m_noiseFloorEnable = on;
    m_noiseFloorReacquisition.cancel();
    resetNoiseFloorBaseline();
    // Five fresh frames after enable so we lock onto the current
    // floor without smoothing from a stale value.
    if (on) {
        armNoiseFloorFastLock(5, 1);
    }
    if (on) {
        refreshNoiseFloorTarget();
    }
    auto& s = AppSettings::instance();
    s.setValue(settingsKey("DisplayNoiseFloorEnable"), on ? "True" : "False");
    s.save();
}
void SpectrumWidget::reacquireNoiseFloorLock() {
    m_dssFloorAnchorDbm = -1000.0f;
    m_dssFloorAnchorValid = false;
    if (!m_noiseFloorEnable) return;
    m_pendingDbmRangeEcho = false;
    m_pendingDbmRangeEchoFromAutoFloor = false;
    m_pendingDbmRangeEchoStartMs = 0;
    resetNoiseFloorBaseline();
    if (m_radioOwnsDbmScale && !m_panBinsAbsolute && !m_kiwiSdrWaterfallActive) {
        prepareForFftScaleChange();
    } else {
        armNoiseFloorFastLock(30, 1);
    }
    m_measuredNoiseFloorDbm = -1000.0f;
}

void SpectrumWidget::reacquireNoiseFloorLockFromVisibleSource()
{
    const QVector<float>& bins = noiseFloorAutoLevelBins();
    if (m_noiseFloorEnable) {
        reacquireNoiseFloorLock();
    } else {
        m_measuredNoiseFloorDbm = -1000.0f;
        m_dssFloorAnchorDbm = -1000.0f;
        m_dssFloorAnchorValid = false;
    }

    if (bins.isEmpty()) {
        return;
    }

    const float frameFloor = estimateNoiseFloorDbm(bins);
    if (frameFloor > -500.0f) {
        m_measuredNoiseFloorDbm = frameFloor;
        if (!m_kiwiSdrWaterfallActive) {
            m_dssFloorAnchorDbm = frameFloor;
            m_dssFloorAnchorValid = true;
        }
    }
    if (!m_noiseFloorEnable) {
        return;
    }

    updateNoiseFloorBaseline(bins, true);
    if (m_noiseFloorFreshFrameCount > 0) {
        --m_noiseFloorFreshFrameCount;
    }
}

void SpectrumWidget::suspendNoiseFloorAutoAdjustUntil(qint64 untilMs)
{
    if (untilMs <= 0) {
        return;
    }

    m_noiseFloorAutoAdjustHoldUntilMs =
        std::max(m_noiseFloorAutoAdjustHoldUntilMs, untilMs);
    if (m_pendingDbmRangeEchoFromAutoFloor) {
        m_pendingDbmRangeEcho = false;
        m_pendingDbmRangeEchoFromAutoFloor = false;
        m_pendingDbmRangeEchoStartMs = 0;
    }
    m_noiseFloorCandidateValid = false;
    m_noiseFloorCandidateFrames = 0;
}

void SpectrumWidget::resumeNoiseFloorAutoAdjust()
{
    m_noiseFloorAutoAdjustHoldUntilMs = 0;
    if (!m_noiseFloorEnable) {
        return;
    }

    resetNoiseFloorBaseline();
    armNoiseFloorFastLock(8, 1);
}

void SpectrumWidget::prepareForFftScaleChange()
{
    m_resetFftSmoothingOnNextFrame = true;
    if (!m_noiseFloorEnable) return;

    constexpr qint64 kScaleSettleMs = 750;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    m_noiseFloorScaleSettlingUntilMs =
        std::max(m_noiseFloorScaleSettlingUntilMs, nowMs + kScaleSettleMs);
    if (m_radioOwnsDbmScale && !m_panBinsAbsolute && !m_kiwiSdrWaterfallActive) {
        m_noiseFloorReacquisition.arm(m_noiseFloorScaleSettlingUntilMs);
    }
    armNoiseFloorFastLock(8, 1);
    m_noiseFloorCandidateValid = false;
    m_noiseFloorCandidateFrames = 0;
}

void SpectrumWidget::setEncoderDbmRange(float minDbm, float maxDbm, quint64 decodeGeneration)
{
    if (!dbmRangeLooksPlausible(minDbm, maxDbm)) {
        return;
    }
    m_dbmFrameGuard.setTargetScale({minDbm, maxDbm, decodeGeneration});
    if (m_encoderRangeValid && m_encoderMinDbm == minDbm && m_encoderMaxDbm == maxDbm) {
        return;
    }
    m_encoderMinDbm = minDbm;
    m_encoderMaxDbm = maxDbm;
    m_encoderRangeValid = true;
    ++m_encoderRangeGeneration;
    m_encoderRangeChangedMs = QDateTime::currentMSecsSinceEpoch();
    prepareForFftScaleChange();
}

void SpectrumWidget::beginFftPixelScaleSettle()
{
    // Monotonic: never shorten a settle window already armed (e.g. by an
    // earlier request in a rapid drag, or by the echo re-arm below).
    m_flexDssFftScaleSettlingUntilMs = std::max(
        m_flexDssFftScaleSettlingUntilMs,
        QDateTime::currentMSecsSinceEpoch() + kDssFftPixelScaleSettleMs);
}

void SpectrumWidget::prepareForFftPixelScaleChange()
{
    prepareForFftScaleChange();
    beginFftPixelScaleSettle();

    // A y_pixels transition changes how future raw FFT pixel values decode to
    // dBm. Already-decoded rows remain valid physical dBm samples, so preserve
    // the visible surface and retained history across a resize. The settle gate
    // rejects ambiguous in-flight rows; only its temporal filter inputs need
    // resetting. Keep Kiwi state untouched when the hidden Flex decoder changes.
    if (m_kiwiSdrWaterfallActive) {
        if (!m_nativeWaterfallState.dss.isNull()) {
            m_nativeWaterfallState.dss->resetInputSmoothing();
        }
    } else {
        m_dss.resetInputSmoothing();
    }
}

void SpectrumWidget::setFftWeightedAvg(bool on) {
    m_fftWeightedAvg = on;
    if (m_overlayMenu) {
        m_overlayMenu->syncPanProcessingSettings(
            m_fftAverage, m_fftFps, m_fftWeightedAvg);
    }
}
void SpectrumWidget::setFftFps(int fps) {
    m_fftFps = fps;
    if (m_overlayMenu) {
        m_overlayMenu->syncPanProcessingSettings(
            m_fftAverage, m_fftFps, m_fftWeightedAvg);
    }
}
void SpectrumWidget::setFftHeatMap(bool on) {
    m_fftHeatMap = on;
    auto& s = AppSettings::instance();
    s.setValue(settingsKey("DisplayFftHeatMap"), on ? "True" : "False");
    s.save();
}
void SpectrumWidget::setShowGrid(bool on) {
    if (m_showGrid == on) {
        return;
    }
    m_showGrid = on;
    auto& s = AppSettings::instance();
    s.setValue(settingsKey("DisplayShowGrid"), on ? "True" : "False");
    s.save();
    markBackgroundOverlayDirty("grid");
}
void SpectrumWidget::setFreqGridSpacing(int khz) {
    if (m_freqGridSpacingKhz == khz) {
        return;
    }
    m_freqGridSpacingKhz = khz;
    auto& s = AppSettings::instance();
    s.setValue(settingsKey("DisplayFreqGridSpacing"), QString::number(khz));
    s.save();
    markStaticOverlayDirty("gridSpacing");
    if (m_showGrid) {
        markBackgroundOverlayDirty("grid");
    }
}
void SpectrumWidget::setFreqScaleFontPt(int pt) {
    const int clamped = std::clamp(pt, 8, 14);
    if (m_freqScaleFontPt == clamped) {
        return;
    }
    m_freqScaleFontPt = clamped;
    auto& s = AppSettings::instance();
    s.setValue(settingsKey("DisplayFreqScaleFontPt"), QString::number(m_freqScaleFontPt));
    s.save();
    // Scale height also moves the spectrum's grid, spots and slice markers.
    markOverlayDirty("freqScaleFont");
}
void SpectrumWidget::setShowFpsMeters(bool on) {
    applyFpsMeterVisibility(on);
    auto& s = AppSettings::instance();
    s.setValue("DisplayFpsMeters", on ? "True" : "False");
    s.save();

    // Keep FPS meters global across docked and sibling panadapters.
    if (QWidget* top = window()) {
        const auto siblings = top->findChildren<SpectrumWidget*>();
        for (SpectrumWidget* sw : siblings) {
            if (sw != this)
                sw->applyFpsMeterVisibility(on);
        }
    }
}

void SpectrumWidget::setFpsMeterSyncStatsProvider(std::function<QString()> provider) {
    m_fpsMeterSyncStatsProvider = std::move(provider);
    updateFpsMeterSyncStatsLabel(true);
}

void SpectrumWidget::applyFpsMeterVisibility(bool on) {
    const bool changed = (m_showFpsMeters != on);
    m_showFpsMeters = on;
    resetFpsMeterWindow();
    if (m_fpsMeterTimer) {
        if (on) {
            m_fpsMeterTimer->start();
        } else {
            m_fpsMeterTimer->stop();
        }
    }
    updateFpsMeterLabels();
    updateFpsMeterSyncStatsLabel(true);
    if (changed) {
        markStaticOverlayDirty("fpsMeter");
    }
}
void SpectrumWidget::resetFpsMeterWindow() {
    m_panadapterFrameCount = 0;
    m_waterfallFrameCount = 0;
    m_kiwiSdrWaterfallFrameCount = 0;
    m_panadapterFps = 0.0;
    m_waterfallFps = 0.0;
    m_kiwiSdrWaterfallFps = 0.0;
    m_fpsMeterWindow.restart();
}
void SpectrumWidget::updateFpsMeterValues() {
    if (!m_showFpsMeters)
        return;
    if (!m_fpsMeterWindow.isValid()) {
        resetFpsMeterWindow();
        return;
    }
    const qint64 elapsedMs = m_fpsMeterWindow.elapsed();
    if (elapsedMs <= 0)
        return;

    const double scale = 1000.0 / static_cast<double>(elapsedMs);
    m_panadapterFps = m_panadapterFrameCount * scale;
    m_waterfallFps = m_waterfallFrameCount * scale;
    m_kiwiSdrWaterfallFps = m_kiwiSdrWaterfallFrameCount * scale;
    m_panadapterFrameCount = 0;
    m_waterfallFrameCount = 0;
    m_kiwiSdrWaterfallFrameCount = 0;
    m_fpsMeterWindow.restart();
    updateFpsMeterLabels();
}
void SpectrumWidget::recordPanadapterFrame() {
    if (m_showFpsMeters) {
        ++m_panadapterFrameCount;
        updateFpsMeterSyncStatsLabel();
    }
}
void SpectrumWidget::recordWaterfallFrame(int rows) {
    if (m_showFpsMeters && rows > 0)
        m_waterfallFrameCount += rows;
}
void SpectrumWidget::recordKiwiSdrWaterfallFrame(int rows) {
    if (m_showFpsMeters && rows > 0)
        m_kiwiSdrWaterfallFrameCount += rows;
}

void SpectrumWidget::createFpsMeterLabels() {
    const QString style = QStringLiteral(
        "QLabel {"
        " background: rgba(15, 15, 26, 210);"
        " border: 1px solid rgba(255, 255, 255, 170);"
        " border-radius: 3px;"
        " color: #9ceeff;"
        " font-size: 9pt;"
        " font-weight: bold;"
        " padding: 3px 6px;"
        "}");

    auto makeLabel = [this, &style]() {
        auto* label = new QLabel(this);
        label->setAttribute(Qt::WA_TransparentForMouseEvents);
        label->setAlignment(Qt::AlignCenter);
        label->setStyleSheet(style);
        if (m_overlayMenu) {
            label->stackUnder(m_overlayMenu);
        }
        label->hide();
        return label;
    };

    m_panFpsMeterLabel = makeLabel();
    m_wfFpsMeterLabel = makeLabel();
    m_syncFpsMeterLabel = makeLabel();
    m_syncFpsMeterLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    updateFpsMeterLabels();
}

void SpectrumWidget::updateFpsMeterLabels() {
    if (!m_panFpsMeterLabel || !m_wfFpsMeterLabel || !m_syncFpsMeterLabel) {
        return;
    }

    const double visibleWaterfallFps = m_kiwiSdrWaterfallActive
        ? m_kiwiSdrWaterfallFps
        : m_waterfallFps;
    const double visiblePanadapterFps = m_kiwiSdrWaterfallActive
        ? m_kiwiSdrWaterfallFps
        : m_panadapterFps;
    m_panFpsMeterLabel->setText(QStringLiteral("PAN %1 FPS").arg(visiblePanadapterFps, 0, 'f', 1));
    m_wfFpsMeterLabel->setText(QStringLiteral("WF %1 FPS").arg(visibleWaterfallFps, 0, 'f', 1));
    m_panFpsMeterLabel->adjustSize();
    m_wfFpsMeterLabel->adjustSize();
    updateFpsMeterSyncStatsLabel(true);
    positionFpsMeterLabels();
}

void SpectrumWidget::updateFpsMeterSyncStatsLabel(bool force) {
    if (!m_syncFpsMeterLabel) {
        return;
    }
    if (!force && m_syncFpsMeterUpdateTimer.isValid()
        && m_syncFpsMeterUpdateTimer.elapsed() < 200) {
        return;
    }
    m_syncFpsMeterUpdateTimer.restart();

    if (!m_showFpsMeters || !m_fpsMeterSyncStatsProvider) {
        m_syncFpsMeterLabel->clear();
        m_syncFpsMeterLabel->hide();
        return;
    }

    const QString text = m_fpsMeterSyncStatsProvider();
    if (text.isEmpty()) {
        m_syncFpsMeterLabel->clear();
        m_syncFpsMeterLabel->hide();
        return;
    }

    if (m_syncFpsMeterLabel->text() != text) {
        m_syncFpsMeterLabel->setText(text);
        m_syncFpsMeterLabel->adjustSize();
    }
    positionFpsMeterLabels();
}

int SpectrumWidget::spectrumPixelHeight() const
{
    const int chromeH = freqScaleH() + DIVIDER_H;
    const int contentH = std::max(0, height() - chromeH);
    return std::max(1, static_cast<int>(contentH * m_spectrumFrac));
}

int SpectrumWidget::waterfallPixelHeight() const
{
    // Derived as the REMAINDER of the split, not as a second independent
    // truncation of contentH * (1 - m_spectrumFrac). Those two expressions are
    // not equivalent under integer truncation — they differ by one pixel for
    // most window heights — and using each in a different place is what caused
    // the waterfall image and its destination rect to disagree.
    const int chromeH = freqScaleH() + DIVIDER_H;
    const int contentH = std::max(0, height() - chromeH);
    return std::max(0, contentH - spectrumPixelHeight());
}

void SpectrumWidget::positionFpsMeterLabels() {
    if (!m_panFpsMeterLabel || !m_wfFpsMeterLabel || !m_syncFpsMeterLabel) {
        return;
    }

    auto hideMeters = [this]() {
        m_panFpsMeterLabel->hide();
        m_wfFpsMeterLabel->hide();
        m_syncFpsMeterLabel->hide();
    };

    if (!m_showFpsMeters || width() <= 0 || height() <= 0) {
        hideMeters();
        return;
    }

    const int chromeH = freqScaleH() + DIVIDER_H;
    const int contentH = height() - chromeH;
    if (contentH <= 0) {
        hideMeters();
        return;
    }

    const int specH = spectrumPixelHeight();
    const int wfY = specH + DIVIDER_H + freqScaleH();
    const QRect specRect(0, 0, width(), specH);
    const QRect wfRect(0, wfY, width(), height() - wfY);

    auto positionMeter = [](QLabel* label, const QRect& area,
                            int bottomInset, int rightInset) -> QRect {
        if (area.width() < 56 || area.height() < 18) {
            label->hide();
            return {};
        }

        const QSize labelSize = label->sizeHint();
        if (area.width() < labelSize.width() + rightInset + 12
            || area.height() < labelSize.height() + 8) {
            label->hide();
            return {};
        }

        const int plotRight = area.right() - rightInset;
        int x = plotRight - labelSize.width() - 8;
        int y = area.bottom() - labelSize.height() - bottomInset;
        if (x + labelSize.width() > plotRight - 4) {
            x = plotRight - labelSize.width() - 4;
        }
        if (x < area.left() + 4) {
            x = area.left() + 4;
        }
        if (y + labelSize.height() > area.bottom() - 4) {
            y = area.bottom() - labelSize.height() - 4;
        }
        if (y < area.top() + 4) {
            y = area.top() + 4;
        }

        label->move(x, y);
        label->show();
        return QRect(QPoint(x, y), labelSize);
    };

    const int panBottomInset = (m_bandPlanFontSize > 0)
        ? m_bandPlanFontSize + 12
        : 6;
    const QRect panMeterRect =
        positionMeter(m_panFpsMeterLabel, specRect, panBottomInset, DBM_STRIP_W);
    if (m_syncFpsMeterLabel->text().isEmpty() || panMeterRect.isEmpty()) {
        m_syncFpsMeterLabel->hide();
    } else {
        const QSize syncSize = m_syncFpsMeterLabel->sizeHint();
        const int gap = 6;
        const int minX = specRect.left() + 4;
        const int minY = specRect.top() + 4;
        const int maxBottom = specRect.bottom() - 4;
        const int x = panMeterRect.left() - syncSize.width() - gap;
        int y = panMeterRect.bottom() - syncSize.height() + 1;
        if (y < minY) {
            y = minY;
        }
        if (y + syncSize.height() > maxBottom) {
            y = maxBottom - syncSize.height();
        }

        if (x < minX || y < minY
            || specRect.height() < syncSize.height() + 8) {
            m_syncFpsMeterLabel->hide();
        } else {
            m_syncFpsMeterLabel->move(x, y);
            m_syncFpsMeterLabel->show();
        }
    }
    positionMeter(m_wfFpsMeterLabel, wfRect, 6, waterfallStripWidth());
    if (m_overlayMenu) {
        m_overlayMenu->raiseAll();
    }
}

bool SpectrumWidget::anyDragActive() const {
    return m_draggingDivider
        || m_draggingBandwidth
        || m_draggingPan
        || m_draggingFilter != FilterEdge::None
        || m_draggingVfo
        || m_draggingDbm
        || m_draggingDbmRange
        || m_draggingDssFloor
        || m_draggingTimeScale
        || m_draggingTimeScaleRate
        || m_draggingTnfId >= 0;
}
void SpectrumWidget::publishPerfDragState() const {
    PerfTelemetry::instance().setDragActive(anyDragActive());
}

float SpectrumWidget::estimateNoiseFloorDbm(const QVector<float>& bins) const
{
    // The estimator itself lives in NoiseFloorEstimator.h so a test can drive
    // it without a QApplication -- same reason the gate it feeds lives in
    // NoiseFloorAutoAdjustGate.h. This stays as the QVector-shaped seam every
    // call site here already uses.
    return AetherSDR::estimateNoiseFloorDbm(
        std::span<const float>(bins.constData(), static_cast<std::size_t>(bins.size())));
}

float SpectrumWidget::estimateKiwiSdrVisualNoiseFloorDbm(
    const QVector<float>& bins) const
{
    if (bins.isEmpty()) {
        return -1000.0f;
    }

    const int stride = std::max(1, static_cast<int>(bins.size() / 512));
    QVector<float> finite;
    finite.reserve((bins.size() + stride - 1) / stride);
    for (int i = 0; i < bins.size(); i += stride) {
        const float v = bins[i];
        if (std::isfinite(v)) {
            finite.append(v);
        }
    }
    if (finite.isEmpty()) {
        return -1000.0f;
    }

    const int middle = finite.size() / 2;
    std::nth_element(finite.begin(), finite.begin() + middle, finite.end());
    return finite[middle];
}

float SpectrumWidget::estimateKiwiSdrTraceFloorDbm(
    const QVector<float>& bins) const
{
    return KiwiSdrTraceMath::estimateTraceFloorDbm(
        bins, kKiwiSdrWaterfallMinDbm);
}

void SpectrumWidget::stabilizeKiwiSdrFftTrace(QVector<float>& bins,
                                              bool allowFloorAdapt)
{
    KiwiSdrTraceMath::TraceFloorState state{
        m_kiwiSdrFftTraceFloorDbm,
        m_kiwiSdrFftTraceFloorValid
    };
    KiwiSdrTraceMath::stabilizeTraceFloor(
        bins, state, allowFloorAdapt,
        kKiwiSdrWaterfallMinDbm, kKiwiSdrWaterfallMaxDbm);
    m_kiwiSdrFftTraceFloorDbm = state.floorDbm;
    m_kiwiSdrFftTraceFloorValid = state.valid;
    if (allowFloorAdapt && state.valid && state.floorDbm > -500.0f) {
        StablePresentationAnchor& anchor =
            m_kiwiDssFloorAnchorsByProfile[m_kiwiSdrWaterfallProfileId];
        observeStablePresentationAnchor(anchor, state.floorDbm, 3, 0.5f);
    }
}

void SpectrumWidget::updateKiwiSdrSquelchVisualFloor(float floorDbm)
{
    if (m_kiwiSdrSquelchMeterFloorValid) {
        return;
    }
    if (!std::isfinite(floorDbm)) {
        return;
    }

    const float clamped = std::clamp(
        floorDbm, kKiwiSdrWaterfallMinDbm, kKiwiSdrWaterfallMaxDbm);
    if (m_kiwiSdrSquelchLiveFloorDbm <= -500.0f) {
        m_kiwiSdrSquelchLiveFloorDbm = clamped;
    } else {
        const float delta = clamped - m_kiwiSdrSquelchLiveFloorDbm;
        if (std::abs(delta) >= 0.10f) {
            const float alpha = delta > 0.0f ? 0.06f : 0.18f;
            m_kiwiSdrSquelchLiveFloorDbm =
                (1.0f - alpha) * m_kiwiSdrSquelchLiveFloorDbm
                + alpha * clamped;
        }
    }

    if (!m_kiwiSdrSquelchLineVisible) {
        return;
    }

    if (m_kiwiSdrSquelchLineFloorRelative) {
        markStaticOverlayDirty("kiwiSquelch");
    } else if (!m_kiwiSdrSquelchPinnedThresholdValid
               || !m_kiwiSdrSquelchPinnedDisplayNormValid) {
        pinKiwiSdrManualSquelchLine();
        markStaticOverlayDirty("kiwiSquelch");
    }
}

void SpectrumWidget::pinKiwiSdrManualSquelchLine()
{
    if (!m_kiwiSdrSquelchLineVisible
        || m_kiwiSdrSquelchLineFloorRelative
        || m_kiwiSdrSquelchLevel == KiwiSdrProtocol::kSquelchOffLevel) {
        return;
    }

    if (m_kiwiSdrSquelchLiveFloorDbm <= -500.0f) {
        m_kiwiSdrSquelchPinnedFloorDbm = -999.0f;
        m_kiwiSdrSquelchPinnedFloorValid = false;
        m_kiwiSdrSquelchPinnedThresholdDbm = -999.0f;
        m_kiwiSdrSquelchPinnedThresholdValid = false;
        m_kiwiSdrSquelchPinnedDisplayNorm = -1.0f;
        m_kiwiSdrSquelchPinnedDisplayNormValid = false;
        return;
    }

    m_kiwiSdrSquelchPinnedFloorDbm = m_kiwiSdrSquelchLiveFloorDbm;
    m_kiwiSdrSquelchPinnedFloorValid = true;
    m_kiwiSdrSquelchPinnedThresholdDbm =
        m_kiwiSdrSquelchPinnedFloorDbm
        + static_cast<float>(m_kiwiSdrSquelchLevel);
    m_kiwiSdrSquelchPinnedThresholdValid = true;
    if (m_dynamicRange > 0.0f) {
        m_kiwiSdrSquelchPinnedDisplayNorm = std::clamp(
            (m_refLevel - m_kiwiSdrSquelchPinnedThresholdDbm)
                / m_dynamicRange,
            0.0f, 1.0f);
        m_kiwiSdrSquelchPinnedDisplayNormValid = true;
    } else {
        m_kiwiSdrSquelchPinnedDisplayNorm = -1.0f;
        m_kiwiSdrSquelchPinnedDisplayNormValid = false;
    }
}

void SpectrumWidget::beginDbmRangeTransition(float oldMinDbm, float oldMaxDbm,
                                             float newMinDbm, float newMaxDbm)
{
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    m_pendingDbmRangeEcho = true;
    m_pendingDbmRangeEchoFromAutoFloor = false;
    m_pendingDbmRangeEchoStartMs = nowMs;
    m_pendingMinDbm = newMinDbm;
    m_pendingMaxDbm = newMaxDbm;
    m_dbmFrameGuard.arm(
        m_encoderRangeValid
            ? DbmRangeTransition::Range{m_encoderMinDbm, m_encoderMaxDbm}
            : DbmRangeTransition::Range{oldMinDbm, oldMaxDbm},
        {newMinDbm, newMaxDbm}, nowMs, kDbmRangeHandshakeTimeoutMs);
    m_dbmReleasePreviewOldMinDbm = oldMinDbm;
    m_dbmReleasePreviewOldMaxDbm = oldMaxDbm;
    m_dbmReleasePreviewNewMinDbm = newMinDbm;
    m_dbmReleasePreviewNewMaxDbm = newMaxDbm;
    m_dbmReleaseRebaseUntilMs =
        (std::abs(oldMinDbm - newMinDbm) > kDbmReleasePreviewChangeThresholdDb
         || std::abs(oldMaxDbm - newMaxDbm) > kDbmReleasePreviewChangeThresholdDb)
        ? nowMs + kDbmRangeHandshakeTimeoutMs
        : 0;
    m_resetFftSmoothingOnNextFrame = true;
}

bool SpectrumWidget::flexInputFloorLooksClipped() const
{
    if (m_kiwiSdrWaterfallActive || m_panBinsAbsolute
        || !m_encoderRangeValid || m_bins.isEmpty()) {
        return false;
    }
    const FftFloorClipStats stats = fftFloorClipStats(m_bins);
    const float rowStepDb = (m_encoderMaxDbm - m_encoderMinDbm)
        / (m_encoderYPixels - 1);
    const float frameMinDbm = *std::min_element(m_bins.cbegin(), m_bins.cend());
    return frameMinDbm <= m_encoderMinDbm + 1.5f * rowStepDb
        && flexFftFrameNeedsHeadroomRecovery(
        m_kiwiSdrWaterfallActive,
        stats.finiteBins,
        stats.minValueBins,
        stats.longestMinRunBins);
}

namespace {
constexpr float kFlexRecoveryHeadroomDb = 24.0f;
} // namespace

// Headroom recovery rewrites the radio's min_dbm/max_dbm, which Flex stores per
// band, so it runs only for Auto Floor and only on a pan this session owns.
bool SpectrumWidget::flexHeadroomRecoveryAllowed() const
{
    return m_radioOwnsDbmScale && m_noiseFloorEnable && canCommandDbmRange()
        && !m_panBinsAbsolute && m_encoderRangeValid && !m_kiwiSdrWaterfallActive;
}

// True when a clipped encoder floor can still be recovered: recovery is
// allowed and the -180 dBm / 180 dB-span limits leave room to move the floor.
// Only then is it worth holding the floor estimate for a fresh frame.
bool SpectrumWidget::flexFloorClipAwaitsRecovery() const
{
    if (!flexHeadroomRecoveryAllowed() || !flexInputFloorLooksClipped()) {
        return false;
    }
    const DbmRangeTransition::Range current{m_encoderMinDbm, m_encoderMaxDbm};
    return DbmRangeTransition::materiallyDifferent(
        current, DbmRangeTransition::clippedFloorRecoveryRange(
                     current.minDbm, current.maxDbm, kFlexRecoveryHeadroomDb));
}

bool SpectrumWidget::requestFlexRadioHeadroom(qint64 nowMs)
{
    if (!flexHeadroomRecoveryAllowed() || m_bins.isEmpty() || m_transmitting
        || flexDssFftScaleSettling()
        || isDraggingDbmScale()
        || m_pendingDbmRangeEcho
        || m_dbmReleaseRebaseUntilMs > nowMs
        || nowMs - m_encoderRangeChangedMs < kFrequencyRangeSettleMs
        || m_noiseFloorScaleSettlingUntilMs > nowMs) {
        return false;
    }

    const bool floorRecoverable = flexFloorClipAwaitsRecovery();
    const float rowStepDb = (m_encoderMaxDbm - m_encoderMinDbm)
        / (m_encoderYPixels - 1);
    const bool peakClipped = fftPeakTouchesEncoderCeiling(
        std::span<const float>(m_bins.constData(), m_bins.size()), m_encoderMaxDbm, rowStepDb);
    if (!floorRecoverable && !peakClipped) {
        return false;
    }

    // A clipped frame contains no usable floor estimate: its apparent floor
    // is merely the radio encoder's lower endpoint. Do not let it move the
    // presentation axis. Ask the radio for enough lower headroom in one step,
    // then let a fresh, unclipped frame drive the normal client-side floor.
    // A floor already at its limit is not held: nothing can recover it.
    constexpr qint64 kRecoveryRequestIntervalMs = 1000;
    const DbmRangeTransition::Range current{m_encoderMinDbm, m_encoderMaxDbm};
    DbmRangeTransition::Range candidate = DbmRangeTransition::clippedFloorRecoveryRange(
        current.minDbm, current.maxDbm, floorRecoverable ? kFlexRecoveryHeadroomDb : 0.0f);
    candidate = DbmRangeTransition::clippedPeakRecoveryRange(
        candidate.minDbm, candidate.maxDbm, peakClipped ? kFlexRecoveryHeadroomDb : 0.0f);
    if (!DbmRangeTransition::materiallyDifferent(current, candidate)) {
        return false;
    }
    if (m_lastDssRadioHeadroomRequestMs <= 0
        || nowMs - m_lastDssRadioHeadroomRequestMs
            >= kRecoveryRequestIntervalMs) {
        m_lastDssRadioHeadroomRequestMs = nowMs;
        emit radioDbmHeadroomRecoveryRequested(
            floorRecoverable ? kFlexRecoveryHeadroomDb : 0.0f,
            peakClipped ? kFlexRecoveryHeadroomDb : 0.0f);
    }
    return floorRecoverable;
}

void SpectrumWidget::clearDbmReleaseRebase(bool forgetFrames)
{
    if (forgetFrames) {
        m_dbmFrameGuard.clear();
    }
    m_dbmReleaseRebaseUntilMs = 0;
    m_dbmReleasePreviewOldMinDbm = 0.0f;
    m_dbmReleasePreviewOldMaxDbm = 0.0f;
    m_dbmReleasePreviewNewMinDbm = 0.0f;
    m_dbmReleasePreviewNewMaxDbm = 0.0f;
}

void SpectrumWidget::armDssZoomFloorSyncAfterSettle()
{
    const bool flex3dActive =
        m_spectrumRenderMode == SpectrumRenderMode::Mode3D
        && !m_kiwiSdrWaterfallActive;
    m_dssZoomFloorSync.settle(flex3dActive);
    if (!m_dssZoomFloorSync.waitingForFreshFrame()) {
        return;
    }

    // The range command has only just gone out and the radio needs ~100-300 ms
    // to switch bandwidth. The scale-drag release path arms with no delay at
    // all — mouseReleaseEvent() calls scheduleFrequencyRangeSettleUpdate() and
    // finishFrequencyRangeSettleUpdate() back to back — so without this hold
    // the next frame (~33 ms away, still encoded at the pre-zoom bandwidth)
    // would be accepted as the first post-settle frame and disarm the gate.
    m_dssZoomFloorSyncNotBeforeMs =
        QDateTime::currentMSecsSinceEpoch() + kFrequencyRangeSettleMs;

    // Keep the old anchor visible through the gesture, then discard only the
    // smoothed measurements. The first real post-settle FFT frame replaces
    // them; reprojected preview bins must never become the new scale anchor.
    m_measuredNoiseFloorDbm = -1000.0f;
    resetNoiseFloorBaseline();
    armNoiseFloorFastLock(5, 1);
}

void SpectrumWidget::syncDssRangeFromFreshZoomFrame(const QVector<float>& bins)
{
    static constexpr int kMaxRangeAdjustmentAttempts = 4;
    const bool flex3dActive =
        m_spectrumRenderMode == SpectrumRenderMode::Mode3D
        && !m_kiwiSdrWaterfallActive;
    if (!flex3dActive) {
        m_dssZoomFloorSync.clear();
        return;
    }
    if (!m_dssZoomFloorSync.waitingForFreshFrame()
        || m_transmitting || m_pendingDbmRangeEcho || bins.isEmpty()) {
        return;
    }

    // Reject untrusted frames without consuming the arm: bandwidth switch in
    // progress; AGC recovering from TX (#2117); y_pixels change settling; a
    // dBm-range rebase serving reprojected preview bins; operator dragging scale.
    DssZoomFloorFrameGuards guards;
    guards.nowMs = QDateTime::currentMSecsSinceEpoch();
    guards.notBeforeMs = m_dssZoomFloorSyncNotBeforeMs;
    guards.txEndMs = m_txEndMs;
    guards.postTxSettleMs = kPostTxAgcSettleMs;
    guards.scaleSettling = flexDssFftScaleSettling();
    guards.rebaseActive = m_dbmReleaseRebaseUntilMs > 0;
    guards.draggingDbmScale = isDraggingDbmScale();
    if (!dssZoomFloorFrameTrusted(guards)) {
        return;
    }

    const float frameFloorDbm = estimateNoiseFloorDbm(bins);
    if (!std::isfinite(frameFloorDbm) || frameFloorDbm <= -500.0f) {
        return;
    }

    const FftFloorClipStats clipStats = fftFloorClipStats(bins);
    const bool floorLooksClipped =
        dssFrameFloorLooksClipped(
            clipStats.finiteBins,
            clipStats.minValueBins,
            clipStats.longestMinRunBins);

    const DbmRangeTransition::Range oldRange{
        m_refLevel - m_dynamicRange, m_refLevel};
    DbmRangeTransition::Range requestedRange;
    m_dssFloorAnchorValid = true;
    if (!floorLooksClipped) {
        m_dssFloorAnchorDbm = frameFloorDbm;
        requestedRange = DbmRangeTransition::manualRequestRange(
            oldRange.minDbm, oldRange.maxDbm, true,
            peekDssFloorDbm(), m_dynamicRange);
    }
    m_measuredNoiseFloorDbm = frameFloorDbm;
    if (floorLooksClipped) {
        // Move only the radio encoder. Moving m_refLevel here makes the whole
        // 3D surface visibly step down and then back up while auto-floor
        // converges on an estimate that the clipped frame cannot provide.
        if (m_dssZoomFloorSync.beginAdjustment(
                kMaxRangeAdjustmentAttempts)) {
            m_dssZoomFloorSyncNotBeforeMs =
                guards.nowMs + kFrequencyRangeSettleMs;
            requestFlexRadioHeadroom(guards.nowMs);
            return;
        }
        m_dssZoomFloorSync.consumeFreshFrame(true);
        return;
    }
    const bool rangeValid =
        clampDbmRange(requestedRange.minDbm, requestedRange.maxDbm);
    const bool rangeNeedsAdjustment = rangeValid
        && DbmRangeTransition::materiallyDifferent(
            oldRange, requestedRange,
            kDbmReleasePreviewChangeThresholdDb);
    if (rangeNeedsAdjustment
        && m_dssZoomFloorSync.beginAdjustment(
            kMaxRangeAdjustmentAttempts)) {
        // The first post-zoom frame can itself be clipped against the old
        // radio aperture. Move the radio/decoder range, then leave the gate
        // armed until a later frame proves the new encoding. This may take a
        // few bounded 6 dB steps when most bins were pinned to the old floor.
        m_dssZoomFloorSyncNotBeforeMs =
            guards.nowMs + kFrequencyRangeSettleMs;
        beginDbmRangeTransition(
            oldRange.minDbm, oldRange.maxDbm,
            requestedRange.minDbm, requestedRange.maxDbm);
        m_refLevel = requestedRange.maxDbm;
        m_dynamicRange = requestedRange.maxDbm - requestedRange.minDbm;
        refreshNoiseFloorTarget();
        markDbmScaleDirty("dssZoomFloor");
        m_emittingDssZoomFloorDbmRange = true;
        emit dbmRangeChangeRequested(
            requestedRange.minDbm, requestedRange.maxDbm);
        m_emittingDssZoomFloorDbmRange = false;
        return;
    }

    if (!m_dssZoomFloorSync.consumeFreshFrame(
            rangeValid && (!floorLooksClipped
                           || m_dssZoomFloorSync.adjustmentAttempts()
                               >= kMaxRangeAdjustmentAttempts))) {
        return;
    }
    if (!rangeNeedsAdjustment) {
        markDbmScaleDirty("dssZoomFloor");
        return;
    }
}

void SpectrumWidget::resetNoiseFloorBaseline()
{
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    m_noiseFloorBaselineDbm = -1000.0f;
    m_noiseFloorBaselineValid = false;
    m_noiseFloorTargetValid = false;
    m_noiseFloorLastSampleMs = 0;
    m_noiseFloorLastMotionMs = nowMs - 100;
    m_noiseFloorLastCommandMs = 0;
    m_noiseFloorLastCommandRef = m_refLevel;
    if (!m_noiseFloorReacquisition.active()) {
        m_noiseFloorScaleSettlingUntilMs = 0;
    }
    m_noiseFloorCandidateValid = false;
    m_noiseFloorCandidateDbm = -1000.0f;
    m_noiseFloorCandidateStartMs = 0;
    m_noiseFloorCandidateFrames = 0;
    m_noiseFloorFreshFrameCount = m_noiseFloorEnable ? 5 : 0;
    m_noiseFloorFastLockFrames = 0;
    m_pendingDbmRangeEcho = false;
    m_pendingDbmRangeEchoFromAutoFloor = false;
    m_pendingDbmRangeEchoStartMs = 0;
}

void SpectrumWidget::refreshNoiseFloorTarget(bool captureCurrentScale, bool persistCapture)
{
    if (captureCurrentScale) {
        captureNoiseFloorTargetFromCurrentScale(true, persistCapture);
    }

    if (m_noiseFloorEnable) {
        m_noiseFloorTargetFrac = std::clamp(m_noiseFloorPosition / 100.0f, 0.02f, 0.98f);
        m_noiseFloorTargetValid = true;
        if (m_noiseFloorLastMotionMs <= 0) {
            m_noiseFloorLastMotionMs = QDateTime::currentMSecsSinceEpoch() - 100;
        }
        m_noiseFloorLastCommandMs = 0;
        m_noiseFloorLastCommandRef = m_refLevel;
    } else {
        m_noiseFloorTargetValid = false;
    }
}

bool SpectrumWidget::captureNoiseFloorTargetFromCurrentScale(bool notify, bool persist)
{
    if (m_dynamicRange <= 0.0f) {
        qDebug() << "SpectrumWidget: noise-floor capture skipped — "
                    "dynamic range not yet valid";
        return false;
    }

    float baselineDbm = -1000.0f;
    const QVector<float>& baselineBins = noiseFloorAutoLevelBins();
    if (!baselineBins.isEmpty()) {
        baselineDbm = estimateNoiseFloorDbm(baselineBins);
    }
    if (baselineDbm <= -500.0f && m_noiseFloorBaselineValid) {
        baselineDbm = m_noiseFloorBaselineDbm;
    }
    if (baselineDbm <= -500.0f && m_measuredNoiseFloorDbm > -500.0f) {
        baselineDbm = m_measuredNoiseFloorDbm;
    }
    if (baselineDbm <= -500.0f) {
        qDebug() << "SpectrumWidget: noise-floor capture skipped — "
                    "no baseline (bins empty, cached invalid, measured invalid)";
        return false;
    }

    const float targetFrac = std::clamp((m_refLevel - baselineDbm) / m_dynamicRange,
                                        0.02f,
                                        0.98f);
    const int newPosition = std::clamp(
        static_cast<int>(std::lround(targetFrac * 100.0f)),
        1,
        99);

    m_noiseFloorTargetFrac = targetFrac;
    setNoiseFloorPositionForSource(m_kiwiSdrWaterfallActive, newPosition, persist);
    if (notify) {
        emit noiseFloorPositionResolved(newPosition);
    }
    return true;
}

bool SpectrumWidget::updateNoiseFloorBaseline(const QVector<float>& bins, bool forceBaseline)
{
    if (!m_noiseFloorEnable || m_transmitting || bins.isEmpty()) return false;

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (m_pendingDbmRangeEcho
        && m_pendingDbmRangeEchoStartMs > 0
        && nowMs - m_pendingDbmRangeEchoStartMs > kDbmRangeHandshakeTimeoutMs) {
        m_pendingDbmRangeEcho = false;
        m_pendingDbmRangeEchoFromAutoFloor = false;
        m_pendingDbmRangeEchoStartMs = 0;
    }
    if (noiseFloorAutoAdjustHeld(nowMs)) {
        if (m_pendingDbmRangeEchoFromAutoFloor) {
            m_pendingDbmRangeEcho = false;
            m_pendingDbmRangeEchoFromAutoFloor = false;
            m_pendingDbmRangeEchoStartMs = 0;
        }
        return false;
    }
    if (m_pendingDbmRangeEcho) {
        if (m_pendingDbmRangeEchoFromAutoFloor
            && m_noiseFloorBaselineValid
            && m_noiseFloorTargetValid
            && !isDraggingDbmScale()) {
            applyNoiseFloorAutoAdjust(nowMs);
        }
        return false;
    }

    // A clipped encoder floor cannot supply a physical noise-floor baseline,
    // so wait for the recovery request to land. Where no recovery can come
    // (Auto Floor off, a pan another client owns, the floor at its limit),
    // acquire anyway rather than stall auto floor for the session.
    if (flexFloorClipAwaitsRecovery()) {
        return false;
    }

    const bool fastLockFrame = forceBaseline && m_noiseFloorFastLockFrames > 0;
    if (m_noiseFloorScaleSettlingUntilMs > nowMs
        && (!fastLockFrame || m_noiseFloorReacquisition.active())) {
        return false;
    }
    if (m_noiseFloorScaleSettlingUntilMs > 0) {
        m_noiseFloorScaleSettlingUntilMs = 0;
        m_noiseFloorCandidateValid = false;
        m_noiseFloorCandidateFrames = 0;
    }

    const float frameFloor = estimateNoiseFloorDbm(bins);
    if (frameFloor <= -500.0f || m_dynamicRange <= 0.0f) return false;

    if (m_noiseFloorReacquisition.active()) {
        if (!m_noiseFloorReacquisition.observe(frameFloor, nowMs)) {
            return false;
        }
        // Acquire once from the settled fresh sequence, then restore the
        // ordinary transient rejection instead of forcing each subsequent FFT.
        forceBaseline = true;
        m_noiseFloorFreshFrameCount = 0;
    }

    if (!m_noiseFloorBaselineValid || m_noiseFloorLastSampleMs <= 0 || forceBaseline) {
        // Cold-acquire: force the baseline to this frame's reading.
        m_noiseFloorBaselineDbm = frameFloor;
        m_noiseFloorBaselineValid = true;
        m_noiseFloorLastSampleMs = nowMs;
        m_noiseFloorCandidateValid = false;
        m_noiseFloorCandidateFrames = 0;
    } else {
        // Asymmetric smoothing with candidate-state transient rejection.
        // Large upward shifts must persist 16 frames / 1.2 s before
        // being adopted (defeats lightning crashes); downward shifts
        // adopt in 2 frames / 70 ms.
        const float baselineDelta = frameFloor - m_noiseFloorBaselineDbm;
        const float baselineDeltaAbs = std::abs(baselineDelta);
        constexpr float kTransientShiftDb = 4.0f;
        if (baselineDeltaAbs > kTransientShiftDb) {
            const bool sameCandidate =
                m_noiseFloorCandidateValid
                && ((frameFloor - m_noiseFloorCandidateDbm) * baselineDelta >= 0.0f
                    || std::abs(frameFloor - m_noiseFloorCandidateDbm) < kTransientShiftDb);
            if (!sameCandidate) {
                m_noiseFloorCandidateValid = true;
                m_noiseFloorCandidateDbm = frameFloor;
                m_noiseFloorCandidateStartMs = nowMs;
                m_noiseFloorCandidateFrames = 1;
                m_noiseFloorLastSampleMs = nowMs;
                return false;
            }
            m_noiseFloorCandidateDbm =
                0.65f * m_noiseFloorCandidateDbm + 0.35f * frameFloor;
            ++m_noiseFloorCandidateFrames;

            const qint64 candidateAgeMs = nowMs - m_noiseFloorCandidateStartMs;
            const bool upward = baselineDelta > 0.0f;
            const int requiredFrames = upward ? 16 : 2;
            const qint64 requiredAgeMs = upward ? 1200 : 70;
            const bool keepWaiting = upward
                ? (m_noiseFloorCandidateFrames < requiredFrames
                   || candidateAgeMs < requiredAgeMs)
                : (m_noiseFloorCandidateFrames < requiredFrames
                   && candidateAgeMs < requiredAgeMs);
            if (keepWaiting) {
                m_noiseFloorLastSampleMs = nowMs;
                return false;
            }
        } else {
            m_noiseFloorCandidateValid = false;
            m_noiseFloorCandidateFrames = 0;
        }

        const float elapsedSec = std::clamp(
            static_cast<float>(nowMs - m_noiseFloorLastSampleMs) / 1000.0f,
            0.001f, 1.0f);
        float tauSec = 2.5f;
        if (baselineDeltaAbs > 20.0f)      tauSec = 0.08f;
        else if (baselineDeltaAbs > 10.0f) tauSec = 0.15f;
        else if (baselineDeltaAbs > 5.0f)  tauSec = 0.35f;
        else if (baselineDeltaAbs < 0.60f) tauSec = 8.0f;
        if (baselineDelta < -1.0f)       tauSec = std::min(tauSec, 0.12f);
        else if (baselineDelta > 1.0f)   tauSec = std::max(tauSec, 1.2f);

        const float alpha = 1.0f - std::exp(-elapsedSec / tauSec);
        m_noiseFloorBaselineDbm =
            (1.0f - alpha) * m_noiseFloorBaselineDbm + alpha * frameFloor;
        m_noiseFloorLastSampleMs = nowMs;
        if (baselineDeltaAbs > kTransientShiftDb) {
            m_noiseFloorCandidateValid = false;
            m_noiseFloorCandidateFrames = 0;
        }
    }

    if (!m_noiseFloorTargetValid) {
        refreshNoiseFloorTarget();
        if (!m_noiseFloorTargetValid) return true;
    }

    if (isDraggingDbmScale() || m_pendingDbmRangeEcho) return true;

    applyNoiseFloorAutoAdjust(nowMs);
    return true;
}

void SpectrumWidget::recordRenderedTrace(float floorDbm)
{
    if (m_kiwiSdrWaterfallActive) {
        return;
    }
    m_renderedFftFrameSequence = m_fftFrameSequence;
    m_renderedEncoderRangeGeneration = m_encoderRangeGeneration;
    m_renderedTraceMs = QDateTime::currentMSecsSinceEpoch();
    m_renderedRefLevelDbm = m_refLevel;
    m_renderedDynamicRangeDb = m_dynamicRange;
    m_renderedFloorDbm = floorDbm;
}

void SpectrumWidget::applyNoiseFloorAutoAdjust(qint64 nowMs)
{
    // The loop terminates only on a real radio echo or on bins that stay put while
    // m_refLevel moves (absolute, host-computed bins); with neither, the local
    // m_refLevel ratchets forever (~24 dB/s seen on an IC-9700). Echo-free radios
    // with absolute bins (HL2, ANAN: sendCmd drops the range at hasCommandPlane())
    // settle via the second condition.
    if (!noiseFloorAutoAdjustAllowed(m_radioOwnsDbmScale, m_panBinsAbsolute)) {
        return;
    }
    if (noiseFloorAutoAdjustHeld(nowMs)) {
        return;
    }
    if (m_noiseFloorReacquisition.active()) {
        return;
    }
    if (requestFlexRadioHeadroom(nowMs)) {
        return;
    }

    // Pan: keep span fixed, slide refLevel so the smoothed baseline
    // sits at the user-chosen fraction.  (The earlier zoom-based
    // approach changed span every time the floor moved, which made
    // signal heights jump visually.)
    const float desiredRef = m_noiseFloorBaselineDbm
        + m_noiseFloorTargetFrac * m_dynamicRange;
    const float clampedRef = std::max(desiredRef, kMinDisplayDbm + m_dynamicRange);
    if (std::abs(clampedRef - m_refLevel) < 0.45f) {
        if (m_noiseFloorFastLockFrames > 0) {
            --m_noiseFloorFastLockFrames;
        }
        return;
    }

    if (m_noiseFloorFastLockFrames > 0) {
        --m_noiseFloorFastLockFrames;
        m_noiseFloorLastMotionMs = nowMs;
        m_refLevel = clampedRef;
        markDbmScaleDirty("noiseFloor");
        sendNoiseFloorRangeCommand(nowMs, true);
        return;
    }

    moveRefLevelToward(clampedRef, nowMs);
}

bool SpectrumWidget::noiseFloorAutoAdjustHeld(qint64 nowMs)
{
    if (m_noiseFloorAutoAdjustHoldUntilMs > nowMs) {
        return true;
    }
    if (m_noiseFloorAutoAdjustHoldUntilMs > 0) {
        m_noiseFloorAutoAdjustHoldUntilMs = 0;
        resetNoiseFloorBaseline();
        armNoiseFloorFastLock(8, 1);
        return true;
    }
    return false;
}

void SpectrumWidget::armNoiseFloorFastLock(int freshFrames, int snapFrames)
{
    if (!m_noiseFloorEnable) {
        return;
    }

    m_noiseFloorFreshFrameCount = std::max(m_noiseFloorFreshFrameCount, freshFrames);
    m_noiseFloorFastLockFrames = std::max(m_noiseFloorFastLockFrames, snapFrames);
}

void SpectrumWidget::moveRefLevelToward(float targetRef, qint64 nowMs)
{
    if (m_noiseFloorLastMotionMs <= 0) m_noiseFloorLastMotionMs = nowMs;

    const float delta = targetRef - m_refLevel;
    const float deltaAbs = std::abs(delta);
    if (deltaAbs < 0.45f) {
        m_refLevel = targetRef;
        sendNoiseFloorRangeCommand(nowMs, true);
        return;
    }

    const float elapsedSec = std::clamp(
        static_cast<float>(nowMs - m_noiseFloorLastMotionMs) / 1000.0f,
        0.001f, 0.1f);
    m_noiseFloorLastMotionMs = nowMs;

    float tauSec = 0.24f;
    if (deltaAbs > 30.0f)      tauSec = 0.12f;
    else if (deltaAbs > 15.0f) tauSec = 0.16f;
    if (delta < 0.0f) {
        tauSec = 0.10f;
        if (deltaAbs > 30.0f)      tauSec = 0.06f;
        else if (deltaAbs > 15.0f) tauSec = 0.08f;
    }

    const float alpha = 1.0f - std::exp(-elapsedSec / tauSec);
    m_refLevel += delta * alpha;
    if (std::abs(targetRef - m_refLevel) < 0.12f) m_refLevel = targetRef;

    markDbmScaleDirty("noiseFloor");
    sendNoiseFloorRangeCommand(nowMs, m_refLevel == targetRef);
}

void SpectrumWidget::sendNoiseFloorRangeCommand(qint64 nowMs, bool force)
{
    if (!m_noiseFloorEnable || m_dynamicRange <= 0.0f) return;
    if (noiseFloorAutoAdjustHeld(nowMs)) return;

    constexpr qint64 kCommandIntervalMs = 150;
    constexpr float kCommandThresholdDb = 0.75f;
    if (!force) {
        if (m_noiseFloorLastCommandMs > 0
            && nowMs - m_noiseFloorLastCommandMs < kCommandIntervalMs) return;
        if (m_noiseFloorLastCommandRef > -500.0f
            && std::abs(m_refLevel - m_noiseFloorLastCommandRef) < kCommandThresholdDb) return;
    } else if (m_noiseFloorLastCommandRef > -500.0f
               && std::abs(m_refLevel - m_noiseFloorLastCommandRef) < 0.05f) {
        return;
    }

    m_noiseFloorLastCommandMs = nowMs;
    m_noiseFloorLastCommandRef = m_refLevel;
    m_pendingDbmRangeEcho = true;
    m_pendingDbmRangeEchoFromAutoFloor = true;
    m_pendingDbmRangeEchoStartMs = nowMs;
    m_pendingMinDbm = m_refLevel - m_dynamicRange;
    m_pendingMaxDbm = m_refLevel;
    emit dbmRangeChangeRequested(m_refLevel - m_dynamicRange, m_refLevel);
}

void SpectrumWidget::setShowTuneGuides(bool on) {
    const bool changed = (m_showTuneGuides != on);
    m_showTuneGuides = on;
    if (!on) {
        m_tuneGuideVisible = false;
        m_tuneGuideTimer->stop();
    }
    auto& s = AppSettings::instance();
    s.setValue("ShowTuneGuides", on ? "True" : "False");
    s.save();
    if (changed) {
        markStaticOverlayDirty("tuneGuide");
    }

    // Turning the guides off has to tear down each sibling's in-flight guide
    // too, not just clear the flag -- otherwise a pan mid-timeout keeps a
    // visible guide and a live timer after the operator switched them off.
    propagateGlobalDisplayToggle(&SpectrumWidget::m_showTuneGuides, on,
                                 "showTuneGuidesSibling",
                                 [on](SpectrumWidget* sw) {
                                     if (!on) {
                                         sw->m_tuneGuideVisible = false;
                                         sw->m_tuneGuideTimer->stop();
                                     }
                                 });
}
// Push a global pan-display toggle onto every other open panadapter. Walks
// topLevelWidgets(), not window()->findChildren(), so popped-out pans are
// reached. `onApplied` runs on each sibling that changed, between the flag
// write and the repaint, for toggles that own more than a flag.
void SpectrumWidget::propagateGlobalDisplayToggle(
    bool SpectrumWidget::*flag,
    bool on,
    const char* cause,
    const std::function<void(SpectrumWidget*)>& onApplied)
{
    const auto applyToSibling = [&](SpectrumWidget* sw) {
        if (!sw || sw == this || sw->*flag == on) {
            return;
        }
        sw->*flag = on;
        if (onApplied) {
            onApplied(sw);
        }
        sw->markOverlayDirty(cause);
    };
    for (QWidget* top : QApplication::topLevelWidgets()) {
        applyToSibling(qobject_cast<SpectrumWidget*>(top));
        const auto pans = top->findChildren<SpectrumWidget*>();
        for (SpectrumWidget* sw : pans) {
            applyToSibling(sw);
        }
    }
}

// Shared body for setSpotMarkersOnPan() and loadSpotMarkersOnPan(). Returns
// true when the value changed and the caller should proceed with its own
// post-step (emit or nothing). (#5711)
bool SpectrumWidget::applySpotMarkersOnPan(bool on)
{
    if (m_spotMarkersOnPan == on)
        return false;
    m_spotMarkersOnPan = on;
    if (!on) {
        // Clear all hover/hit state. The queued tooltip refresh at the bottom
        // of drawSpotMarkers() reads m_spotClickRects and m_hoveredSpotKey
        // regardless of the draw gate, so stale state produces tooltips for
        // labels that are no longer painted.
        m_hoveredSpotKey.clear();
        m_lastTooltipRect = {};
        m_spotClickRects.clear();
        m_spotClusters.clear();
    }
    markFrequencyOverlayDirty("spots");
    return true;
}

void SpectrumWidget::loadSpotMarkersOnPan(bool on)
{
    // wirePanDisplayStatus() restore path: applies all side effects but no
    // signal, so no redundant write is scheduled for the value just read. (#5711)
    applySpotMarkersOnPan(on);
}

void SpectrumWidget::setSpotMarkersOnPan(bool on)
{
    // Per-pan, NOT propagated to siblings — a multi-band setup where spot
    // labels are useful on one pan and distracting on another is the expected
    // case. Persisted via ClientDisplaySettings through MainWindow (#5711).
    if (applySpotMarkersOnPan(on))
        emit spotMarkersOnPanChanged(on);
}

void SpectrumWidget::setShowWsjtxFreq(bool on) {
    // Deliberately per-pan, NOT propagated to siblings (unlike
    // setShowTuneGuides/setExtendedFrequencyLine above) — see the header
    // comment. Persisted via the WsjtxOverlay config object (WsjtxOverlayConfig.h),
    // keyed by pan index.
    m_showWsjtxFreq = on;
    wsjtxOverlaySetShowFreq(m_panIndex, on);  // Principle V: writes to owned config object
    if (on)
        emit wsjtxListenerNeeded();  // Start listener mid-session if not running (#4526)
    markFrequencyOverlayDirty("wsjtx");
}

void SpectrumWidget::setExtendedFrequencyLine(bool on) {
    m_extendedFrequencyLine = on;
    auto& s = AppSettings::instance();
    s.setValue("ExtendedFrequencyLine", on ? "True" : "False");
    s.save();
    markFrequencyOverlayDirty("extendedFrequencyLine");
    propagateGlobalDisplayToggle(&SpectrumWidget::m_extendedFrequencyLine, on,
                                 "extendedFrequencyLineSibling");
}

void SpectrumWidget::setExtendedPassband(bool on) {
    m_extendedPassband = on;
    DisplaySettings::setExtendedPassband(on);
    markFrequencyOverlayDirty("extendedPassband");
    propagateGlobalDisplayToggle(&SpectrumWidget::m_extendedPassband, on,
                                 "extendedPassbandSibling");
}

void SpectrumWidget::setExtendedTnf(bool on) {
    if (m_extendedTnf == on) {
        return;
    }
    m_extendedTnf = on;
    DisplaySettings::setExtendedTnf(on);
    markFrequencyOverlayDirty("extendedTnf");
    propagateGlobalDisplayToggle(&SpectrumWidget::m_extendedTnf, on,
                                 "extendedTnfSibling");
}

void SpectrumWidget::setThreeDSliceDepth(bool on)
{
    if (m_threeDSliceDepth == on) {
        return;
    }
    m_threeDSliceDepth = on;
    DisplaySettings::setThreeDSliceDepth(on);
    markOverlayDirty("threeDSliceDepth");

    propagateGlobalDisplayToggle(&SpectrumWidget::m_threeDSliceDepth, on,
                                 "threeDSliceDepthSibling");
}

void SpectrumWidget::setFftLineWidth(float w) {
    m_fftLineWidth = std::clamp(w, 0.0f, 5.0f);
    auto& s = AppSettings::instance();
    s.setValue(settingsKey("DisplayFftLineWidth"), QString::number(m_fftLineWidth, 'f', 1));
    s.save();
    update();
}
void SpectrumWidget::setFftSmoothing(int halfWidthPx) {
    const int clamped = std::clamp(halfWidthPx, 0, AetherSDR::kFftSmoothingMaxHalfWidthPx);
    if (clamped == m_fftSmoothing) {
        return;
    }
    m_fftSmoothing = clamped;
    saveFftTraceShaping();
    update();
}
void SpectrumWidget::setFftDecombHz(int hz) {
    const int clamped = std::clamp(hz, 0, AetherSDR::kFftDecombMaxHz);
    if (clamped == m_fftDecombHz) {
        return;
    }
    m_fftDecombHz = clamped;
    saveFftTraceShaping();
    update();
}
void SpectrumWidget::setFftFillAlpha(float a) {
    m_fftFillAlpha = std::clamp(a, 0.0f, 1.0f);
    auto& s = AppSettings::instance();
    s.setValue(settingsKey("DisplayFftFillAlpha"), QString::number(m_fftFillAlpha, 'f', 2));
    s.save();
    update();
}
void SpectrumWidget::setFftFillColor(const QColor& c) {
    m_fftFillColor = c;
    auto& s = AppSettings::instance();
    s.setValue(settingsKey("DisplayFftFillColor"), c.name());
    s.save();
    update();
}
void SpectrumWidget::setFftLineColor(const QColor& c) {
    m_fftLineColor = c;
    auto& s = AppSettings::instance();
    s.setValue(settingsKey("DisplayFftLineColor"), c.name());
    s.save();
    update();
}
void SpectrumWidget::setWfColorGain(int gain) {
    int clamped = std::clamp(gain, 0, 100);
    if (clamped != m_wfColorGain) {
        m_wfColorGain = clamped;
        auto& s = AppSettings::instance();
        s.setValue(settingsKey("DisplayWfColorGain"), QString::number(m_wfColorGain));
        s.save();
        refreshWaterfallValueLevels();
    }
    update();
}
void SpectrumWidget::setWfBlackLevel(int level) {
    int clamped = std::clamp(level, 0, 100);
    if (clamped != m_wfBlackLevel) {
        m_wfBlackLevel = clamped;
        auto& s = AppSettings::instance();
        s.setValue(settingsKey("DisplayWfBlackLevel"), QString::number(m_wfBlackLevel));
        s.save();
        refreshWaterfallValueLevels();
    }
    update();
}
void SpectrumWidget::setWfAutoBlack(bool on) {
    m_wfAutoBlack = on;
    auto& s = AppSettings::instance();
    s.setValue(settingsKey("DisplayWfAutoBlack"), on ? "True" : "False");
    s.save();
    refreshWaterfallValueLevels();
    update();
}
void SpectrumWidget::setWfAutoBlackOffset(int level) {
    int clamped = std::clamp(level, 0, 100);
    if (clamped != m_wfAutoBlackOffset) {
        m_wfAutoBlackOffset = clamped;
        auto& s = AppSettings::instance();
        s.setValue(settingsKey("DisplayWfAutoBlackOffset"), QString::number(m_wfAutoBlackOffset));
        s.save();
        refreshWaterfallValueLevels();
    }
    update();
}
void SpectrumWidget::setRadioAutoBlackLevel(quint32 rawLevel) {
    const float v = static_cast<float>(rawLevel);
    if (v == m_radioAutoBlackRaw) return;
    m_radioAutoBlackRaw = v;
    update();
}
void SpectrumWidget::setRadioSideAutoBlackAvailable(bool available) {
    if (available == m_radioSideAutoBlackAvailable) {
        return;
    }
    m_radioSideAutoBlackAvailable = available;
    // No AppSettings write here, and that is load-bearing rather than an
    // oversight. This is a fact about the radio currently attached, not a choice
    // the operator made; persisting it would let one session on an HL2 delete a
    // Flex user's HW preference for good. Intent stays put and the mask decides
    // what runs. (#4606)
    if (!available) {
        // A radio-supplied level cannot arrive on this backend, and a stale one
        // from the previous radio must not keep driving the floor.
        m_radioAutoBlackRaw = 0.0f;
    }
    refreshWaterfallValueLevels();
    update();
}

void SpectrumWidget::setWfAutoBlackRadioSide(bool radioSide) {
    if (radioSide == m_wfAutoBlackRadioSide) {
        return;
    }
    m_wfAutoBlackRadioSide = radioSide;
    auto& s = AppSettings::instance();
    s.setValue(settingsKey("DisplayWfAutoBlackRadioSide"), radioSide ? "True" : "False");
    s.save();
    refreshWaterfallValueLevels();
    // Drop any stale radio level when switching back to client-side so the
    // client estimate takes over immediately; a fresh tile repopulates it.
    if (!radioSide) {
        m_radioAutoBlackRaw = 0.0f;
    }
    update();
}
void SpectrumWidget::setWfRateShapedLocally(bool shapedLocally) {
    if (m_wfRateShapedLocally == shapedLocally) {
        return;
    }
    m_wfRateShapedLocally = shapedLocally;
    // The cached per-rate measurements were taken under the other law and are
    // now claims about a cadence this pan no longer produces. Re-seed from the
    // law that applies and let measurement rebuild the cache.
    m_wfMeasuredMsPerRowByLineDuration.clear();
    m_wfMeasuredSampleCountByLineDuration.clear();
    m_wfHasMeasuredMsPerRow = false;
    resetWfTimeScale();
    markStaticOverlayDirty("wfRateShaped");
}

void SpectrumWidget::setWfLineDuration(int ms) {
    const int clamped = std::clamp(ms, kWaterfallRateMin, kWaterfallRateMax);
    if (m_wfLineDuration == clamped) {
        if (m_overlayMenu) {
            m_overlayMenu->syncWfLineDuration(m_wfLineDuration);
        }
        return;
    }

    m_wfLineDuration = clamped;
    stopWaterfallScrollAnimation();
    PerfTelemetry::instance().setWaterfallRate(m_wfLineDuration);
    if (m_overlayMenu) {
        m_overlayMenu->syncWfLineDuration(m_wfLineDuration);
    }
    // Re-calibrate the time scale for the new rate
    resetWfTimeScale();
    markStaticOverlayDirty("wfLineDuration");
}

void SpectrumWidget::setSquelchLine(bool visible, int level)
{
    const int clampedLevel = std::clamp(level, 0, 100);
    // The timer changes only what is drawn. Periodic capability refreshes
    // repeat the same request and must not restart a hidden manual line.
    if (m_flexSquelchLineRequested == visible
        && (!visible || m_flexSquelchLevel == clampedLevel)) {
        return;
    }
    m_flexSquelchLineRequested = visible;
    m_flexSquelchLineVisible = visible;
    m_flexSquelchLevel = clampedLevel;
    markStaticOverlayDirty("squelch");
    // Manual SQL: 3 s auto-hide; each slider adjustment restarts the timer.
    // Auto SQL: line stays pinned to the tracked floor level — no timer.
    if (m_squelchLineHideTimer) {
        if (visible && !(m_autoSquelchEnabled && m_autoSquelchFloorVisible)
            && !m_kiwiSdrWaterfallActive) {
            m_squelchLineHideTimer->start();
        } else if (!m_kiwiSdrWaterfallActive) {
            m_squelchLineHideTimer->stop();
        }
    }
}

void SpectrumWidget::setKiwiSdrSquelchMeterDbm(float dbm, bool squelched)
{
    if (!std::isfinite(dbm)) {
        return;
    }

    const float clamped = std::clamp(dbm, -127.0f, 3.4f);
    constexpr int kServerRssiMedianSamples = 65;
    const bool shouldSample =
        m_kiwiSdrSquelchMeterSamples.size() < kServerRssiMedianSamples
        || squelched
        || !m_kiwiSdrSquelchLineVisible
        || m_kiwiSdrSquelchLineFloorRelative;
    if (shouldSample) {
        m_kiwiSdrSquelchMeterSamples.append(clamped);
        while (m_kiwiSdrSquelchMeterSamples.size()
               > kServerRssiMedianSamples) {
            m_kiwiSdrSquelchMeterSamples.removeFirst();
        }
    }

    if (m_kiwiSdrSquelchMeterSamples.isEmpty()) {
        return;
    }

    QVector<float> sorted = m_kiwiSdrSquelchMeterSamples;
    const int middle = sorted.size() / 2;
    std::nth_element(sorted.begin(), sorted.begin() + middle, sorted.end());
    const float floorDbm = sorted[middle];
    m_kiwiSdrSquelchMeterFloorValid = true;
    if (m_kiwiSdrSquelchLiveFloorDbm <= -500.0f) {
        m_kiwiSdrSquelchLiveFloorDbm = floorDbm;
    } else {
        const float delta = floorDbm - m_kiwiSdrSquelchLiveFloorDbm;
        if (std::abs(delta) >= 0.10f) {
            const float alpha = delta > 0.0f ? 0.06f : 0.18f;
            m_kiwiSdrSquelchLiveFloorDbm =
                (1.0f - alpha) * m_kiwiSdrSquelchLiveFloorDbm
                + alpha * floorDbm;
        }
    }

    if (!m_kiwiSdrSquelchLineVisible) {
        return;
    }
    if (m_kiwiSdrSquelchLineFloorRelative) {
        markStaticOverlayDirty("kiwiSquelch");
    } else if (!m_kiwiSdrSquelchPinnedThresholdValid
               || !m_kiwiSdrSquelchPinnedDisplayNormValid) {
        pinKiwiSdrManualSquelchLine();
        markStaticOverlayDirty("kiwiSquelch");
    }
}

void SpectrumWidget::setKiwiSdrSquelchLine(bool visible, int marginDb,
                                           bool floorRelative)
{
    const bool wasVisible = m_kiwiSdrSquelchLineVisible;
    const int previousLevel = m_kiwiSdrSquelchLevel;
    const bool wasFloorRelative = m_kiwiSdrSquelchLineFloorRelative;
    const bool wasFlexVisible = m_flexSquelchLineVisible;
    const int clampedLevel = std::clamp(
        marginDb, KiwiSdrProtocol::kSquelchServerMinMarginDb,
        KiwiSdrProtocol::kSquelchServerMaxMarginDb);
    m_kiwiSdrSquelchLevel = clampedLevel;
    m_kiwiSdrSquelchLineVisible =
        visible && m_kiwiSdrSquelchLevel != KiwiSdrProtocol::kSquelchOffLevel;
    m_kiwiSdrSquelchLineFloorRelative = floorRelative;
    const bool shouldPin =
        m_kiwiSdrSquelchLineVisible
        && !floorRelative
        && (!wasVisible || wasFloorRelative || previousLevel != clampedLevel
            || !m_kiwiSdrSquelchPinnedThresholdValid);
    if (shouldPin) {
        pinKiwiSdrManualSquelchLine();
    } else if (!m_kiwiSdrSquelchLineVisible) {
        m_kiwiSdrSquelchPinnedFloorDbm = -999.0f;
        m_kiwiSdrSquelchPinnedFloorValid = false;
        m_kiwiSdrSquelchPinnedThresholdDbm = -999.0f;
        m_kiwiSdrSquelchPinnedThresholdValid = false;
        m_kiwiSdrSquelchPinnedDisplayNorm = -1.0f;
        m_kiwiSdrSquelchPinnedDisplayNormValid = false;
    }
    m_flexSquelchLineRequested = false;
    m_flexSquelchLineVisible = false;
    m_flexSquelchLevel = 0;
    const bool changed = shouldPin
        || wasVisible != m_kiwiSdrSquelchLineVisible
        || previousLevel != m_kiwiSdrSquelchLevel
        || wasFloorRelative != m_kiwiSdrSquelchLineFloorRelative
        || wasFlexVisible;
    if (changed) {
        markStaticOverlayDirty("kiwiSquelch");
    }
    if (m_squelchLineHideTimer) {
        m_squelchLineHideTimer->stop();
    }
}

void SpectrumWidget::clearKiwiSdrSquelchLine()
{
    if (!m_kiwiSdrSquelchLineVisible && m_kiwiSdrSquelchLevel == 0
        && m_sqlNoiseFloorDbm <= -500.0f
        && m_kiwiSdrSquelchLiveFloorDbm <= -500.0f) {
        return;
    }
    m_kiwiSdrSquelchLineVisible = false;
    m_kiwiSdrSquelchLevel = 0;
    m_kiwiSdrSquelchLineFloorRelative = false;
    m_sqlNoiseFloorDbm = -999.0f;
    m_kiwiSdrSquelchLiveFloorDbm = -999.0f;
    m_kiwiSdrSquelchPinnedFloorDbm = -999.0f;
    m_kiwiSdrSquelchPinnedFloorValid = false;
    m_kiwiSdrSquelchPinnedThresholdDbm = -999.0f;
    m_kiwiSdrSquelchPinnedThresholdValid = false;
    m_kiwiSdrSquelchPinnedDisplayNorm = -1.0f;
    m_kiwiSdrSquelchPinnedDisplayNormValid = false;
    m_kiwiSdrSquelchMeterFloorValid = false;
    m_kiwiSdrSquelchMeterSamples.clear();
    markStaticOverlayDirty("kiwiSquelch");
    // A background Auto slice can leave floor data here while the selected
    // slice owns the shared hide timer for its manual threshold.
    if (m_squelchLineHideTimer && !m_flexSquelchLineRequested) {
        m_squelchLineHideTimer->stop();
    }
}

void SpectrumWidget::drawAutoSqlFloor(QPainter& p, const QRect& specRect)
{
    const bool useKiwiFloor =
        m_kiwiSdrWaterfallActive || m_kiwiSdrSquelchLineFloorRelative;
    const float floorDbm = useKiwiFloor
        ? m_kiwiSdrSquelchLiveFloorDbm
        : m_sqlNoiseFloorDbm;
    if (!m_autoSquelchEnabled || !m_autoSquelchFloorVisible || floorDbm <= -500.0f) { return; }
    const float norm = (m_refLevel - floorDbm) / m_dynamicRange;
    const int y = specRect.top()
        + static_cast<int>(std::clamp(norm, 0.0f, 1.0f) * specRect.height());
    p.setPen(QPen(AetherSDR::theme::withAlpha("color.accent.warning", 200), 1, Qt::DashLine));
    p.drawLine(specRect.left(), y, specRect.right(), y);
    QFont f = p.font();
    f.setPointSize(8);
    f.setBold(true);
    p.setFont(f);
    p.setPen(AetherSDR::theme::withAlpha("color.accent.warning", 200));
    const QString lbl = QString("Floor %1 dBm").arg(static_cast<int>(floorDbm));
    p.drawText(specRect.right() - p.fontMetrics().horizontalAdvance(lbl) - 4, y - 2, lbl);
}

void SpectrumWidget::setSquelchScale(std::optional<SquelchLevelScale> scale)
{
    if (m_squelchScale == scale) {
        return;
    }
    m_squelchScale = std::move(scale);
    if (!m_squelchScale) {
        setAutoSquelchEnable(false);
        setSquelchLine(false, 0);
    }
    // A new scale can mean new bin units (dBm vs RTL's dBFS/bin): restart the
    // Auto floor rather than blend one unit into the other.
    m_sqlNoiseFloorDbm = -999.0f;
    m_lastAutoSquelchLevel = -1;
    markStaticOverlayDirty("squelchScale");
}

void SpectrumWidget::drawSquelchLine(QPainter& p, const QRect& specRect)
{
    float squelchDbm = 0.0f;
    float pinnedDisplayNorm = 0.0f;
    bool usePinnedDisplayNorm = false;
    QString label;
    if (m_kiwiSdrSquelchLineVisible) {
        if (m_kiwiSdrSquelchLevel == KiwiSdrProtocol::kSquelchOffLevel) {
            return;
        }
        if (m_kiwiSdrSquelchLineFloorRelative) {
            const float floorDbm = m_kiwiSdrSquelchLiveFloorDbm;
            if (floorDbm <= -500.0f) {
                return;
            }
            squelchDbm = floorDbm + static_cast<float>(m_kiwiSdrSquelchLevel);
        } else {
            if (!m_kiwiSdrSquelchPinnedThresholdValid
                || m_kiwiSdrSquelchPinnedThresholdDbm <= -500.0f) {
                return;
            }
            squelchDbm = m_kiwiSdrSquelchPinnedThresholdDbm;
            if (m_kiwiSdrSquelchPinnedDisplayNormValid) {
                pinnedDisplayNorm = m_kiwiSdrSquelchPinnedDisplayNorm;
                usePinnedDisplayNorm = true;
            }
        }
        label = QStringLiteral("SQL %1%2 dB")
            .arg(m_kiwiSdrSquelchLevel > 0 ? QStringLiteral("+")
                                            : QString())
            .arg(m_kiwiSdrSquelchLevel);
    } else {
        if (!m_flexSquelchLineVisible || m_flexSquelchLevel <= 0 || !m_squelchScale) {
            return;
        }
        squelchDbm = static_cast<float>(m_squelchScale->thresholdDb(m_flexSquelchLevel));
        label = m_squelchScale->unit.isEmpty()
            ? QStringLiteral("SQL %1").arg(m_flexSquelchLevel)
            : QStringLiteral("SQL %1 %2").arg(squelchDbm, 0, 'f', 1).arg(m_squelchScale->unit);
    }

    const float norm = usePinnedDisplayNorm
        ? pinnedDisplayNorm
        : (m_refLevel - squelchDbm) / m_dynamicRange;
    const int y = specRect.top()
        + static_cast<int>(std::clamp(norm, 0.0f, 1.0f) * specRect.height());
    p.setPen(QPen(AetherSDR::theme::withAlpha("color.accent.warning", 220), 1));
    p.drawLine(specRect.left(), y, specRect.right(), y);
    QFont f = p.font();
    f.setPointSize(8);
    f.setBold(true);
    p.setFont(f);
    p.setPen(AetherSDR::theme::withAlpha("color.accent.warning", 220));
    p.drawText(4, y - 2, label);
}

void SpectrumWidget::setAutoSquelchEnable(bool on, bool showFloor)
{
    const bool wasPinned = m_autoSquelchEnabled && m_autoSquelchFloorVisible;
    if (m_flexSquelchLineRequested && wasPinned != (on && showFloor)
        && !m_kiwiSdrWaterfallActive) {
        m_flexSquelchLineVisible = true;
        if (on && showFloor) {
            m_squelchLineHideTimer->stop();
        } else if (on) {
            m_squelchLineHideTimer->start();
        }
        markStaticOverlayDirty("squelch");
    }
    if (m_autoSquelchFloorVisible != showFloor) {
        m_autoSquelchFloorVisible = showFloor;
        markStaticOverlayDirty("autoSql");
    }
    if (m_autoSquelchEnabled == on) {
        return;
    }

    m_autoSquelchEnabled = on;
    if (on) {
        m_sqlNoiseFloorDbm = -999.0f;  // cold-start the floor EWMA on enable
        m_lastAutoSquelchLevel = -1;
    }
    if (!on) {
        m_sqlNoiseFloorDbm = -999.0f;
        setSquelchLine(false, 0);
        markStaticOverlayDirty("autoSql");
    }
    if (on && showFloor && m_squelchLineHideTimer) {
        m_squelchLineHideTimer->stop();
    }
}

void SpectrumWidget::setAutoSqlMarginDb(int dBm)
{
    m_autoSqlMarginDb      = std::clamp(dBm, 5, 20);
    m_lastAutoSquelchLevel = -1;  // force re-emit with new margin
}

void SpectrumWidget::updateAutoSquelchFromBins(const QVector<float>& binsDbm)
{
    if (!m_autoSquelchEnabled || m_transmitting || binsDbm.isEmpty()) {
        return;
    }
    // Another antenna's picture says nothing about what is heard.
    if (!m_shownAntenna.isEmpty()) {
        return;
    }

    if (m_kiwiSdrWaterfallActive || m_kiwiSdrSquelchLineFloorRelative) {
        // Kiwi non-NBFM squelch is server-relative:
        // SET squelch=N opens at median RSSI + N dB. Do not apply the Flex
        // absolute dBm conversion here.
        const int level = m_autoSqlMarginDb;
        if (level != m_lastAutoSquelchLevel) {
            m_lastAutoSquelchLevel = level;
            emit autoSquelchLevelSuggested(level);
        }
        return;
    }

    if (!autoSquelchAvailable(m_squelchScale)) {
        return;
    }
    const auto suggestion = SpectrumSquelchLogic::suggest(
        std::span(binsDbm.constData(), binsDbm.size()), m_sqlNoiseFloorDbm,
        m_squelchScale->offsetDb, m_squelchScale->dbPerStep, m_autoSqlMarginDb);
    if (!suggestion) { return; }
    emit autoSquelchNoiseFloorChanged(m_sqlNoiseFloorDbm);
    const int level = *suggestion;
    const bool levelChanged = (level != m_lastAutoSquelchLevel);
    if (levelChanged) {
        m_lastAutoSquelchLevel = level;
        emit autoSquelchLevelSuggested(level);
    }
    if (m_autoSquelchFloorVisible || (m_flexSquelchLineVisible && levelChanged)) {
        markStaticOverlayDirty("autoSql");
    }
}

void SpectrumWidget::setWfColorScheme(int scheme) {
    auto clamped = static_cast<WfColorScheme>(
        std::clamp(scheme, 0, static_cast<int>(WfColorScheme::Count) - 1));
    if (clamped != m_wfColorScheme) {
        m_wfColorScheme = clamped;
        auto& s = AppSettings::instance();
        s.setValue(settingsKey("DisplayWfColorScheme"), QString::number(static_cast<int>(m_wfColorScheme)));
        s.save();
        recolorWaterfallViewport();
    }
    update();
}

void SpectrumWidget::setDssFloorDepthForSource(bool kiwiSource,
                                               float dB,
                                               bool persist)
{
    const float clampedDepth = std::clamp(dB, 0.0f, 24.0f);
    if (kiwiSource) {
        m_kiwiDssFloorDepth = clampedDepth;
    } else {
        m_flexDssFloorDepth = clampedDepth;
    }

    if (persist) {
        saveDisplaySourceTraceSettings();
    }

    if (kiwiSource != m_kiwiSdrWaterfallActive) {
        return;
    }

    const int previousResolvedDepth = dssFloorDepth();
    const float offsetDb = -clampedDepth;
    if (offsetDb != m_dssFloorOffsetDb) {
        m_dssFloorOffsetDb = offsetDb;
        m_dss.invalidate();   // CPU fallback cache; mesh re-reads each frame
        // In 3D mode the visible dBm markings are anchored to this floor, so the
        // cached overlay must redraw even when the span is stable.
        markDbmScaleDirty("dssFloorDepth");
        const int resolvedDepth = dssFloorDepth();
        if (resolvedDepth != previousResolvedDepth) {
            emit dssFloorDepthResolved(resolvedDepth);
        }
    }
    update();
}

void SpectrumWidget::restoreDssFloorDepthForCurrentSource(bool syncMenu)
{
    const float depth = m_kiwiSdrWaterfallActive
        ? m_kiwiDssFloorDepth
        : m_flexDssFloorDepth;
    const float offsetDb = -depth;
    if (offsetDb != m_dssFloorOffsetDb) {
        m_dssFloorOffsetDb = offsetDb;
        m_dss.invalidate();
        markDbmScaleDirty("dssFloorDepth");
    }
    if (syncMenu) {
        emit dssFloorDepthResolved(
            static_cast<int>(std::lround(depth)));
    }
    update();
}

void SpectrumWidget::setDssFloorDepth(int dB) {
    setDssFloorDepthForSource(m_kiwiSdrWaterfallActive, dB, true);
}

void SpectrumWidget::setDssGain(int pct) {
    pct = std::clamp(pct, 0, 100);
    if (pct != m_dssGain) {
        m_dssGain = pct;
        saveDisplay3DSettings();
#ifdef AETHER_GPU_SPECTRUM
        m_dssLutToken = ~0ull;  // force the GPU palette LUT to re-bake next frame
#endif
        m_dss.invalidate();     // CPU fallback surface re-colours too
    }
    update();
}

void SpectrumWidget::setDssRowSpan(int pct) {
    pct = std::clamp(pct, 0, 100);
    if (pct == m_dssRowSpanPct) {
        return;
    }
    m_dssRowSpanPct = pct;
    saveDisplay3DSettings();
    // Geometry only: the mesh reads it as a uniform and the row store is
    // untouched, so nothing needs re-uploading. The eased approach in
    // renderGpuFrame carries the change over the next few frames.
    update();
}

void SpectrumWidget::setDssTilt(int pct)
{
    pct = std::clamp(pct, DssRenderer::kMinTiltPct, DssRenderer::kMaxTiltPct);
    if (pct == m_dssTiltPct) {
        return;
    }
    m_dssTiltPct = pct;
    saveDisplay3DSettings();
    update();  // geometry only: every 3D path reads it when it draws
}

void SpectrumWidget::setDssHistory(int pct)
{
    pct = DssRenderer::historyPctStep(pct);
    if (pct == m_dssHistoryPct) {
        return;
    }
    m_dssHistoryPct = pct;
    saveDisplay3DSettings();
    update();  // applyDssStyle() resizes the rows and the mesh when it draws
}

void SpectrumWidget::setSpectrumRenderMode(int mode) {
    auto clamped = static_cast<SpectrumRenderMode>(
        std::clamp(mode, 0, static_cast<int>(SpectrumRenderMode::Count) - 1));
    if (clamped != m_spectrumRenderMode) {
        commitFrequencyPreview();
        m_spectrumRenderMode = clamped;
        auto& s = AppSettings::instance();
        s.setValue(settingsKey("DisplaySpectrumRenderMode"),
                   QString::number(static_cast<int>(m_spectrumRenderMode)));
        s.save();
        if (m_spectrumRenderMode == SpectrumRenderMode::Mode3D) {
            // Allocate retained DSS scrollback only while it can be displayed.
            ensureWaterfallHistory();
        } else {
            m_dss.setHistoryCapacityRows(0);
            m_dss.clear();
            auto releaseParkedDss = [](WaterfallStreamState& st) {
                if (!st.dss.isNull()) {
                    st.dss->setHistoryCapacityRows(0);
                    st.dss->clear();
                    st.dss.reset();
                }
            };
            releaseParkedDss(m_nativeWaterfallState);
            releaseParkedDss(m_kiwiWaterfallState);
            for (auto it = m_kiwiProfileWaterfallStates.begin();
                 it != m_kiwiProfileWaterfallStates.end(); ++it) {
                releaseParkedDss(it.value());
            }
            reclaimUnusedLargeHeapPages();
        }
        // Force a full rebuild of the 3DSS surface + its GPU texture, and the
        // overlay (grid/scales differ between modes).
        m_dss.invalidate();
#ifdef AETHER_GPU_SPECTRUM
        m_dssTexNeedsUpload = true;
#endif
        markOverlayDirty("renderMode");
    }
    update();
}

// ── NB Waterfall Blanker setters (#277) ──────────────────────────────────────

void SpectrumWidget::setWfBlankerEnabled(bool on)
{
    m_wfBlankerEnabled = on;
    auto& s = AppSettings::instance();
    s.setValue(settingsKey("WaterfallBlankingEnabled"), on ? "True" : "False");
    s.save();
    if (!on) {
        resetWfBlankerState();
    }
}

void SpectrumWidget::resetWfBlankerState()
{
    m_wfBlankerRingCount = 0;
    m_wfBlankerRingIdx = 0;
    m_wfLastGoodLevels.clear();
    m_wfLastGoodSupplementalLevels.clear();
    m_wfLastGoodValues.clear();
    m_wfLastGoodSupplementalValues.clear();
    m_wfLastGoodFrames = {};
}

void SpectrumWidget::setWfBlankerThreshold(float t)
{
    m_wfBlankerThreshold = std::clamp(t, 1.05f, 2.0f);
    auto& s = AppSettings::instance();
    s.setValue(settingsKey("WaterfallBlankingThreshold"),
              QString::number(m_wfBlankerThreshold, 'f', 2));
    s.save();
}

void SpectrumWidget::setWfBlankerMode(int mode)
{
    m_wfBlankerMode = qBound(0, mode, 1);
    auto& s = AppSettings::instance();
    s.setValue(settingsKey("WaterfallBlankingMode"), QString::number(m_wfBlankerMode));
    s.save();
}

// ── Waterfall scrollback (#8077) ─────────────────────────────────────────────

QString SpectrumWidget::wfScrollbackSettingsKey() const
{
    return settingsKey(QStringLiteral("WaterfallScrollback"));
}

void SpectrumWidget::saveWfScrollback()
{
    auto& s = AppSettings::instance();
    s.setValue(wfScrollbackSettingsKey(),
               WaterfallScrollback::toJson(m_wfScrollback));
    s.save();
}

void SpectrumWidget::setWfScrollbackEnabled(bool on)
{
    applyWfScrollbackEnabled(on);
    saveWfScrollback();
}

void SpectrumWidget::setWfScrollbackMinutes(int minutes)
{
    m_wfScrollback.minutes = WaterfallScrollback::clampMinutes(minutes);
    saveWfScrollback();
    trimWaterfallHistory();
    if (m_wfHistoryOffsetRows > maxWaterfallHistoryOffsetRows()) {
        // Paused on rows that no longer exist: rebuild clamps to the oldest.
        rebuildWaterfallViewport();
    }
    markStaticOverlayDirty("scrollbackLength");
}

WaterfallHistoryBuffer::Format SpectrumWidget::waterfallHistoryFormat() const
{
    return m_wfScrollback.enabled ? WaterfallHistoryBuffer::Format::Level8
                                  : WaterfallHistoryBuffer::Format::Value16;
}

int SpectrumWidget::minimumWaterfallHistoryRows() const
{
    // Rows kept in both modes, sized for the tallest the widget has been, so
    // dragging the divider up or growing the window never uncovers an empty
    // strip. With scrollback on, rewind can reach these even past the length.
    m_wfRedrawRows = std::max(m_wfRedrawRows, WaterfallScrollback::liveRows(
                                                  std::max(height(), m_waterfall.height())));
    return m_wfRedrawRows;
}

void SpectrumWidget::trimWaterfallHistory()
{
    if (!m_waterfallHistory.isConfigured() || m_wfHistoryRowCount <= 0) {
        return;
    }
    const int keep = m_wfScrollback.enabled
        ? WaterfallScrollback::rowsWithinLength(
              m_wfHistoryRowCount, minimumWaterfallHistoryRows(),
              m_wfScrollback.minutes,
              [this](int age) {
                  return m_wfHistoryTimestamps.value(historyRowIndexForAge(age));
              })
        : std::min(m_wfHistoryRowCount, minimumWaterfallHistoryRows());
    if (keep >= m_wfHistoryRowCount) {
        return;
    }
    m_wfHistoryRowCount = keep;
    m_waterfallHistory.releaseExpiredChunks(m_wfHistoryWriteRow, keep);
    m_waterfallSupplementalHistory.releaseExpiredChunks(m_wfHistoryWriteRow, keep);
}

void SpectrumWidget::discardParkedWaterfallHistory()
{
    discardRetainedHistory(m_nativeWaterfallState);
    discardRetainedHistory(m_kiwiWaterfallState);
    for (auto it = m_kiwiProfileWaterfallStates.begin();
         it != m_kiwiProfileWaterfallStates.end(); ++it) {
        discardRetainedHistory(it.value());
    }
}

void SpectrumWidget::applyWfScrollbackEnabled(bool on)
{
    if (on == m_wfScrollback.enabled) {
        return;
    }
    commitFrequencyPreview();
    setWaterfallLive(true);
    m_wfScrollback.enabled = on;
    // Each mode stores rows in its own format, so the waterfall starts over:
    // every stream, on screen or parked, begins empty in the new format.
    const QRgb floor = waterfallFloorRgb();
    const auto restartParked = [this, floor](WaterfallStreamState& state) {
        discardRetainedHistory(state);
        if (!state.waterfall.isNull()) {
            state.waterfall.fill(floor);
        }
        if (!state.waterfallSupplemental.isNull()) {
            state.waterfallSupplemental.fill(floor);
        }
        state.visibleValues.release();
        state.visibleTimeRows.fill(WaterfallTimeRow{});
        state.prevTileLevels.clear();
        state.visiblePaletteToken = waterfallPaletteToken();
    };
    restartParked(m_nativeWaterfallState);
    restartParked(m_kiwiWaterfallState);
    for (auto it = m_kiwiProfileWaterfallStates.begin();
         it != m_kiwiProfileWaterfallStates.end(); ++it) {
        restartParked(it.value());
    }
    m_wfVisibleValues.release();
    clearCurrentWaterfallRows();
    ensureWaterfallHistory();

    if (!on) {
        reclaimUnusedLargeHeapPages();
    }
    markStaticOverlayDirty("scrollback");
    update();
}

void SpectrumWidget::refreshWaterfallValueLevels()
{
    if (m_wfScrollback.enabled) {
        return;
    }
#ifdef AETHER_GPU_SPECTRUM
    if (m_wfValuePathActive) {
        // The shader maps the rows; only their windows change.
        m_wfValueWindowDirty = true;
        update();
        return;
    }
#endif
    recolorWaterfallViewport();
}

WaterfallValue::Controls SpectrumWidget::waterfallValueControls() const
{
    WaterfallValue::Controls controls;
    controls.autoBlack = m_wfAutoBlack;
    controls.radioSideAutoBlack = effectiveWfAutoBlackRadioSide();
    controls.autoBlackOffset = m_wfAutoBlackOffset;
    controls.blackLevel = m_wfBlackLevel;
    controls.colorGain = m_wfColorGain;
    controls.kiwiManualRange =
        m_kiwiSdrDisplayRangeValid && !m_kiwiSdrDisplayRangeAutoRange;
    controls.kiwiFloorDbm = m_kiwiSdrDisplayFloorDbm;
    controls.kiwiCeilDbm = m_kiwiSdrDisplayCeilDbm;
    return controls;
}

WaterfallValue::CodeWindow SpectrumWidget::waterfallValueWindow(
    const WaterfallValue::RowScale& scale) const
{
    return WaterfallValue::codeWindow(scale, waterfallValueControls());
}

WaterfallValue::RowScale SpectrumWidget::tileRowScale() const
{
    return {WaterfallValue::RowKind::Tile, m_panBinsAbsolute,
            m_autoBlackThresh, m_radioAutoBlackRaw};
}

const QVector<QRgb>& SpectrumWidget::waterfallValuePalette() const
{
    const quint64 token = waterfallPaletteToken();
    if (m_wfValuePalette.isEmpty() || m_wfValuePaletteToken != token) {
        m_wfValuePalette.resize(WaterfallValue::kPaletteSize);
        for (int i = 0; i < WaterfallValue::kPaletteSize; ++i) {
            m_wfValuePalette[i] = waterfallLevelToRgb(
                static_cast<float>(i)
                / static_cast<float>(WaterfallValue::kPaletteSize - 1));
        }
        m_wfValuePaletteToken = token;
    }
    return m_wfValuePalette;
}

void SpectrumWidget::resetWfTimeScale() {
    // Seed the visible scale from the deterministic rate mapping so Ctrl-drag
    // previews move with the mouse.  Real row timestamps update the per-rate
    // cache after enough new rows arrive at this rate.
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const int previousFallbackIntervalMs = waterfallFallbackIntervalMs();
    const int lineDuration = std::clamp(m_wfLineDuration,
                                        kWaterfallRateMin,
                                        kWaterfallRateMax);
    const float previewMsPerRow =
        lineDurationToVisualMsPerRow(lineDuration, m_wfRateShapedLocally);
    const auto measuredIt = m_wfMeasuredMsPerRowByLineDuration.constFind(lineDuration);
    const bool hasMeasured = measuredIt != m_wfMeasuredMsPerRowByLineDuration.constEnd();
    float estimatedMsPerRow = hasMeasured ? *measuredIt : previewMsPerRow;
    if (!hasMeasured) {
        int lowerRate = kWaterfallRateMin - 1;
        int upperRate = kWaterfallRateMax + 1;
        float lowerMsPerRow = 0.0f;
        float upperMsPerRow = 0.0f;
        for (auto it = m_wfMeasuredMsPerRowByLineDuration.cbegin();
             it != m_wfMeasuredMsPerRowByLineDuration.cend(); ++it) {
            const int rate = it.key();
            if (rate < lineDuration && rate > lowerRate) {
                lowerRate = rate;
                lowerMsPerRow = it.value();
            }
            if (rate > lineDuration && rate < upperRate) {
                upperRate = rate;
                upperMsPerRow = it.value();
            }
        }
        if (lowerRate >= kWaterfallRateMin
            && upperRate <= kWaterfallRateMax) {
            const float fraction = static_cast<float>(lineDuration - lowerRate)
                / static_cast<float>(upperRate - lowerRate);
            estimatedMsPerRow =
                lowerMsPerRow + (upperMsPerRow - lowerMsPerRow) * fraction;
        }
    }
    m_wfMsPerRow = estimatedMsPerRow;
    m_wfPrevTimecode = 0;
    m_wfPrevTimecodeMs = 0;
    m_wfCalibrationCount = 0;
    m_wfTimeScaleLocked = false;
    m_wfTimeScaleDriftSamples = 0;
    m_wfRowsSinceRateChange = 0;
    m_wfCalibrationResumeMs = nowMs + 500;
    m_nextFallbackWaterfallRowMs = 0;
    if (m_hasNativeWaterfall && m_lastNativeTileMs > 0) {
        const int graceMs = nativeWaterfallFallbackHoldMs(previousFallbackIntervalMs);
        m_nativeWaterfallFallbackHoldUntilMs =
            std::max(m_nativeWaterfallFallbackHoldUntilMs, nowMs + graceMs);
        m_waterfallFallbackActive = false;
    } else if (m_lastNativeTileMs <= 0) {
        const int graceMs = nativeWaterfallFallbackHoldMs(waterfallFallbackIntervalMs());
        m_nativeWaterfallFallbackHoldUntilMs =
            std::max(m_nativeWaterfallFallbackHoldUntilMs, nowMs + graceMs);
        m_waterfallFallbackActive = false;
    } else {
        m_nativeWaterfallFallbackHoldUntilMs = 0;
    }
    ensureWaterfallHistory();
}

int SpectrumWidget::waterfallHistoryCapacityRows() const
{
    // The ring never changes size: the scrollback setting only decides how many
    // of its rows are kept, so no control or resize can wipe history. Slots cost
    // bookkeeping; sample storage follows the rows that are kept.
    return WaterfallScrollback::kMaxRows;
}

int SpectrumWidget::maxWaterfallHistoryOffsetRows() const
{
    if (!m_wfScrollback.enabled) {
        return 0;
    }
    // Rows kept only to redraw a taller widget are not rewindable: rewind
    // stops at the slider's length, or one screenful at slow rates.
    const int reachable = WaterfallScrollback::rowsWithinLength(
        m_wfHistoryRowCount, m_waterfall.height(), m_wfScrollback.minutes,
        [this](int age) {
            return m_wfHistoryTimestamps.value(historyRowIndexForAge(age));
        });
    return std::max(0, reachable - m_waterfall.height());
}

int SpectrumWidget::historyRowIndexForAge(int ageRows) const
{
    if (!m_waterfallHistory.isConfigured()
        || ageRows < 0 || ageRows >= m_wfHistoryRowCount) {
        return -1;
    }
    return (m_wfHistoryWriteRow + ageRows)
        % m_waterfallHistory.capacityRows();
}

QString SpectrumWidget::pausedTimeLabelForAge(int ageRows) const
{
    const int rowIndex = historyRowIndexForAge(ageRows);
    if (rowIndex < 0 || rowIndex >= m_wfHistoryTimestamps.size()) {
        return QString();
    }

    const qint64 timestampMs = m_wfHistoryTimestamps[rowIndex];
    if (timestampMs <= 0) {
        return QString();
    }

    const QDateTime utc = QDateTime::fromMSecsSinceEpoch(timestampMs, QTimeZone::utc());
    return "-" + utc.toString("HH:mm:ssZ");
}

void SpectrumWidget::updateWaterfallMsPerRowFromHistory()
{
    // Kiwi's discrete server cadence is unrelated to Flex line_duration.
    // Keep Kiwi rows out of the radio-authoritative Flex calibration/cache.
    if (m_kiwiSdrWaterfallActive) {
        return;
    }
    if (!m_waterfallHistory.isConfigured() || m_wfHistoryTimestamps.isEmpty()
        || m_wfHistoryRowCount < 2) {
        return;
    }
    if (QDateTime::currentMSecsSinceEpoch() < m_wfCalibrationResumeMs) {
        return;
    }

    const int maxAgeRows = waterfallTimeScaleSampleSpanRows(
        m_wfHistoryRowCount, m_wfRowsSinceRateChange);
    if (maxAgeRows <= 0) {
        return;
    }

    const int newestIndex = historyRowIndexForAge(0);
    if (newestIndex < 0 || newestIndex >= m_wfHistoryTimestamps.size()) {
        return;
    }

    const qint64 newestMs = m_wfHistoryTimestamps[newestIndex];
    if (newestMs <= 0) {
        return;
    }

    for (int ageRows = maxAgeRows; ageRows > 0; --ageRows) {
        const int olderIndex = historyRowIndexForAge(ageRows);
        if (olderIndex < 0 || olderIndex >= m_wfHistoryTimestamps.size()) {
            continue;
        }

        const qint64 olderMs = m_wfHistoryTimestamps[olderIndex];
        if (olderMs <= 0 || newestMs <= olderMs) {
            continue;
        }

        const float measured = static_cast<float>(newestMs - olderMs)
            / static_cast<float>(ageRows);
        const int lineDuration = std::clamp(m_wfLineDuration,
                                            kWaterfallRateMin,
                                            kWaterfallRateMax);
        const WaterfallTimeScaleEstimate estimate = foldWaterfallTimeScaleSample(
            {m_wfMeasuredMsPerRowByLineDuration.value(lineDuration, measured),
             m_wfMeasuredSampleCountByLineDuration.value(lineDuration, 0)},
            measured);

        m_wfMeasuredMsPerRowByLineDuration.insert(lineDuration, estimate.msPerRow);
        m_wfMeasuredSampleCountByLineDuration.insert(lineDuration, estimate.samples);
        m_wfHasMeasuredMsPerRow = true;
        m_wfLastMeasuredLineDurationMs = lineDuration;
        m_wfLastMeasuredMsPerRow = estimate.msPerRow;
        // The lock keeps per-row jitter off the scale (#106). It is not final:
        // an estimate that has settled away from the visible value replaces it
        // (WaterfallTimeScaleLock.h). Fallback and TX rows are paced from
        // m_wfMsPerRow itself, so re-locking waits while fallback or TX pacing
        // is active. Backend-derived rows delivered by updateWaterfallRow()
        // use the independent row cadence, just like Flex tiles.
        const bool rowsPacedByScale = m_transmitting || m_waterfallFallbackActive;
        WaterfallTimeScaleLock lock{m_wfTimeScaleLocked, m_wfTimeScaleDriftSamples};
        const bool adopt = waterfallTimeScaleShouldAdopt(
            lock, m_wfMsPerRow, measured, estimate, rowsPacedByScale);
        m_wfTimeScaleLocked = lock.locked;
        m_wfTimeScaleDriftSamples = lock.driftSamples;
        if (adopt) {
            m_wfMsPerRow = estimate.msPerRow;
            markStaticOverlayDirty("timeScale");
        }
        return;
    }
}

int SpectrumWidget::waterfallFallbackIntervalMs() const
{
    return std::clamp(static_cast<int>(std::lround(std::max(1.0f, m_wfMsPerRow))),
                      kWaterfallFallbackMinIntervalMs,
                      kNativeWaterfallFallbackMaxTimeoutMs);
}

int SpectrumWidget::waterfallFallbackTimeoutMs() const
{
    const float intervalMs = static_cast<float>(waterfallFallbackIntervalMs());
    return std::clamp(static_cast<int>(std::ceil(intervalMs * 2.5f + 500.0f)),
                      kNativeWaterfallFallbackMinTimeoutMs,
                      kNativeWaterfallFallbackMaxTimeoutMs);
}

int SpectrumWidget::nativeWaterfallFallbackHoldMs(int intervalMs) const
{
    const float clampedIntervalMs = static_cast<float>(
        std::clamp(intervalMs, kWaterfallFallbackMinIntervalMs, kNativeWaterfallFallbackMaxTimeoutMs));
    return std::clamp(static_cast<int>(std::ceil(clampedIntervalMs * 2.0f + 1000.0f)),
                      kNativeWaterfallFallbackMinTimeoutMs,
                      kNativeWaterfallRateChangeGraceMaxMs);
}

void SpectrumWidget::updateNativeWaterfallFallbackState(qint64 nowMs)
{
    if (m_hasNativeWaterfall) {
        if (m_nativeWaterfallFallbackHoldUntilMs > nowMs) {
            m_waterfallFallbackActive = false;
            m_nextFallbackWaterfallRowMs = 0;
            return;
        }
        const bool stillFresh = m_lastNativeTileMs > 0
            && nowMs - m_lastNativeTileMs <= waterfallFallbackTimeoutMs();
        if (stillFresh) {
            m_waterfallFallbackActive = false;
            m_nextFallbackWaterfallRowMs = 0;
            m_nativeWaterfallFallbackHoldUntilMs = 0;
            return;
        }

        m_hasNativeWaterfall = false;
        m_waterfallFallbackActive = true;
        m_nextFallbackWaterfallRowMs = nowMs;
        return;
    }

    if (m_nativeWaterfallFallbackHoldUntilMs > nowMs) {
        m_waterfallFallbackActive = false;
        m_nextFallbackWaterfallRowMs = 0;
        return;
    }

    if (!m_waterfallFallbackActive) {
        m_waterfallFallbackActive = true;
        if (m_nextFallbackWaterfallRowMs <= 0) {
            m_nextFallbackWaterfallRowMs = nowMs;
        }
    }
}

bool SpectrumWidget::pushRxWaterfallFallbackIfDue(const QVector<float>& bins, qint64 nowMs)
{
    if (!m_waterfallFallbackActive || bins.isEmpty()) {
        return false;
    }
    if (m_nextFallbackWaterfallRowMs <= 0) {
        m_nextFallbackWaterfallRowMs = nowMs;
    }
    if (nowMs < m_nextFallbackWaterfallRowMs) {
        return false;
    }

    const bool visibleStream = beginWaterfallStreamWrite(false);
    auto restoreStream = qScopeGuard([&] {
        endWaterfallStreamWrite(false, visibleStream);
    });
    if (m_waterfall.isNull()) {
        return false;
    }
    pushWaterfallRow(bins, m_waterfall.width());
    m_nextFallbackWaterfallRowMs = nowMs + waterfallFallbackIntervalMs();
    return true;
}

void SpectrumWidget::ensureWaterfallHistory()
{
    if (m_waterfall.isNull()) {
        return;
    }

    const QSize desiredSize(m_waterfall.width(), waterfallHistoryCapacityRows());
    if (desiredSize.width() <= 0 || desiredSize.height() <= 0) {
        return;
    }

    // 3D keeps no history: only the waterfall does (#8077).
    const WaterfallHistoryBuffer::Format format = waterfallHistoryFormat();
    const bool formatMatches = m_waterfallHistory.format() == format;
    if (formatMatches
        && m_waterfallHistory.size() == desiredSize
        && m_waterfallSupplementalHistory.size() == desiredSize) {
        m_dss.setHistoryCapacityRows(0);
        return;
    }

    // Preserve allocated chunks across width changes (e.g. band stack toggle,
    // settled window resize). Unreached history remains unallocated.
    const bool resizedExisting = formatMatches
        && m_waterfallHistory.isConfigured()
        && m_waterfallHistory.capacityRows() == desiredSize.height()
        && m_waterfallHistory.resizeWidth(desiredSize.width());
    const bool resizedSupplemental =
        m_waterfallSupplementalHistory.format() == format
        && m_waterfallSupplementalHistory.isConfigured()
        && m_waterfallSupplementalHistory.capacityRows()
            == desiredSize.height()
        && m_waterfallSupplementalHistory.resizeWidth(
            desiredSize.width());
    if (!resizedExisting) {
        m_waterfallHistory.configure(
            desiredSize.width(), desiredSize.height(), format);
        m_wfHistoryTimestamps = QVector<qint64>(desiredSize.height(), 0);
        m_wfHistoryRowCenterMhz = QVector<double>(desiredSize.height(), 0.0);
        m_wfHistoryRowBwMhz = QVector<double>(desiredSize.height(), 0.0);
        m_wfHistorySupplementalCenterMhz =
            QVector<double>(desiredSize.height(), 0.0);
        m_wfHistorySupplementalBwMhz =
            QVector<double>(desiredSize.height(), 0.0);
        m_wfHistoryRowScales =
            QVector<WaterfallValue::RowScale>(desiredSize.height());
        m_wfHistoryWriteRow = 0;
        m_wfHistoryRowCount = 0;
        m_wfHistoryOffsetRows = 0;
        m_wfLive = true;
    }
    if (!resizedSupplemental) {
        m_waterfallSupplementalHistory.configure(
            desiredSize.width(), desiredSize.height(), format);
        if (resizedExisting) {
            m_wfHistorySupplementalCenterMhz =
                QVector<double>(desiredSize.height(), 0.0);
            m_wfHistorySupplementalBwMhz =
                QVector<double>(desiredSize.height(), 0.0);
        }
    }
    m_dss.setHistoryCapacityRows(0);
}

float SpectrumWidget::dssHistoryFallbackDbm() const
{
    return m_kiwiSdrWaterfallActive
        ? kKiwiSdrWaterfallMinDbm
        : m_refLevel - m_dynamicRange;
}

void SpectrumWidget::appendDssHistoryRow(const QVector<float>& binsDbm,
                                         double frameCenterMhz,
                                         double frameBandwidthMhz,
                                         const QVector<float>& supplementalBinsDbm,
                                         double supplementalCenterMhz,
                                         double supplementalBandwidthMhz,
                                         bool preserveInput)
{
    if (!m_waterfallWriteVisible
        || m_spectrumRenderMode != SpectrumRenderMode::Mode3D) {
        return;
    }
    const FrequencyFrame requestedFrame{frameCenterMhz, frameBandwidthMhz};
    const FrequencyFrame previewBase{
        m_frequencyPreviewBaseCenterMhz,
        m_frequencyPreviewBaseBandwidthMhz,
    };
    const FrequencyFrame previewTarget{
        m_frequencyPreviewTargetCenterMhz,
        m_frequencyPreviewTargetBandwidthMhz,
    };
    const FrequencyFrame stampFrame = resolvedUntaggedDssFrame(
        requestedFrame,
        FrequencyFrame{m_centerMhz, m_bandwidthMhz},
        previewBase,
        dssUntaggedRowUsesPreviewBase(
            previewBase, previewTarget,
            m_frequencyPreviewActive && !m_kiwiSdrWaterfallActive));
    retainDssHistoryRow(m_dss, binsDbm,
                        stampFrame.centerMhz, stampFrame.bandwidthMhz,
                        dssHistoryFallbackDbm(), supplementalBinsDbm,
                        supplementalCenterMhz, supplementalBandwidthMhz, preserveInput);
}

namespace {

// Returns DC-spike-repaired bins for a native FLEX DSS row whose FRAME begins at
// DC, else the input bins unchanged; `scratch` owns any repaired copy. Gates on
// the frame's own coverage (where the row is stamped), falling back to the view
// only when the frame is invalid — mirroring the stampFrame/requestedFrame
// pattern so the repair tracks the row, not a diverging view (#4413 review).
const QVector<float>& dcRepairedDssBins(QVector<float>& scratch,
                                        const QVector<float>& binsDbm,
                                        bool nativeStream,
                                        double frameCenterMhz,
                                        double frameBandwidthMhz,
                                        double viewCenterMhz,
                                        double viewBandwidthMhz)
{
    if (!nativeStream) {
        return binsDbm;
    }
    const FrequencyFrame frame{frameCenterMhz, frameBandwidthMhz};
    const double centerMhz = frame.isValid() ? frameCenterMhz : viewCenterMhz;
    const double bwMhz = frame.isValid() ? frameBandwidthMhz : viewBandwidthMhz;
    if (!DssDcEdgeMath::viewStartsAtDc(centerMhz, bwMhz)) {
        return binsDbm;
    }
    scratch = DssDcEdgeMath::flattenLeadingSpike(binsDbm);
    return scratch;
}

} // namespace

void SpectrumWidget::appendDssWaterfallRow(const QVector<float>& binsDbm,
                                           double frameCenterMhz,
                                           double frameBandwidthMhz,
                                           bool updateLiveSurface,
                                           const QVector<float>& supplementalBinsDbm,
                                           double supplementalCenterMhz,
                                           double supplementalBandwidthMhz,
                                           bool preserveInput)
{
    if (m_spectrumRenderMode != SpectrumRenderMode::Mode3D) {
        return;
    }
    if (!m_kiwiSdrWaterfallActive && flexDssFftScaleSettling()) {
        return;
    }

    QVector<float> repairedBins;
    const QVector<float>& dssBins = dcRepairedDssBins(
        repairedBins, binsDbm, !m_kiwiSdrWaterfallActive && !preserveInput,
        frameCenterMhz, frameBandwidthMhz, m_centerMhz, m_bandwidthMhz);

    // Keep live DSS and retained scrollback DSS on the same waterfall-row cadence.
    // 3D keeps no history, so its surface stays live while the waterfall is
    // rewound.
    if ((m_wfLive || m_dss.historyCapacityRows() <= 0) && updateLiveSurface) {
        const FrequencyFrame previewBase{
            m_frequencyPreviewBaseCenterMhz,
            panDisplayBandwidthMhz(m_frequencyPreviewBaseBandwidthMhz,
                                   panEdgeCropActive()),
        };
        const FrequencyFrame previewTarget{
            m_frequencyPreviewTargetCenterMhz,
            panDisplayBandwidthMhz(m_frequencyPreviewTargetBandwidthMhz,
                                   panEdgeCropActive()),
        };
        const bool usePreviewBase = dssUntaggedRowUsesPreviewBase(
            previewBase, previewTarget,
            m_frequencyPreviewActive && !m_kiwiSdrWaterfallActive);
        const FrequencyFrame liveFrame = resolvedUntaggedDssFrame(
            FrequencyFrame{frameCenterMhz, frameBandwidthMhz},
            FrequencyFrame{m_centerMhz, m_bandwidthMhz},
            previewBase, usePreviewBase);
        // Explicit coherent RF frames remain sampleable by the mesh during a
        // preview; padding them into its old viewport would invent coverage.
        if (!preserveInput && m_frequencyPreviewActive && m_waterfallWriteVisible
            && usePreviewBase) {
            const QVector<float>& previewBins = remapPreviewDssRow(
                dssBins, frameCenterMhz, frameBandwidthMhz);
            pushDssLiveRow(
                m_dss, previewBins, false,
                previewBase.centerMhz, previewBase.bandwidthMhz,
                supplementalBinsDbm,
                supplementalCenterMhz,
                supplementalBandwidthMhz, preserveInput);
            ++m_frequencyPreviewRemappedDssRows;
        } else {
            pushDssLiveRow(
                m_dss, dssBins, !m_waterfallWriteVisible,
                liveFrame.centerMhz, liveFrame.bandwidthMhz,
                supplementalBinsDbm,
                supplementalCenterMhz,
                supplementalBandwidthMhz, preserveInput);
        }
    }
    // Existing intensity-derived sources retain their old history contract.
    // Coherent FFT coverage carries trustworthy levels/bounds into scrollback.
    appendDssHistoryRow(dssBins, frameCenterMhz, frameBandwidthMhz,
        preserveInput ? supplementalBinsDbm : QVector<float>{},
        preserveInput ? supplementalCenterMhz : 0,
        preserveInput ? supplementalBandwidthMhz : 0, preserveInput);
}

void SpectrumWidget::pushDssLiveRow(DssRenderer& dss,
                                    const QVector<float>& binsDbm,
                                    bool hiddenStream,
                                    double frameCenterMhz,
                                    double frameBandwidthMhz,
                                    const QVector<float>& supplementalBinsDbm,
                                    double supplementalCenterMhz,
                                    double supplementalBandwidthMhz, bool preserveInput)
{
    QElapsedTimer timer;
    timer.start();
    applyDssStyle(dss);
    dss.pushRowWithSupplemental(
        binsDbm, frameCenterMhz, frameBandwidthMhz,
        supplementalBinsDbm,
        supplementalCenterMhz,
        supplementalBandwidthMhz, preserveInput);
    m_panStats.dssLiveUs += static_cast<quint64>(timer.nsecsElapsed() / 1000);
    ++m_panStats.dssLiveRows;
    if (hiddenStream) {
        ++m_panStats.dssHiddenLiveRows;
    }
}

void SpectrumWidget::retainDssHistoryRow(DssRenderer& dss,
                                         const QVector<float>& binsDbm,
                                         double centerMhz,
                                         double bandwidthMhz,
                                         float fallbackDbm,
                                         const QVector<float>& supplementalBinsDbm,
                                         double supplementalCenterMhz,
                                         double supplementalBandwidthMhz, bool preserveInput)
{
    // Hidden sources release their retained DSS history (capacity 0), so this
    // early-returns for them and only the visible source retains scrollback —
    // there is deliberately no "hidden history" to count (#4081/#4083).
    if (dss.historyCapacityRows() <= 0) {
        return;
    }
    QElapsedTimer timer;
    timer.start();
    dss.appendHistoryRow(binsDbm, centerMhz, bandwidthMhz, fallbackDbm,
        supplementalBinsDbm, supplementalCenterMhz, supplementalBandwidthMhz, preserveInput);
    m_panStats.dssHistoryUs += static_cast<quint64>(timer.nsecsElapsed() / 1000);
    ++m_panStats.dssHistoryRows;
}

void SpectrumWidget::appendLatestDssWaterfallRow(double frameCenterMhz,
                                                 double frameBandwidthMhz)
{
    appendDssWaterfallRow(displaySpectrumBins(), frameCenterMhz, frameBandwidthMhz);
}

QVector<float> SpectrumWidget::buildNativeDssSupplementalRow(
    const QVector<float>& tileIntensity,
    double tileLowMhz,
    double tileHighMhz, bool sameSpectrumScale) const
{
    if (sameSpectrumScale) {
        if (!std::isfinite(tileLowMhz) || !std::isfinite(tileHighMhz)
            || tileHighMhz <= tileLowMhz) { return {}; }
        return tileIntensity; // These are the actual FFT levels, already in the trace's units.
    }
    const QVector<float>& fftBins = displaySpectrumBins();
    const std::vector<float> calibrated =
        AetherSDR::buildDssSupplementalCoverage(
            std::span<const float>(tileIntensity.constData(),
                                   static_cast<std::size_t>(tileIntensity.size())),
            tileLowMhz,
            tileHighMhz,
            std::span<const float>(fftBins.constData(),
                                   static_cast<std::size_t>(fftBins.size())),
            m_centerMhz,
            m_bandwidthMhz,
            dssHistoryFallbackDbm(),
            m_refLevel);
    QVector<float> supplemental;
    supplemental.reserve(static_cast<qsizetype>(calibrated.size()));
    for (const float dbm : calibrated) {
        supplemental.append(dbm);
    }
    return supplemental;
}

void SpectrumWidget::appendVisibleRow(const QRgb* rowData,
                                      double frameCenterMhz,
                                      double frameBandwidthMhz,
                                      bool startScrollAnimation,
                                      const QRgb* supplementalRowData,
                                      double supplementalCenterMhz,
                                      double supplementalBandwidthMhz,
                                      const WaterfallValue::RowSamples& values)
{
    if (m_waterfall.isNull() || rowData == nullptr) {
        return;
    }

    const int h = m_waterfall.height();
    if (h <= 0) {
        return;
    }

    const FrequencyFrame requestedFrame{frameCenterMhz, frameBandwidthMhz};
    const FrequencyFrame rowFrame = requestedFrame.isValid()
        ? requestedFrame
        : FrequencyFrame{m_centerMhz, m_bandwidthMhz};

    QElapsedTimer timer;
    timer.start();
    if (m_wfVisibleTimeRows.size() != h) {
        m_wfVisibleTimeRows = QVector<WaterfallTimeRow>(h);
    }
    const qint64 previousMs = m_wfVisibleTimeRows[m_wfWriteRow].timestampMs;
    m_wfWriteRow = (m_wfWriteRow - 1 + h) % h;
#ifdef AETHER_GPU_SPECTRUM
    // A full turn since the last frame, e.g. while minimized: every row is new.
    if (m_wfWriteRow == m_wfLastUploadedRow) { m_wfTexFullUpload = true; }
#endif
    m_wfVisibleTimeRows[m_wfWriteRow] = {m_wfIncomingTimestampMs, previousMs};
    auto* row = reinterpret_cast<QRgb*>(m_waterfall.bits() + m_wfWriteRow * m_waterfall.bytesPerLine());
    std::memcpy(row, rowData, m_waterfall.width() * sizeof(QRgb));
    if (m_waterfallSupplemental.size() != m_waterfall.size()) {
        m_waterfallSupplemental =
            QImage(m_waterfall.size(), QImage::Format_RGB32);
        m_waterfallSupplemental.fill(waterfallFloorRgb());
    }
    auto* supplementalRow = reinterpret_cast<QRgb*>(
        m_waterfallSupplemental.bits()
        + m_wfWriteRow * m_waterfallSupplemental.bytesPerLine());
    if (supplementalRowData != nullptr) {
        std::memcpy(supplementalRow, supplementalRowData,
                    m_waterfall.width() * sizeof(QRgb));
    } else {
        std::fill_n(supplementalRow, m_waterfall.width(), qRgb(0, 0, 0));
    }
    if (values.primary != nullptr) {
        m_wfVisibleValues.ensure(m_waterfall.width(), h);
        std::copy_n(values.primary, m_waterfall.width(),
                    m_wfVisibleValues.primaryRow(m_wfWriteRow));
        quint16* supplementalValues =
            m_wfVisibleValues.supplementalRow(m_wfWriteRow);
        if (values.supplemental != nullptr) {
            std::copy_n(values.supplemental, m_waterfall.width(),
                        supplementalValues);
        } else {
            std::fill_n(supplementalValues, m_waterfall.width(),
                        WaterfallValue::kNoData);
        }
        m_wfVisibleValues.scales[m_wfWriteRow] = values.scale;
    }
    if (m_wfVisibleRowCenterMhz.size() != h
        || m_wfVisibleRowBwMhz.size() != h
        || m_wfVisibleSupplementalCenterMhz.size() != h
        || m_wfVisibleSupplementalBwMhz.size() != h) {
        resetVisibleWaterfallFrequencyFrames(m_centerMhz, m_bandwidthMhz);
    }
    m_wfVisibleRowCenterMhz[m_wfWriteRow] = rowFrame.centerMhz;
    m_wfVisibleRowBwMhz[m_wfWriteRow] = rowFrame.bandwidthMhz;
    const FrequencyFrame supplementalFrame{
        supplementalCenterMhz, supplementalBandwidthMhz};
    m_wfVisibleSupplementalCenterMhz[m_wfWriteRow] =
        supplementalFrame.isValid() ? supplementalFrame.centerMhz : 0.0;
    m_wfVisibleSupplementalBwMhz[m_wfWriteRow] =
        supplementalFrame.isValid() ? supplementalFrame.bandwidthMhz : 0.0;
#ifdef AETHER_GPU_SPECTRUM
    m_wfFrameTexDirty = true;
#endif
    if (m_frequencyPreviewActive && m_waterfallWriteVisible) {
        ++m_frequencyPreviewNativeVisibleRows;
    }
    m_panStats.waterfallVisibleRowUs +=
        static_cast<quint64>(timer.nsecsElapsed() / 1000);
    ++m_panStats.waterfallVisibleRows;
    if (PerfTelemetry::instance().enabled())
        PerfTelemetry::instance().recordWaterfallVisibleRows();
    if (startScrollAnimation) {
        startWaterfallScrollAnimation();
    }
}

void SpectrumWidget::appendHistoryRow(const quint8* intensityData,
                                      qint64 timestampMs,
                                      double frameCenterMhz,
                                      double frameBandwidthMhz,
                                      const quint8* supplementalIntensityData,
                                      double supplementalCenterMhz,
                                      double supplementalBandwidthMhz,
                                      const WaterfallValue::RowSamples& values)
{
    m_wfIncomingTimestampMs = timestampMs;
    // A hidden Flex/Kiwi source keeps only its small viewport and 96-row live
    // DSS surface warm. Retained scrollback belongs to the visible source; it
    // is rebuilt from new rows after a source switch (#4081, #4083).
    if (!m_waterfallWriteVisible) {
        return;
    }

    QElapsedTimer timer;
    timer.start();
    ensureWaterfallHistory();
    if (!m_waterfallHistory.isConfigured()
        || (intensityData == nullptr && values.primary == nullptr)) {
        return;
    }

    const int h = m_waterfallHistory.capacityRows();
    m_wfHistoryWriteRow = (m_wfHistoryWriteRow - 1 + h) % h;
    const int width = m_waterfallHistory.width();
    const auto storeRow = [width](auto* row, const auto* samples) {
        if (samples != nullptr) {
            std::copy_n(samples, width, row);
        } else {
            std::fill_n(row, width, std::decay_t<decltype(*row)>(0));
        }
    };
    if (values.primary != nullptr) {
        quint16* row = m_waterfallHistory.writableValueRow(m_wfHistoryWriteRow);
        quint16* supplementalRow =
            m_waterfallSupplementalHistory.writableValueRow(m_wfHistoryWriteRow);
        if (!row) {
            return;
        }
        storeRow(row, values.primary);
        if (supplementalRow != nullptr) {
            storeRow(supplementalRow, values.supplemental);
        }
    } else {
        quint8* row = m_waterfallHistory.writableRow(m_wfHistoryWriteRow);
        quint8* supplementalRow =
            m_waterfallSupplementalHistory.writableRow(m_wfHistoryWriteRow);
        if (!row) {
            return;
        }
        storeRow(row, intensityData);
        if (supplementalRow != nullptr) {
            storeRow(supplementalRow, supplementalIntensityData);
        }
    }
    if (m_wfHistoryWriteRow < m_wfHistoryRowScales.size()) {
        m_wfHistoryRowScales[m_wfHistoryWriteRow] = values.scale;
    }
    if (m_wfHistoryWriteRow >= 0 && m_wfHistoryWriteRow < m_wfHistoryTimestamps.size()) {
        m_wfHistoryTimestamps[m_wfHistoryWriteRow] = timestampMs;
    }
    // Stamp the frequency frame this row was captured in, so the viewport can
    // remap it later regardless of how the center/bandwidth has since panned.
    const FrequencyFrame requestedFrame{frameCenterMhz, frameBandwidthMhz};
    const FrequencyFrame stampFrame = requestedFrame.isValid()
        ? requestedFrame
        : FrequencyFrame{m_centerMhz, m_bandwidthMhz};
    if (m_wfHistoryWriteRow >= 0 && m_wfHistoryWriteRow < m_wfHistoryRowCenterMhz.size()) {
        m_wfHistoryRowCenterMhz[m_wfHistoryWriteRow] = stampFrame.centerMhz;
        m_wfHistoryRowBwMhz[m_wfHistoryWriteRow] = stampFrame.bandwidthMhz;
        const FrequencyFrame supplementalFrame{
            supplementalCenterMhz, supplementalBandwidthMhz};
        m_wfHistorySupplementalCenterMhz[m_wfHistoryWriteRow] =
            supplementalFrame.isValid()
                ? supplementalFrame.centerMhz : 0.0;
        m_wfHistorySupplementalBwMhz[m_wfHistoryWriteRow] =
            supplementalFrame.isValid()
                ? supplementalFrame.bandwidthMhz : 0.0;
    }
    if (m_wfHistoryRowCount < h) {
        ++m_wfHistoryRowCount;
    }
    if (m_wfRowsSinceRateChange < h) {
        ++m_wfRowsSinceRateChange;
    }
    trimWaterfallHistory();
    updateWaterfallMsPerRowFromHistory();
    if (!m_wfLive) {
        m_wfHistoryOffsetRows = std::min(m_wfHistoryOffsetRows + 1, maxWaterfallHistoryOffsetRows());
    }
    m_panStats.waterfallHistoryRowUs +=
        static_cast<quint64>(timer.nsecsElapsed() / 1000);
    ++m_panStats.waterfallHistoryRows;
    // No hidden-history counter: appendHistoryRow early-returns for a hidden
    // source above, so compact intensity history is only written for the
    // visible one.
}

// Copy one history scanline into the viewport, remapping its columns from the
// frame it was captured in (rowCenter/rowBw) to the current frame (curCenter/
// curBw). When the frames match (no pan/zoom since capture) this is a plain
// colorized copy; otherwise it is a horizontal resample and newly-exposed
// columns are black. Kiwi rows can be narrower than the current viewport after
// a zoom-out, so its path preserves the strongest normalized source sample
// covered by each destination column instead of point-sampling carriers out of
// existence.
// Sample is an 8-bit level or a WaterfallValue code; both order by strength
// and both use 0 for "nothing captured here".
template <typename Sample>
static Sample peakPreservedWaterfallSample(const Sample* src, int w,
                                           double srcLeft, double srcRight,
                                           double srcCenter)
{
    if (srcRight <= 0.0 || srcLeft >= static_cast<double>(w)) {
        return 0;
    }

    const double clampedLeft = std::clamp(srcLeft, 0.0, static_cast<double>(w));
    const double clampedRight = std::clamp(srcRight, 0.0, static_cast<double>(w));
    if (clampedRight - clampedLeft <= 1.0) {
        return (srcCenter < 0.0 || srcCenter >= static_cast<double>(w))
            ? 0
            : src[static_cast<int>(srcCenter)];
    }

    const int first = std::clamp(static_cast<int>(std::floor(clampedLeft)), 0, w - 1);
    const int last = std::clamp(static_cast<int>(std::ceil(clampedRight)) - 1, 0, w - 1);
    Sample best = src[first];
    for (int i = first + 1; i <= last; ++i) {
        if (src[i] > best) {
            best = src[i];
        }
    }
    return best;
}

static float interpolatedBinSample(const QVector<float>& bins,
                                   double srcCenter,
                                   float fallback)
{
    const int n = bins.size();
    if (n <= 0) {
        return fallback;
    }
    if (n == 1) {
        return std::isfinite(bins[0]) ? bins[0] : fallback;
    }

    const double clamped = std::clamp(srcCenter, 0.0, static_cast<double>(n - 1));
    const int left = std::clamp(static_cast<int>(std::floor(clamped)), 0, n - 1);
    const int right = std::min(left + 1, n - 1);
    const float leftValue = std::isfinite(bins[left]) ? bins[left] : fallback;
    const float rightValue = std::isfinite(bins[right]) ? bins[right] : leftValue;
    const float frac = static_cast<float>(clamped - static_cast<double>(left));
    return leftValue + frac * (rightValue - leftValue);
}

static float peakPreservedBinSample(const QVector<float>& bins,
                                    double srcLeft, double srcRight,
                                    double srcCenter, float fallback)
{
    const int n = bins.size();
    if (n <= 0 || srcRight <= 0.0 || srcLeft >= static_cast<double>(n)) {
        return fallback;
    }

    const double clampedLeft = std::clamp(srcLeft, 0.0, static_cast<double>(n));
    const double clampedRight = std::clamp(srcRight, 0.0, static_cast<double>(n));
    if (clampedRight - clampedLeft <= 1.0) {
        return interpolatedBinSample(bins, srcCenter, fallback);
    }

    const int first = std::clamp(static_cast<int>(std::floor(clampedLeft)), 0, n - 1);
    const int last = std::clamp(static_cast<int>(std::ceil(clampedRight)) - 1, 0, n - 1);
    float best = fallback;
    bool haveBest = false;
    for (int i = first; i <= last; ++i) {
        const float value = bins[i];
        if (!std::isfinite(value)) {
            continue;
        }
        if (!haveBest || value > best) {
            best = value;
            haveBest = true;
        }
    }
    return haveBest ? best : fallback;
}

const QVector<float>& SpectrumWidget::remapPreviewDssRow(
    const QVector<float>& binsDbm,
    double frameCenterMhz,
    double frameBandwidthMhz)
{
    if (!m_frequencyPreviewActive || binsDbm.isEmpty()) {
        return binsDbm;
    }

    const FrequencyFrame previewBase{
        m_frequencyPreviewBaseCenterMhz,
        panDisplayBandwidthMhz(m_frequencyPreviewBaseBandwidthMhz,
                                   panEdgeCropActive()),
    };
    const FrequencyFrame previewTarget{
        m_frequencyPreviewTargetCenterMhz,
        panDisplayBandwidthMhz(m_frequencyPreviewTargetBandwidthMhz,
                                   panEdgeCropActive()),
    };
    const FrequencyFrame sourceFrame = resolvedUntaggedDssFrame(
        FrequencyFrame{frameCenterMhz, frameBandwidthMhz},
        FrequencyFrame{m_centerMhz, m_bandwidthMhz},
        previewBase,
        dssUntaggedRowUsesPreviewBase(
            previewBase, previewTarget,
            !m_kiwiSdrWaterfallActive));
    const double sourceCenterMhz = sourceFrame.centerMhz;
    const double sourceBandwidthMhz = sourceFrame.bandwidthMhz;
    const double destinationCenterMhz = m_frequencyPreviewBaseCenterMhz;
    const double destinationBandwidthMhz = previewBase.bandwidthMhz;
    if (sourceBandwidthMhz <= 0.0 || destinationBandwidthMhz <= 0.0
        || !std::isfinite(sourceCenterMhz)
        || !std::isfinite(sourceBandwidthMhz)
        || !std::isfinite(destinationCenterMhz)
        || !std::isfinite(destinationBandwidthMhz)) {
        return binsDbm;
    }
    if (mhzNearlyEqual(sourceCenterMhz, destinationCenterMhz)
        && mhzNearlyEqual(sourceBandwidthMhz,
                          destinationBandwidthMhz)) {
        return binsDbm;
    }

    const int count = binsDbm.size();
    const double sourceStartMhz = sourceCenterMhz
        - sourceBandwidthMhz * 0.5;
    const double destinationStartMhz = destinationCenterMhz
        - destinationBandwidthMhz * 0.5;
    const float fallback = dssHistoryFallbackDbm();
    m_frequencyPreviewDssScratch.fill(fallback, count);
    for (int destination = 0; destination < count; ++destination) {
        const double destinationLeftMhz = destinationStartMhz
            + static_cast<double>(destination) / count
                * destinationBandwidthMhz;
        const double destinationRightMhz = destinationStartMhz
            + static_cast<double>(destination + 1) / count
                * destinationBandwidthMhz;
        const double destinationCenterBinMhz =
            (destinationLeftMhz + destinationRightMhz) * 0.5;
        const double sourceLeft = (destinationLeftMhz - sourceStartMhz)
            / sourceBandwidthMhz * count;
        const double sourceRight = (destinationRightMhz - sourceStartMhz)
            / sourceBandwidthMhz * count;
        const double sourceCenter =
            (destinationCenterBinMhz - sourceStartMhz)
                / sourceBandwidthMhz * count - 0.5;
        m_frequencyPreviewDssScratch[destination] = peakPreservedBinSample(
            binsDbm, sourceLeft, sourceRight, sourceCenter, fallback);
    }
    return m_frequencyPreviewDssScratch;
}

template <typename Sample>
static Sample sampleWaterfallHistoryFrame(const Sample* src, int w,
                                          double sourceCenterMhz,
                                          double sourceBandwidthMhz,
                                          double destinationCenterMhz,
                                          double destinationBandwidthMhz,
                                          int destinationX,
                                          bool preservePeaks)
{
    const double sourceStartMhz =
        sourceCenterMhz - sourceBandwidthMhz / 2.0;
    const double destinationStartMhz =
        destinationCenterMhz - destinationBandwidthMhz / 2.0;
    const double destinationCenterBinMhz = destinationStartMhz
        + (static_cast<double>(destinationX) + 0.5) / w
            * destinationBandwidthMhz;
    const double sourceX =
        (destinationCenterBinMhz - sourceStartMhz)
        / sourceBandwidthMhz * w;
    if (!preservePeaks) {
        return src[std::clamp(static_cast<int>(sourceX), 0, w - 1)];
    }

    const double destinationLeftMhz = destinationStartMhz
        + static_cast<double>(destinationX) / w * destinationBandwidthMhz;
    const double destinationRightMhz = destinationStartMhz
        + static_cast<double>(destinationX + 1) / w
            * destinationBandwidthMhz;
    const double sourceLeft =
        (destinationLeftMhz - sourceStartMhz) / sourceBandwidthMhz * w;
    const double sourceRight =
        (destinationRightMhz - sourceStartMhz) / sourceBandwidthMhz * w;
    return peakPreservedWaterfallSample(
        src, w, sourceLeft, sourceRight, sourceX);
}

// map() turns a source sample into a destination one: a palette lookup for
// 8-bit levels, the identity for 16-bit values.
template <typename Destination, typename Sample, typename Map>
static void remapHistoryRowInto(
    Destination* dst,
    const Sample* src,
    int w,
    const Map& map,
    double rowCenterMhz,
    double rowBwMhz,
    double curCenterMhz,
    double curBwMhz,
    bool preservePeaks,
    const Sample* supplementalSrc = nullptr,
    double supplementalCenterMhz = 0.0,
    double supplementalBandwidthMhz = 0.0)
{
    if (rowBwMhz <= 0.0 || curBwMhz <= 0.0) {
        for (int x = 0; x < w; ++x) {
            dst[x] = map(src[x]);
        }
        return;
    }

    const double rowStartMhz = rowCenterMhz - rowBwMhz / 2.0;
    const double rowEndMhz = rowStartMhz + rowBwMhz;
    const bool haveSupplemental =
        supplementalSrc != nullptr
        && supplementalCenterMhz > 0.0
        && supplementalBandwidthMhz > 0.0;
    const double supplementalStartMhz =
        supplementalCenterMhz - supplementalBandwidthMhz / 2.0;
    const double supplementalEndMhz =
        supplementalStartMhz + supplementalBandwidthMhz;
    const double curStartMhz = curCenterMhz - curBwMhz / 2.0;
    for (int x = 0; x < w; ++x) {
        const double freqLeftMhz = curStartMhz
            + static_cast<double>(x) / w * curBwMhz;
        const double freqRightMhz = curStartMhz
            + static_cast<double>(x + 1) / w * curBwMhz;
        if (freqRightMhz > rowStartMhz && freqLeftMhz < rowEndMhz) {
            dst[x] = map(sampleWaterfallHistoryFrame(
                src, w, rowCenterMhz, rowBwMhz,
                curCenterMhz, curBwMhz, x, preservePeaks));
            continue;
        }
        if (haveSupplemental
            && freqRightMhz > supplementalStartMhz
            && freqLeftMhz < supplementalEndMhz) {
            dst[x] = map(sampleWaterfallHistoryFrame(
                supplementalSrc, w,
                supplementalCenterMhz, supplementalBandwidthMhz,
                curCenterMhz, curBwMhz, x, preservePeaks));
            continue;
        }
        // No frame covers this column. Palette floor, not a black gap -- same
        // reasoning as reprojectWaterfallImage()'s fill; level 0 is
        // waterfallFloorRgb() by construction, and code 0 is kNoData.
        dst[x] = map(Sample(0));
    }
}

static void colorizeHistoryRowInto(
    QRgb* dst,
    const quint8* src,
    int width,
    const std::array<QRgb, 256>& colorLut)
{
    for (int x = 0; x < width; ++x) {
        dst[x] = colorLut[src[x]];
    }
}

void SpectrumWidget::resetVisibleWaterfallFrequencyFrames(
    double centerMhz,
    double bandwidthMhz)
{
    const int height = m_waterfall.height();
    if (height <= 0) {
        m_wfVisibleRowCenterMhz.clear();
        m_wfVisibleRowBwMhz.clear();
        m_wfVisibleSupplementalCenterMhz.clear();
        m_wfVisibleSupplementalBwMhz.clear();
#ifdef AETHER_GPU_SPECTRUM
        m_wfFrameTexDirty = true;
#endif
        return;
    }

    const double validCenterMhz = std::isfinite(centerMhz) && centerMhz > 0.0
        ? centerMhz
        : m_centerMhz;
    const double validBandwidthMhz = std::isfinite(bandwidthMhz)
            && bandwidthMhz > 0.0
        ? bandwidthMhz
        : m_bandwidthMhz;
    m_wfVisibleRowCenterMhz.fill(validCenterMhz, height);
    m_wfVisibleRowBwMhz.fill(validBandwidthMhz, height);
    m_wfVisibleSupplementalCenterMhz.fill(0.0, height);
    m_wfVisibleSupplementalBwMhz.fill(0.0, height);
#ifdef AETHER_GPU_SPECTRUM
    m_wfFrameTexDirty = true;
#endif
}

#ifdef AETHER_GPU_SPECTRUM
void SpectrumWidget::prepareWaterfallFrameUpload()
{
    const int visibleHeight = m_waterfall.height();
    const int uploadHeight = std::max(visibleHeight, m_wfGpuTexH);
    if (uploadHeight <= 0) {
        m_wfFrameUpload.clear();
        return;
    }
    if (m_wfVisibleRowCenterMhz.size() != visibleHeight
        || m_wfVisibleRowBwMhz.size() != visibleHeight
        || m_wfVisibleSupplementalCenterMhz.size() != visibleHeight
        || m_wfVisibleSupplementalBwMhz.size() != visibleHeight) {
        resetVisibleWaterfallFrequencyFrames(m_centerMhz, m_bandwidthMhz);
    }

    // Store center as an offset from a nearby double-precision reference.
    // Sending absolute MHz as float would lose fine tuning precision at
    // VHF/UHF frequencies even though the per-row metadata texture is float32.
    m_wfFrameReferenceCenterMhz = m_centerMhz;
    m_wfFrameUpload.resize(uploadHeight * 4);
    for (int row = 0; row < uploadHeight; ++row) {
        const bool visibleRow = row < visibleHeight;
        const double centerMhz = visibleRow
            ? m_wfVisibleRowCenterMhz[row]
            : m_centerMhz;
        const double bandwidthMhz = visibleRow
            ? m_wfVisibleRowBwMhz[row]
            : m_bandwidthMhz;
        const double supplementalCenterMhz = visibleRow
            ? m_wfVisibleSupplementalCenterMhz[row]
            : 0.0;
        const double supplementalBandwidthMhz = visibleRow
            ? m_wfVisibleSupplementalBwMhz[row]
            : 0.0;
        m_wfFrameUpload[row * 4] = static_cast<float>(
            centerMhz - m_wfFrameReferenceCenterMhz);
        m_wfFrameUpload[row * 4 + 1] = static_cast<float>(bandwidthMhz);
        m_wfFrameUpload[row * 4 + 2] = static_cast<float>(
            supplementalCenterMhz > 0.0
                ? supplementalCenterMhz - m_wfFrameReferenceCenterMhz
                : 0.0);
        m_wfFrameUpload[row * 4 + 3] =
            static_cast<float>(supplementalBandwidthMhz);
    }
}
#endif

void SpectrumWidget::rebuildWaterfallViewport()
{
    rebuildWaterfallViewportForFrame(m_centerMhz, m_bandwidthMhz);
}

void SpectrumWidget::rebuildDssViewportFromHistory()
{
    // Effective (cropped) bandwidth -- rebuildDssViewportFromHistoryForFrame()
    // is a pure pass-through with no crop of its own; each caller supplies
    // whatever it already knows is correct for its own situation.
    rebuildDssViewportFromHistoryForFrame(m_centerMhz, effectiveBandwidthMhz());
}

void SpectrumWidget::rebuildDssViewportFromHistoryForFrame(double centerMhz,
                                                           double bandwidthMhz)
{
    if (m_dss.historyCapacityRows() <= 0) {
        return;   // 3D keeps no history: the surface stays live
    }
    m_dss.rebuildVisibleFromHistory(m_wfHistoryOffsetRows,
                                    centerMhz, bandwidthMhz,
                                    dssHistoryFallbackDbm());
    resetDssUploadState();
}

quint64 SpectrumWidget::waterfallPaletteToken() const
{
    // Identifies the exact LUT waterfallHistoryColorLut() would build right
    // now: the selected scheme plus the theme generation behind it, because a
    // theme reload rewrites the gradient stops of every preset (#3122).
    // Asking through wfSchemeStops() forces the lazy first fill, so a token
    // taken before the first paint is not the pre-init generation.
    int stopCount = 0;
    (void)wfSchemeStops(m_wfColorScheme, stopCount);
    return (wfStopsCacheGeneration() << 8)
        | static_cast<quint64>(static_cast<int>(m_wfColorScheme));
}

void SpectrumWidget::paintWaterfallRowsFromHistory(
    double centerMhz,
    double bandwidthMhz,
    int writeRowOrigin,
    WaterfallPipelineMode pipelineMode)
{
    // The single loop that repaints visible rows from retained intensity, so the
    // frame bookkeeping (#3578, #3668, #4081) lives in one place. writeRowOrigin:
    // 0 for a pan/resize rebuild, live m_wfWriteRow for a palette recolour.
    // pipelineMode: Legacy flattens rows into the destination frame;
    // RowFrequencyFrames keeps native pixels and per-row frames for the shader.
    const int height = m_waterfall.height();
    if (height <= 0 || !m_waterfallHistory.isConfigured()) {
        return;
    }
    if (m_wfVisibleRowCenterMhz.size() != height
        || m_wfVisibleRowBwMhz.size() != height
        || m_wfVisibleSupplementalCenterMhz.size() != height
        || m_wfVisibleSupplementalBwMhz.size() != height) {
        resetVisibleWaterfallFrequencyFrames(centerMhz, bandwidthMhz);
    }

    m_wfVisibleTimeRows = QVector<WaterfallTimeRow>(height);
    const int w = m_waterfall.width();
    const bool haveFrames = m_wfHistoryRowCenterMhz.size()
        == m_waterfallHistory.capacityRows();
    const bool haveSupplementalFrames =
        m_wfHistorySupplementalCenterMhz.size()
            == m_waterfallHistory.capacityRows()
        && m_wfHistorySupplementalBwMhz.size()
            == m_waterfallHistory.capacityRows();
    // Every other writer of the supplemental image requires an exact size
    // match (appendVisibleRow, the upload path's supplementalTextureReady);
    // scanLine() on a stale smaller image would be a heap overflow, not a
    // wrong pixel.
    const bool supplementalWritable =
        m_waterfallSupplemental.size() == m_waterfall.size();
    const FrequencyFrame viewportFrame{centerMhz, bandwidthMhz};
    const std::array<QRgb, 256> colorLut = waterfallHistoryColorLut();
    const bool valueRows = m_waterfallHistory.format()
        == WaterfallHistoryBuffer::Format::Value16;
    const QVector<QRgb> valuePalette =
        valueRows ? waterfallValuePalette() : QVector<QRgb>{};
    if (valueRows) {
        m_wfVisibleValues.ensure(w, height);
    }
    for (int age = 0; age < height; ++age) {
        const int rowIndex = historyRowIndexForAge(
            m_wfHistoryOffsetRows + age);
        if (rowIndex < 0) {
            break;
        }

        const quint8* src = m_waterfallHistory.row(rowIndex);
        const quint16* valueSrc = m_waterfallHistory.valueRow(rowIndex);
        if (!src && !valueSrc) {
            continue;
        }

        const int destinationRow =
            waterfallVisibleRowForAge(writeRowOrigin, age, height);
        const int previousIndex = historyRowIndexForAge(m_wfHistoryOffsetRows + age + 1);
        m_wfVisibleTimeRows[destinationRow] = {
            m_wfHistoryTimestamps.value(rowIndex),
            m_wfHistoryTimestamps.value(previousIndex)};
        auto* dst = reinterpret_cast<QRgb*>(
            m_waterfall.scanLine(destinationRow));
        // With no stamped frames the rows carry no capture information at all,
        // so fall back to the widget's live frame — NOT the destination frame.
        // The two differ mid-pan, and treating an unstamped row as already
        // being in the destination frame would skip the remap it needs.
        const double rowCenter = haveFrames
            ? m_wfHistoryRowCenterMhz[rowIndex] : m_centerMhz;
        const double rowBw = haveFrames
            ? m_wfHistoryRowBwMhz[rowIndex] : m_bandwidthMhz;
        const quint8* supplementalSrc =
            m_waterfallSupplementalHistory.row(rowIndex);
        const double supplementalCenter = haveSupplementalFrames
            ? m_wfHistorySupplementalCenterMhz[rowIndex] : 0.0;
        const double supplementalBw = haveSupplementalFrames
            ? m_wfHistorySupplementalBwMhz[rowIndex] : 0.0;
        const WaterfallPaletteRecolorPlan recolorPlan =
            waterfallPaletteRecolorPlan(
                pipelineMode,
                FrequencyFrame{rowCenter, rowBw},
                FrequencyFrame{supplementalCenter, supplementalBw},
                viewportFrame);
        bool wroteSupplemental = false;
        if (valueSrc) {
            const WaterfallValue::RowScale scale =
                m_wfHistoryRowScales.value(rowIndex);
            const WaterfallValue::CodeWindow window = waterfallValueWindow(scale);
            const quint16* supplementalValueSrc =
                m_waterfallSupplementalHistory.valueRow(rowIndex);
            quint16* valueDst = m_wfVisibleValues.primaryRow(destinationRow);
            if (recolorPlan.retainNativeFrames) {
                std::copy_n(valueSrc, w, valueDst);
                if (supplementalValueSrc
                    && recolorPlan.supplementalFrame.isValid()
                    && supplementalWritable) {
                    std::copy_n(supplementalValueSrc, w,
                                m_wfVisibleValues.supplementalRow(destinationRow));
                    WaterfallValue::colorizeRow(
                        reinterpret_cast<QRgb*>(
                            m_waterfallSupplemental.scanLine(destinationRow)),
                        supplementalValueSrc, w, window, valuePalette);
                    wroteSupplemental = true;
                }
            } else {
                remapHistoryRowInto(valueDst, valueSrc, w, std::identity{},
                                    rowCenter, rowBw,
                                    centerMhz, bandwidthMhz,
                                    m_kiwiSdrWaterfallActive,
                                    supplementalValueSrc,
                                    supplementalCenter, supplementalBw);
            }
            WaterfallValue::colorizeRow(dst, valueDst, w, window, valuePalette);
            m_wfVisibleValues.scales[destinationRow] = scale;
        } else if (recolorPlan.retainNativeFrames) {
            colorizeHistoryRowInto(dst, src, w, colorLut);
            if (supplementalSrc
                && recolorPlan.supplementalFrame.isValid()
                && supplementalWritable) {
                auto* supplementalDst = reinterpret_cast<QRgb*>(
                    m_waterfallSupplemental.scanLine(destinationRow));
                colorizeHistoryRowInto(
                    supplementalDst, supplementalSrc, w, colorLut);
                wroteSupplemental = true;
            }
        } else {
            remapHistoryRowInto(dst, src, w,
                                [&colorLut](quint8 level) {
                                    return colorLut[level];
                                },
                                rowCenter, rowBw,
                                centerMhz, bandwidthMhz,
                                m_kiwiSdrWaterfallActive,
                                supplementalSrc,
                                supplementalCenter, supplementalBw);
        }

        // Label the pixels that were actually written. Claiming supplemental
        // coverage the image does not hold sends the shader sampling rows the
        // fill() above left at the palette floor.
        m_wfVisibleRowCenterMhz[destinationRow] =
            recolorPlan.primaryFrame.centerMhz;
        m_wfVisibleRowBwMhz[destinationRow] =
            recolorPlan.primaryFrame.bandwidthMhz;
        m_wfVisibleSupplementalCenterMhz[destinationRow] =
            wroteSupplemental ? recolorPlan.supplementalFrame.centerMhz : 0.0;
        m_wfVisibleSupplementalBwMhz[destinationRow] =
            wroteSupplemental ? recolorPlan.supplementalFrame.bandwidthMhz
                              : 0.0;
    }
}

void SpectrumWidget::recolorWaterfallViewport()
{
    if (m_frequencyPreviewActive) {
        m_waterfallPaletteRefreshPending = true;
        return;
    }

    // Claim the palette before the early-outs: once the refresh is serviced
    // the visible rows are at the current palette either way — recoloured
    // below, or empty because there is nothing to recolour. Leaving the stamp
    // stale here would re-arm the stream-restore check on every parked row.
    m_waterfallPaletteRefreshPending = false;
    m_wfVisiblePaletteToken = waterfallPaletteToken();
    if (m_waterfall.isNull() || !m_waterfallHistory.isConfigured()) {
        return;
    }

    const int height = m_waterfall.height();
    if (height <= 0) {
        return;
    }

    m_wfHistoryOffsetRows = std::clamp(
        m_wfHistoryOffsetRows, 0, maxWaterfallHistoryOffsetRows());

    // Rebuild only the already-visible images from the retained,
    // palette-independent history. Keep the current visible ring
    // position and scroll clock intact so a palette change cannot move the
    // waterfall while it is live or paused.
    m_waterfall.fill(waterfallFloorRgb());
    if (!m_waterfallSupplemental.isNull()) {
        m_waterfallSupplemental.fill(waterfallFloorRgb());
    }
    m_wfVisibleValues.blank();
    // Effective (cropped) bandwidth -- see rebuildWaterfallViewportForFrame()'s
    // matching comment; this function doesn't route through it.
    const double effectiveBw = effectiveBandwidthMhz();
    resetVisibleWaterfallFrequencyFrames(m_centerMhz, effectiveBw);

#ifdef AETHER_GPU_SPECTRUM
    const WaterfallPipelineMode pipelineMode = m_wfPipelineMode;
#else
    constexpr WaterfallPipelineMode pipelineMode =
        WaterfallPipelineMode::Legacy;
#endif
    paintWaterfallRowsFromHistory(m_centerMhz, effectiveBw,
                                  m_wfWriteRow, pipelineMode);

#ifdef AETHER_GPU_SPECTRUM
    // The image changed in every physical row, so an incremental upload would
    // be both more complicated and slower than the existing full-upload path.
    m_wfTexFullUpload = true;
#endif
    if (PerfTelemetry::instance().enabled()) {
        PerfTelemetry::instance().recordWaterfallRebuild();
    }
    if (!m_wfLive) {
        rebuildDssViewportFromHistory();
    }
    // Self-sufficient, like rebuildWaterfallViewportForFrame(). Two of the
    // four callers (the stream restore, clearFrequencyPreview()) do not
    // repaint afterwards, and relying on the caller is how a recolour that
    // ran silently ends up on screen a frame late — or not until the next
    // unrelated update().
    update();
}

void SpectrumWidget::rebuildWaterfallViewportForFrame(double centerMhz,
                                                      double bandwidthMhz)
{
    if (m_frequencyPreviewActive) {
        ++m_frequencyPreviewSuppressedViewportRebuilds;
        return;
    }
    if (m_waterfall.isNull()) {
        return;
    }

    // Callers pass the true on-screen bandwidth (whatever that call site's
    // own "current"/"target" frame is); narrow it here, once, for every
    // downstream consumer below (resetVisibleWaterfallFrequencyFrames(),
    // paintWaterfallRowsFromHistory() -> remapHistoryRowInto()) so the
    // pixel layout matches mhzToX()/xToMhz()'s effectiveBandwidthMhz().
    if (panEdgeCropActive()) {
        bandwidthMhz *= (1.0 - 2.0 * kEdgeTaperFraction);
    }

    m_wfHistoryOffsetRows = std::clamp(m_wfHistoryOffsetRows, 0, maxWaterfallHistoryOffsetRows());
    m_waterfall.fill(waterfallFloorRgb());
    if (!m_waterfallSupplemental.isNull()) {
        m_waterfallSupplemental.fill(waterfallFloorRgb());
    }
    m_wfVisibleValues.blank();
    m_wfWriteRow = 0;
    m_wfVisibleTimeRows = QVector<WaterfallTimeRow>(m_waterfall.height());
    resetVisibleWaterfallFrequencyFrames(centerMhz, bandwidthMhz);
    m_wfVisiblePaletteToken = waterfallPaletteToken();

    if (!m_waterfallHistory.isConfigured()) {
        update();
        return;
    }

    // The ring was just re-laid out from scanline 0, so there is no native row
    // ordering left to preserve: every row is flattened into the destination
    // frame and labelled with it (what resetVisibleWaterfallFrequencyFrames
    // above already wrote).
    paintWaterfallRowsFromHistory(centerMhz, bandwidthMhz,
                                  /*writeRowOrigin=*/0,
                                  WaterfallPipelineMode::Legacy);

#ifdef AETHER_GPU_SPECTRUM
    m_wfTexFullUpload = true;
#endif
    if (PerfTelemetry::instance().enabled())
        PerfTelemetry::instance().recordWaterfallRebuild();
    if (!m_wfLive) {
        rebuildDssViewportFromHistoryForFrame(centerMhz, bandwidthMhz);
    }
    update();
}

void SpectrumWidget::setWaterfallLive(bool live)
{
    if (m_wfLive == live) {
        return;
    }
    if (live) {
        m_wfHistoryOffsetRows = 0;
    }
    stopWaterfallScrollAnimation();
    m_wfLive = live;
    rebuildWaterfallViewport();
    rebuildDssViewportFromHistory();
    markStaticOverlayDirty("waterfallLive");
}

void SpectrumWidget::startWaterfallScrollAnimation(float distanceRows)
{
    if (!m_wfLive || !m_waterfallWriteVisible || m_waterfall.isNull()
        || !std::isfinite(distanceRows) || distanceRows <= 0.0f) {
        stopWaterfallScrollAnimation();
        return;
    }

    m_waterfallScrollDistanceRows = distanceRows;
    m_waterfallScrollClock.restart();
    if (m_waterfallScrollTimer && !m_waterfallScrollTimer->isActive()) {
        m_waterfallScrollTimer->start();
    }
}

void SpectrumWidget::stopWaterfallScrollAnimation()
{
    if (m_waterfallScrollTimer) {
        m_waterfallScrollTimer->stop();
    }
    m_waterfallScrollClock.invalidate();
    m_waterfallScrollDistanceRows = 1.0f;
}

float SpectrumWidget::waterfallScrollProgressRows() const
{
    if (!m_wfLive || !m_waterfallWriteVisible
        || !m_waterfallScrollClock.isValid()) {
        return 0.0f;
    }
    return AetherSDR::waterfallScrollProgressRows(
        m_waterfallScrollClock.elapsed(), waterfallPresentationMsPerRow(),
        m_waterfallScrollDistanceRows);
}

float SpectrumWidget::waterfallPresentationMsPerRow() const
{
    const auto cadence =
        m_kiwiWaterfallCadenceByProfile.constFind(m_kiwiSdrWaterfallProfileId);
    return selectedWaterfallMsPerRow(
        m_kiwiSdrWaterfallActive,
        m_wfMsPerRow,
        cadence != m_kiwiWaterfallCadenceByProfile.constEnd()
            ? &cadence.value() : nullptr);
}

float SpectrumWidget::waterfallTimeScaleMsPerRow() const
{
    const auto anchor =
        m_kiwiTimeScaleAnchorsByProfile.constFind(m_kiwiSdrWaterfallProfileId);
    return selectedWaterfallTimeScaleMsPerRow(
        m_kiwiSdrWaterfallActive,
        m_wfMsPerRow,
        anchor != m_kiwiTimeScaleAnchorsByProfile.constEnd()
            ? &anchor.value() : nullptr);
}

void SpectrumWidget::observeKiwiSdrWaterfallCadence(qint64 rowTimestampMs)
{
    ObservedWaterfallCadence& cadence =
        m_kiwiWaterfallCadenceByProfile[m_kiwiSdrWaterfallProfileId];
    StablePresentationAnchor& timeScaleAnchor =
        m_kiwiTimeScaleAnchorsByProfile[m_kiwiSdrWaterfallProfileId];
    observeWaterfallCadenceAndTimeScale(
        cadence, timeScaleAnchor, rowTimestampMs);
}

bool SpectrumWidget::flexDssFftScaleSettling() const
{
    return dssFftScaleSettleActive(
        QDateTime::currentMSecsSinceEpoch(),
        m_flexDssFftScaleSettlingUntilMs);
}

void SpectrumWidget::handleWaterfallFrequencyFrameChange(double oldCenterMhz,
                                                         double oldBandwidthMhz,
                                                         double newCenterMhz,
                                                         double newBandwidthMhz)
{
    const bool originalKiwiActive = m_kiwiSdrWaterfallActive;

    auto reprojectStream = [this, oldCenterMhz, oldBandwidthMhz,
                            newCenterMhz, newBandwidthMhz](bool kiwiStream) {
        const bool visibleStream = beginWaterfallStreamWrite(kiwiStream);
        auto restoreStream = qScopeGuard([&] {
            endWaterfallStreamWrite(kiwiStream, visibleStream);
        });
        // Resolve after selecting the stream: the diagnostic dual-stream pass
        // must not apply the visible stream's crop to its inactive sibling.
        // reprojectWaterfall() crops internally; DSS takes effective frames.
        const double effOldDssBw = panDisplayBandwidthMhz(
            oldBandwidthMhz, panEdgeCropActive());
        const double effNewDssBw = panDisplayBandwidthMhz(
            newBandwidthMhz, panEdgeCropActive());
        if (kiwiStream) {
            m_kiwiSdrLastWaterfallBins.clear();
        }
        reprojectWaterfall(oldCenterMhz, oldBandwidthMhz,
                           newCenterMhz, newBandwidthMhz);
        const float dssFallback = kiwiStream
            ? kKiwiSdrWaterfallMinDbm
            : m_refLevel - m_dynamicRange;
        if (m_wfLive || m_dss.historyRowCount() <= 0) {
            m_dss.reprojectFrequencyFrame(oldCenterMhz, effOldDssBw,
                                          newCenterMhz, effNewDssBw,
                                          dssFallback,
                                          !kiwiStream);
        } else {
            rebuildDssViewportFromHistoryForFrame(newCenterMhz, effNewDssBw);
        }
        resetDssUploadState();
    };

    // Reproject only the active stream: the inactive one is off screen, and the
    // stream-state save/restore leaves m_waterfall COW-shared, costing a full
    // image deep copy (60-80 ms on high-res displays) per pan step. The inactive
    // stream is remapped when it next becomes visible (setKiwiSdrWaterfallActive);
    // rows carry their own capture frame (#3578). AETHER_WF_KIWI_ALWAYS=1 forces
    // the double pass for A/B checks.
    static const bool kiwiAlways = qEnvironmentVariableIsSet("AETHER_WF_KIWI_ALWAYS");
    if (kiwiAlways) {
        reprojectStream(false);
        reprojectStream(true);
        if (m_kiwiSdrWaterfallActive != originalKiwiActive) {
            saveCurrentWaterfallStreamState();
            m_kiwiSdrWaterfallActive = originalKiwiActive;
            restoreCurrentWaterfallStreamState();
        }
    } else {
        reprojectStream(m_kiwiSdrWaterfallActive);
    }
}

void SpectrumWidget::applyWaterfallViewFrameChange(double oldCenterMhz,
                                                   double oldBandwidthMhz,
                                                   double newCenterMhz,
                                                   double newBandwidthMhz)
{
#ifdef AETHER_GPU_SPECTRUM
    const bool dssMeshReady = m_dssMeshReady;
#else
    constexpr bool dssMeshReady = false;
#endif
    switch (waterfallViewFrameAction(
                waterfallRowFramesReady(),
                m_spectrumRenderMode == SpectrumRenderMode::Mode3D,
                dssMeshReady, m_wfLive, m_dss.historyRowCount() > 0)) {
    case WaterfallViewFrameAction::Reproject:
        handleWaterfallFrequencyFrameChange(oldCenterMhz, oldBandwidthMhz,
                                            newCenterMhz, newBandwidthMhz);
        break;
    case WaterfallViewFrameAction::RebuildDssHistory: {
        // Effective (cropped) bandwidth -- see rebuildDssViewportFromHistory()'s
        // matching comment; newBandwidthMhz is a raw target here.
        const double effNewBw = panEdgeCropActive()
            ? newBandwidthMhz * (1.0 - 2.0 * kEdgeTaperFraction)
            : newBandwidthMhz;
        rebuildDssViewportFromHistoryForFrame(newCenterMhz, effNewBw);
        break;
    }
    case WaterfallViewFrameAction::None:
        break;
    }
}

bool SpectrumWidget::frequencyPreviewAvailable() const
{
#ifdef AETHER_GPU_SPECTRUM
    // The 3D cached-image fallback cannot transform its horizontal sampling;
    // keep its existing exact CPU path. The preferred height-map mesh and the
    // normal 2D waterfall both have the preview uniforms.
    return waterfallGpuFrequencyPreviewRequested()
        && m_wfPipelineMode == WaterfallPipelineMode::RowFrequencyFrames
        && m_wfFrameTexReady
        && (m_spectrumRenderMode != SpectrumRenderMode::Mode3D || m_dssMeshReady);
#else
    return false;
#endif
}

bool SpectrumWidget::updateFrequencyPreview(double oldCenterMhz,
                                            double oldBandwidthMhz,
                                            double newCenterMhz,
                                            double newBandwidthMhz)
{
    if (!frequencyPreviewAvailable()
        || !std::isfinite(oldCenterMhz) || !std::isfinite(oldBandwidthMhz)
        || !std::isfinite(newCenterMhz) || !std::isfinite(newBandwidthMhz)
        || oldBandwidthMhz <= 0.0 || newBandwidthMhz <= 0.0) {
        return false;
    }

    if (!m_frequencyPreviewActive) {
        if (mhzNearlyEqual(oldCenterMhz, newCenterMhz)
            && mhzNearlyEqual(oldBandwidthMhz, newBandwidthMhz)) {
            return false;
        }
        m_frequencyPreviewBaseCenterMhz = oldCenterMhz;
        m_frequencyPreviewBaseBandwidthMhz = oldBandwidthMhz;
        // Only a pending frequency repaint rasterizes the markers at the
        // new center. A scale-only repaint keeps the old marker texture.
        bool overlayDirty = false;
#ifdef AETHER_GPU_SPECTRUM
        // The preview stretches the marker texture but not the flags, so a
        // passband cut out around one would drift off it. Draw it whole once.
        if (m_passbandCutByFlag) {
            m_overlayFrequencyDirty = true;
        }
        overlayDirty = m_overlayFrequencyDirty;
#endif
        m_frequencyPreviewOverlayBaseCenterMhz = overlayDirty
            ? newCenterMhz : oldCenterMhz;
        m_frequencyPreviewOverlayBaseBandwidthMhz = overlayDirty
            ? newBandwidthMhz : oldBandwidthMhz;
        m_frequencyPreviewActive = true;
    }

    m_frequencyPreviewTargetCenterMhz = newCenterMhz;
    m_frequencyPreviewTargetBandwidthMhz = newBandwidthMhz;
    ++m_frequencyPreviewUpdateCount;
    return true;
}

void SpectrumWidget::scheduleFrequencyPreviewFrame()
{
    // The drag-start QPainter overlay remains resident on the GPU. The preview
    // shader remaps its frequency-canvas pixels alongside the waterfall/3D
    // data, avoiding two full-widget rasterizations and texture uploads for
    // every input frame. commitFrequencyPreview() lands one exact CPU overlay.
#ifdef AETHER_GPU_SPECTRUM
    if (!m_ovPreviewPipeline || !m_ovPreviewSrb || !m_ovPreviewUbo) {
        markOverlayDirty("frequencyPreviewFallback", false);
    } else {
        // Unlike the full marker/chrome textures, this is only a narrow strip.
        // Repaint it at presentation cadence so its labels remain exact while
        // the frequency marker layer moves entirely on the GPU.
        m_frequencyScalePreviewNeedsUpload = true;
    }
#endif
    coalescedUpdate();
}

void SpectrumWidget::commitFrequencyPreview()
{
    if (!m_frequencyPreviewActive) {
        return;
    }

    const double baseCenterMhz = m_frequencyPreviewBaseCenterMhz;
    const double baseBandwidthMhz = m_frequencyPreviewBaseBandwidthMhz;
    const double targetCenterMhz = m_frequencyPreviewTargetCenterMhz;
    const double targetBandwidthMhz = m_frequencyPreviewTargetBandwidthMhz;

    // Both waterfall and live 3D rows retain their own frequency frames. The
    // shaders are already exact at the target center/bandwidth, so release must
    // not destructively reproject the live rings. Keeping those native frames
    // also preserves the wider waterfall-tile fallback attached to 3D rows.
    m_frequencyPreviewActive = false;
    QElapsedTimer timer;
    timer.start();
    applyWaterfallViewFrameChange(baseCenterMhz, baseBandwidthMhz,
                                  targetCenterMhz, targetBandwidthMhz);
    m_frequencyPreviewCommitLastNs = timer.nsecsElapsed();
    m_frequencyPreviewCommitMaxNs = std::max(
        m_frequencyPreviewCommitMaxNs, m_frequencyPreviewCommitLastNs);
    ++m_frequencyPreviewCommitCount;

    m_frequencyPreviewBaseCenterMhz = targetCenterMhz;
    m_frequencyPreviewBaseBandwidthMhz = targetBandwidthMhz;
    m_frequencyPreviewTargetCenterMhz = targetCenterMhz;
    m_frequencyPreviewTargetBandwidthMhz = targetBandwidthMhz;
    m_frequencyPreviewOverlayBaseCenterMhz = targetCenterMhz;
    m_frequencyPreviewOverlayBaseBandwidthMhz = targetBandwidthMhz;
#ifdef AETHER_GPU_SPECTRUM
    m_frequencyScalePreviewNeedsUpload = false;
#endif
    if (m_waterfallPaletteRefreshPending) {
        recolorWaterfallViewport();
    }
    ++m_frequencyPreviewOverlayCommitRefreshCount;
    ++m_panStats.previewOverlayCommitRefreshes;
    markOverlayDirty("frequencyPreviewCommit", false);
    coalescedUpdate();
}

void SpectrumWidget::clearFrequencyPreview()
{
    const bool paletteRefreshPending = m_waterfallPaletteRefreshPending;
    m_frequencyPreviewActive = false;
    m_frequencyPreviewBaseCenterMhz = m_centerMhz;
    m_frequencyPreviewBaseBandwidthMhz = m_bandwidthMhz;
    m_frequencyPreviewTargetCenterMhz = m_centerMhz;
    m_frequencyPreviewTargetBandwidthMhz = m_bandwidthMhz;
    m_frequencyPreviewOverlayBaseCenterMhz = m_centerMhz;
    m_frequencyPreviewOverlayBaseBandwidthMhz = m_bandwidthMhz;
#ifdef AETHER_GPU_SPECTRUM
    m_frequencyScalePreviewNeedsUpload = false;
    // The preview may have drawn the passbands without the flag cutouts.
    m_overlayFrequencyDirty = true;
#endif
    // m_frequencyPreviewActive has two exits — commitFrequencyPreview() lands
    // the preview, this abandons it — and a deferred palette refresh has to
    // drain through both. Leaving it armed here loses a Scheme change made
    // during a drag that ends in an automation reset or a clearDisplay(),
    // and leaves the flag set for the next preview to inherit.
    if (paletteRefreshPending) {
        recolorWaterfallViewport();
    }
}

void SpectrumWidget::requestFrequencyRangeChange(double centerMhz,
                                                 double bandwidthMhz,
                                                 bool force)
{
    if (!std::isfinite(centerMhz) || !std::isfinite(bandwidthMhz)
        || centerMhz <= 0.0 || bandwidthMhz <= 0.0) {
        return;
    }

    const bool due = !m_frequencyRangeCommandClock.isValid()
        || m_frequencyRangeCommandClock.elapsed() >= kFrequencyRangeCommandMs;
    const std::optional<FrequencyRangeCommand> command =
        m_frequencyRangeCommandThrottle.request(
            FrequencyRangeCommand{centerMhz, bandwidthMhz}, due, force);
    if (command.has_value()) {
        if (m_frequencyRangeCommandTimer) {
            m_frequencyRangeCommandTimer->stop();
        }
        m_frequencyRangeCommandClock.restart();
        ++m_frequencyRangeCommandCount;
        emit frequencyRangeChangeRequested(command->centerMhz,
                                           command->bandwidthMhz);
        return;
    }

    if (m_frequencyRangeCommandTimer
        && !m_frequencyRangeCommandTimer->isActive()) {
        const int remainingMs = std::max(
            1, kFrequencyRangeCommandMs
                - static_cast<int>(m_frequencyRangeCommandClock.elapsed()));
        m_frequencyRangeCommandTimer->start(remainingMs);
    }
}

int SpectrumWidget::waterfallStripWidth() const
{
    return m_wfLive ? DBM_STRIP_W : 72;
}

QRect SpectrumWidget::waterfallTimeScaleRect(const QRect& wfRect) const
{
    const int stripWidth = waterfallStripWidth();
    const int stripX = wfRect.right() - stripWidth + 1;
    return QRect(stripX, wfRect.top(), stripWidth, wfRect.height());
}

QRect SpectrumWidget::waterfallLiveButtonRect(const QRect& wfRect) const
{
    // No LIVE badge with scrollback off: the waterfall is always live.
    if (!m_wfScrollback.enabled) {
        return {};
    }
    const QRect strip = waterfallTimeScaleRect(wfRect);
    const int buttonW = 32;
    const int buttonH = 16;
    const int buttonX = strip.right() - buttonW - 2;
    const int buttonY = wfRect.top() - freqScaleH() + 2;
    return QRect(buttonX, buttonY, buttonW, buttonH);
}

// ─────────────────────────────────────────────────────────────────────────────

void SpectrumWidget::clearDisplay()
{
    if (m_panGeometryConfirmationRequired) { cancelPanGeometryRequests(); }
    clearFrequencyPreview();
    m_bins.clear();
    m_smoothed.clear();
    m_traceCapture.clear();
    clearWaterfallRows();
    m_hasNativeWaterfall = false;
    m_lastNativeTileMs = 0;
    m_waterfallFallbackActive = false;
    m_nextFallbackWaterfallRowMs = 0;
    const int graceMs = nativeWaterfallFallbackHoldMs(waterfallFallbackIntervalMs());
    m_nativeWaterfallFallbackHoldUntilMs = QDateTime::currentMSecsSinceEpoch() + graceMs;
    markOverlayDirty("clearDisplay");
}

void SpectrumWidget::clearCurrentWaterfallRows()
{
    m_wfVisibleTimeRows = QVector<WaterfallTimeRow>(m_waterfall.height());
    m_wfIncomingTimestampMs = 0;
    if (!m_waterfall.isNull()) {
        m_waterfall.fill(waterfallFloorRgb());
    }
    if (!m_waterfallSupplemental.isNull()) {
        m_waterfallSupplemental.fill(waterfallFloorRgb());
    }
    m_wfVisibleValues.blank();
    if (m_waterfallHistory.isConfigured()) {
        m_waterfallHistory.discardRows();
    }
    if (m_waterfallSupplementalHistory.isConfigured()) {
        m_waterfallSupplementalHistory.discardRows();
    }
    std::fill(m_wfHistoryTimestamps.begin(), m_wfHistoryTimestamps.end(), 0);
    std::fill(m_wfHistoryRowCenterMhz.begin(), m_wfHistoryRowCenterMhz.end(), 0.0);
    std::fill(m_wfHistoryRowBwMhz.begin(), m_wfHistoryRowBwMhz.end(), 0.0);
    std::fill(m_wfHistorySupplementalCenterMhz.begin(),
              m_wfHistorySupplementalCenterMhz.end(), 0.0);
    std::fill(m_wfHistorySupplementalBwMhz.begin(),
              m_wfHistorySupplementalBwMhz.end(), 0.0);
    m_wfHistoryRowScales.fill(WaterfallValue::RowScale{});
    m_wfWriteRow = 0;
    resetVisibleWaterfallFrequencyFrames(m_centerMhz, m_bandwidthMhz);
    m_wfHistoryWriteRow = 0;
    m_wfHistoryRowCount = 0;
    m_wfHistoryOffsetRows = 0;
    m_waterfallPaletteRefreshPending = false;
    // Cleared rows carry no palette, so they are trivially current.
    m_wfVisiblePaletteToken = waterfallPaletteToken();
    m_wfLive = true;
    m_wfRowsSinceRateChange = 0;
    m_wfTimeScaleDriftSamples = 0;
    m_prevTileLevels.clear();
    resetWfBlankerState();
    m_kiwiSdrFftTrace.clear();
    m_kiwiSdrFftFallbackSeedMask.clear();
    m_kiwiSdrLastWaterfallBins.clear();
    m_kiwiSdrLastWaterfallCenterMhz = 0.0;
    m_kiwiSdrLastWaterfallBandwidthMhz = 0.0;
    m_kiwiSdrLastWaterfallFrameValid = false;
    m_kiwiSdrFftTraceFloorDbm = -1000.0f;
    m_kiwiSdrFftTraceFloorValid = false;
    m_dss.clear();
    resetDssUploadState();
#ifdef AETHER_GPU_SPECTRUM
    m_wfTexFullUpload = true;
#endif
}

void SpectrumWidget::resetKiwiSdrWaterfallDisplayRange()
{
    const KiwiSdrProtocol::WaterfallDisplayRange range =
        KiwiSdrProtocol::defaultWaterfallDisplayRange(0, 0, 0);
    m_kiwiSdrDisplayFloorDbm = range.minDbm;
    m_kiwiSdrDisplayCeilDbm = range.maxDbm;
    m_kiwiSdrDisplayRangeValid = false;
    m_kiwiSdrDisplayRangeAutoRange = false;
}

void SpectrumWidget::resetCurrentWaterfallRowsForSize(
    const QSize& waterfallSize,
    const QSize& historySize)
{
    if (!waterfallSize.isEmpty()) {
        m_waterfall = QImage(waterfallSize, QImage::Format_RGB32);
        m_waterfallSupplemental =
            QImage(waterfallSize, QImage::Format_RGB32);
        m_waterfallStreamSizeHint = waterfallSize;
    } else {
        m_waterfall = QImage();
        m_waterfallSupplemental = QImage();
        m_waterfallStreamSizeHint = QSize();
    }

    QSize desiredHistorySize = m_waterfallWriteVisible ? historySize : QSize{};
    if (m_waterfallWriteVisible
        && desiredHistorySize.isEmpty() && !waterfallSize.isEmpty()) {
        desiredHistorySize =
            QSize(waterfallSize.width(), waterfallHistoryCapacityRows());
    }
    if (!desiredHistorySize.isEmpty()) {
        const WaterfallHistoryBuffer::Format format = waterfallHistoryFormat();
        m_waterfallHistory.configure(desiredHistorySize.width(),
                                     desiredHistorySize.height(), format);
        m_waterfallSupplementalHistory.configure(
            desiredHistorySize.width(), desiredHistorySize.height(), format);
        m_waterfallHistoryStreamSizeHint = desiredHistorySize;
        m_wfHistoryTimestamps = QVector<qint64>(desiredHistorySize.height(), 0);
        m_wfHistoryRowCenterMhz = QVector<double>(desiredHistorySize.height(), 0.0);
        m_wfHistoryRowBwMhz = QVector<double>(desiredHistorySize.height(), 0.0);
        m_wfHistorySupplementalCenterMhz =
            QVector<double>(desiredHistorySize.height(), 0.0);
        m_wfHistorySupplementalBwMhz =
            QVector<double>(desiredHistorySize.height(), 0.0);
        m_wfHistoryRowScales =
            QVector<WaterfallValue::RowScale>(desiredHistorySize.height());
        m_dss.setHistoryCapacityRows(0);
    } else {
        m_waterfallHistory.reset();
        m_waterfallSupplementalHistory.reset();
        m_waterfallHistoryStreamSizeHint = QSize();
        m_wfHistoryTimestamps.clear();
        m_wfHistoryRowCenterMhz.clear();
        m_wfHistoryRowBwMhz.clear();
        m_wfHistorySupplementalCenterMhz.clear();
        m_wfHistorySupplementalBwMhz.clear();
        m_wfHistoryRowScales.clear();
        m_dss.setHistoryCapacityRows(0);
    }

    clearCurrentWaterfallRows();
}

void SpectrumWidget::clearWaterfallRows()
{
    clearCurrentWaterfallRows();
    resetKiwiSdrWaterfallDisplayRange();
    m_nativeWaterfallState = WaterfallStreamState{};
    m_kiwiWaterfallState = WaterfallStreamState{};
    m_kiwiProfileWaterfallStates.clear();
    m_kiwiTimeScaleAnchorsByProfile.clear();
    m_kiwiDssFloorAnchorsByProfile.clear();
}

SpectrumWidget::WaterfallStreamState& SpectrumWidget::activeKiwiWaterfallState()
{
    if (!m_kiwiSdrWaterfallProfileId.isEmpty()) {
        return m_kiwiProfileWaterfallStates[m_kiwiSdrWaterfallProfileId];
    }
    return m_kiwiWaterfallState;
}

const SpectrumWidget::WaterfallStreamState*
SpectrumWidget::activeKiwiWaterfallStateConst() const
{
    if (!m_kiwiSdrWaterfallProfileId.isEmpty()) {
        auto it = m_kiwiProfileWaterfallStates.constFind(
            m_kiwiSdrWaterfallProfileId);
        return it == m_kiwiProfileWaterfallStates.constEnd()
            ? nullptr
            : &it.value();
    }
    return &m_kiwiWaterfallState;
}

void SpectrumWidget::saveCurrentWaterfallStreamState()
{
    WaterfallStreamState& state = m_kiwiSdrWaterfallActive
        ? activeKiwiWaterfallState()
        : m_nativeWaterfallState;

    if (!m_waterfall.isNull()) {
        m_waterfallStreamSizeHint = m_waterfall.size();
    }
    if (m_waterfallHistory.isConfigured()) {
        m_waterfallHistoryStreamSizeHint = m_waterfallHistory.size();
    }

    // Transfer ownership between the visible stream and saved stream state.
    // Moving the compact history avoids sharing its allocated chunks with the
    // inactive source while keeping source switches allocation-free.
    WaterfallStreamState updated;
    updated.waterfall = std::move(m_waterfall);
    updated.waterfallSupplemental = std::move(m_waterfallSupplemental);
    updated.wfWriteRow = m_wfWriteRow;
    updated.visibleTimeRows = std::move(m_wfVisibleTimeRows);
    updated.visibleRowCenterMhz = std::move(m_wfVisibleRowCenterMhz);
    updated.visibleRowBwMhz = std::move(m_wfVisibleRowBwMhz);
    updated.visibleSupplementalCenterMhz =
        std::move(m_wfVisibleSupplementalCenterMhz);
    updated.visibleSupplementalBwMhz =
        std::move(m_wfVisibleSupplementalBwMhz);
    updated.visibleValues = std::exchange(m_wfVisibleValues, {});
    updated.waterfallHistory = std::move(m_waterfallHistory);
    updated.waterfallSupplementalHistory =
        std::move(m_waterfallSupplementalHistory);
    updated.historyTimestamps = std::move(m_wfHistoryTimestamps);
    updated.historyWriteRow = m_wfHistoryWriteRow;
    updated.historyRowCount = m_wfHistoryRowCount;
    updated.historyOffsetRows = m_wfHistoryOffsetRows;
    updated.historyRowCenterMhz = std::move(m_wfHistoryRowCenterMhz);
    updated.historyRowBwMhz = std::move(m_wfHistoryRowBwMhz);
    updated.historySupplementalCenterMhz =
        std::move(m_wfHistorySupplementalCenterMhz);
    updated.historySupplementalBwMhz =
        std::move(m_wfHistorySupplementalBwMhz);
    updated.historyRowScales = std::move(m_wfHistoryRowScales);
    updated.live = m_wfLive;
    updated.rowsSinceRateChange = m_wfRowsSinceRateChange;
    updated.prevTileLevels = std::move(m_prevTileLevels);
    updated.kiwiFftTrace = std::move(m_kiwiSdrFftTrace);
    updated.kiwiFftFallbackSeedMask = std::move(m_kiwiSdrFftFallbackSeedMask);
    updated.kiwiLastWaterfallBins = std::move(m_kiwiSdrLastWaterfallBins);
    updated.kiwiLastWaterfallCenterMhz = m_kiwiSdrLastWaterfallCenterMhz;
    updated.kiwiLastWaterfallBandwidthMhz = m_kiwiSdrLastWaterfallBandwidthMhz;
    updated.kiwiLastWaterfallFrameValid = m_kiwiSdrLastWaterfallFrameValid;
    if (m_dss.hasData() || m_dss.historyCapacityRows() > 0) {
        *updated.dss = std::move(m_dss);
    } else {
        updated.dss.reset();
        m_dss.clear();
    }
    updated.kiwiDisplayFloorDbm = m_kiwiSdrDisplayFloorDbm;
    updated.kiwiDisplayCeilDbm = m_kiwiSdrDisplayCeilDbm;
    updated.kiwiDisplayRangeValid = m_kiwiSdrDisplayRangeValid;
    updated.kiwiDisplayRangeAutoRange = m_kiwiSdrDisplayRangeAutoRange;
    updated.kiwiFftTraceFloorDbm = m_kiwiSdrFftTraceFloorDbm;
    updated.kiwiFftTraceFloorValid = m_kiwiSdrFftTraceFloorValid;
    updated.visiblePaletteToken = m_wfVisiblePaletteToken;
    updated.valid = !updated.waterfall.isNull();
#ifdef AETHER_GPU_SPECTRUM
    updated.wfTexFullUpload = m_wfTexFullUpload;
    updated.wfLastUploadedRow = m_wfLastUploadedRow;
    updated.dssTexNeedsUpload = m_dssTexNeedsUpload;
    updated.dssLastUploadedGen = m_dssLastUploadedGen;
    updated.dssMeshHeadUploaded = m_dssMeshHeadUploaded;
    updated.dssMeshRowGenUploaded = m_dssMeshRowGenUploaded;
#endif

    state = std::move(updated);
}

void SpectrumWidget::discardRetainedHistory(WaterfallStreamState& state)
{
    state.waterfallHistory.reset();
    state.waterfallSupplementalHistory.reset();
    state.historyTimestamps.clear();
    state.historyWriteRow = 0;
    state.historyRowCount = 0;
    state.historyOffsetRows = 0;
    state.historyRowCenterMhz.clear();
    state.historyRowBwMhz.clear();
    state.historySupplementalCenterMhz.clear();
    state.historySupplementalBwMhz.clear();
    state.historyRowScales.clear();
    state.rowsSinceRateChange = 0;
    state.live = true;
    if (!state.dss.isNull()) {
        state.dss->setHistoryCapacityRows(0);
    }
}

void SpectrumWidget::restoreCurrentWaterfallStreamState()
{
    WaterfallStreamState& state = m_kiwiSdrWaterfallActive
        ? activeKiwiWaterfallState()
        : m_nativeWaterfallState;
    const QSize currentSize = !m_waterfall.isNull()
        ? m_waterfall.size()
        : m_waterfallStreamSizeHint;
    const QSize currentHistorySize = m_waterfallHistory.isConfigured()
        ? m_waterfallHistory.size()
        : m_waterfallHistoryStreamSizeHint;

    const bool stateHasWrongWaterfall =
        !currentSize.isEmpty()
        && (state.waterfall.isNull() || state.waterfall.size() != currentSize);
    const bool stateHasWrongHistory =
        !currentHistorySize.isEmpty()
        && state.waterfallHistory.isConfigured()
        && state.waterfallHistory.size() != currentHistorySize;
    if (!state.valid || stateHasWrongWaterfall || stateHasWrongHistory) {
        const bool restoreKiwiDisplayRange =
            m_kiwiSdrWaterfallActive && state.kiwiDisplayRangeValid;
        const float kiwiDisplayFloorDbm = state.kiwiDisplayFloorDbm;
        const float kiwiDisplayCeilDbm = state.kiwiDisplayCeilDbm;
        const bool kiwiDisplayRangeAutoRange =
            state.kiwiDisplayRangeAutoRange;
        state = WaterfallStreamState{};
        resetCurrentWaterfallRowsForSize(currentSize, currentHistorySize);
        if (m_kiwiSdrWaterfallActive) {
            if (restoreKiwiDisplayRange) {
                m_kiwiSdrDisplayFloorDbm = kiwiDisplayFloorDbm;
                m_kiwiSdrDisplayCeilDbm = kiwiDisplayCeilDbm;
                m_kiwiSdrDisplayRangeValid = true;
                m_kiwiSdrDisplayRangeAutoRange = kiwiDisplayRangeAutoRange;
            } else {
                resetKiwiSdrWaterfallDisplayRange();
            }
        }
        return;
    }

    WaterfallStreamState restored = std::move(state);
    state = WaterfallStreamState{};

    m_waterfall = std::move(restored.waterfall);
    m_waterfallSupplemental =
        std::move(restored.waterfallSupplemental);
    if (m_waterfallSupplemental.size() != m_waterfall.size()) {
        m_waterfallSupplemental =
            QImage(m_waterfall.size(), QImage::Format_RGB32);
        m_waterfallSupplemental.fill(waterfallFloorRgb());
    }
    if (!m_waterfall.isNull()) {
        m_waterfallStreamSizeHint = m_waterfall.size();
    }
    m_wfWriteRow = restored.wfWriteRow;
    // The viewport-size guard above preserves matching timestamp rows. Both
    // marker readers also tolerate a mismatch: drawing skips it and append
    // reinitializes the metadata before writing the next row.
    m_wfVisibleTimeRows = std::move(restored.visibleTimeRows);
    m_wfVisibleRowCenterMhz = std::move(restored.visibleRowCenterMhz);
    m_wfVisibleRowBwMhz = std::move(restored.visibleRowBwMhz);
    m_wfVisibleSupplementalCenterMhz =
        std::move(restored.visibleSupplementalCenterMhz);
    m_wfVisibleSupplementalBwMhz =
        std::move(restored.visibleSupplementalBwMhz);
    if (m_wfVisibleRowCenterMhz.size() != m_waterfall.height()
        || m_wfVisibleRowBwMhz.size() != m_waterfall.height()
        || m_wfVisibleSupplementalCenterMhz.size()
            != m_waterfall.height()
        || m_wfVisibleSupplementalBwMhz.size()
            != m_waterfall.height()) {
        resetVisibleWaterfallFrequencyFrames(m_centerMhz, m_bandwidthMhz);
    }
    m_wfVisibleValues = std::move(restored.visibleValues);
    m_waterfallHistory = std::move(restored.waterfallHistory);
    m_waterfallSupplementalHistory =
        std::move(restored.waterfallSupplementalHistory);
    if (m_waterfallHistory.isConfigured()) {
        m_waterfallHistoryStreamSizeHint = m_waterfallHistory.size();
    }
    m_wfHistoryTimestamps = std::move(restored.historyTimestamps);
    m_wfHistoryWriteRow = restored.historyWriteRow;
    m_wfHistoryRowCount = restored.historyRowCount;
    m_wfHistoryOffsetRows = restored.historyOffsetRows;
    m_wfHistoryRowCenterMhz = std::move(restored.historyRowCenterMhz);
    m_wfHistoryRowBwMhz = std::move(restored.historyRowBwMhz);
    m_wfHistorySupplementalCenterMhz =
        std::move(restored.historySupplementalCenterMhz);
    m_wfHistorySupplementalBwMhz =
        std::move(restored.historySupplementalBwMhz);
    m_wfHistoryRowScales = std::move(restored.historyRowScales);
    m_wfLive = restored.live;
    m_wfRowsSinceRateChange = restored.rowsSinceRateChange;
    m_prevTileLevels = std::move(restored.prevTileLevels);
    m_kiwiSdrFftTrace = std::move(restored.kiwiFftTrace);
    m_kiwiSdrFftFallbackSeedMask = std::move(restored.kiwiFftFallbackSeedMask);
    m_kiwiSdrLastWaterfallBins = std::move(restored.kiwiLastWaterfallBins);
    m_kiwiSdrLastWaterfallCenterMhz = restored.kiwiLastWaterfallCenterMhz;
    m_kiwiSdrLastWaterfallBandwidthMhz = restored.kiwiLastWaterfallBandwidthMhz;
    m_kiwiSdrLastWaterfallFrameValid = restored.kiwiLastWaterfallFrameValid;
    if (!restored.dss.isNull()) {
        m_dss = std::move(*restored.dss);
    } else {
        m_dss = DssRenderer{};
    }
    m_kiwiSdrDisplayFloorDbm = restored.kiwiDisplayFloorDbm;
    m_kiwiSdrDisplayCeilDbm = restored.kiwiDisplayCeilDbm;
    m_kiwiSdrDisplayRangeValid = restored.kiwiDisplayRangeValid;
    m_kiwiSdrDisplayRangeAutoRange = restored.kiwiDisplayRangeAutoRange;
    m_kiwiSdrFftTraceFloorDbm = restored.kiwiFftTraceFloorDbm;
    m_kiwiSdrFftTraceFloorValid = restored.kiwiFftTraceFloorValid;
    m_wfVisiblePaletteToken = restored.visiblePaletteToken;
#ifdef AETHER_GPU_SPECTRUM
    m_wfTexFullUpload = restored.wfTexFullUpload;
    m_wfLastUploadedRow = restored.wfLastUploadedRow;
    m_wfFrameTexDirty = true;
    m_dssTexNeedsUpload = restored.dssTexNeedsUpload;
    m_dssLastUploadedGen = restored.dssLastUploadedGen;
    m_dssMeshHeadUploaded = restored.dssMeshHeadUploaded;
    m_dssMeshRowGenUploaded = restored.dssMeshRowGenUploaded;
#endif
    if (m_waterfallWriteVisible) {
        ensureWaterfallHistory();
    }
    // A parked stream keeps already-coloured RGB rows, so a Scheme or theme
    // change made while the other source was on screen never reached them.
    // This runs at most once per palette change per stream — begin/end
    // WaterfallStreamWrite() swap on every hidden-source row, and the stamp
    // matches on all of those.
    if (m_wfVisiblePaletteToken != waterfallPaletteToken()) {
        recolorWaterfallViewport();
    }
}

bool SpectrumWidget::beginWaterfallStreamWrite(bool kiwiStream)
{
    const bool visibleStream = m_kiwiSdrWaterfallActive == kiwiStream;
    m_waterfallWriteVisible = visibleStream;
    if (visibleStream) {
        return true;
    }

    saveCurrentWaterfallStreamState();
    m_kiwiSdrWaterfallActive = kiwiStream;
    restoreCurrentWaterfallStreamState();
    return false;
}

void SpectrumWidget::endWaterfallStreamWrite(bool kiwiStream,
                                             bool visibleStream)
{
    if (visibleStream) {
        return;
    }

    saveCurrentWaterfallStreamState();
    m_kiwiSdrWaterfallActive = !kiwiStream;
    m_waterfallWriteVisible = true;
    restoreCurrentWaterfallStreamState();
}

QVector<float> SpectrumWidget::smoothKiwiSdrWaterfallBins(const QVector<float>& bins)
{
    if (bins.isEmpty()) {
        m_kiwiSdrLastWaterfallBins.clear();
        m_kiwiSdrLastWaterfallFrameValid = false;
        return {};
    }

    QVector<float> horizontal(bins.size());
    if (bins.size() == 1) {
        horizontal[0] = bins[0];
    } else {
        horizontal[0] = 0.75f * bins[0] + 0.25f * bins[1];
        for (int i = 1; i < bins.size() - 1; ++i) {
            horizontal[i] = 0.25f * bins[i - 1]
                + 0.50f * bins[i]
                + 0.25f * bins[i + 1];
        }
        horizontal[bins.size() - 1] =
            0.25f * bins[bins.size() - 2] + 0.75f * bins[bins.size() - 1];
    }

    if (m_kiwiSdrLastWaterfallBins.size() == horizontal.size()) {
        for (int i = 0; i < horizontal.size(); ++i) {
            horizontal[i] = 0.65f * horizontal[i]
                + 0.35f * m_kiwiSdrLastWaterfallBins[i];
        }
    }
    m_kiwiSdrLastWaterfallBins = horizontal;
    return horizontal;
}

void SpectrumWidget::setConnectionAnimationVisible(bool on, const QString& label)
{
    const QString nextLabel = label.trimmed().isEmpty()
        ? QStringLiteral("Connecting to radio…")
        : label.trimmed();
    const bool becomingVisible = on && !m_connectionAnimationVisible;
    const bool changed = (m_connectionAnimationVisible != on)
        || (on && m_connectionAnimationLabel != nextLabel);

    if (!changed) {
        return;
    }

    m_connectionAnimationVisible = on;
    if (on) {
        m_connectionAnimationLabel = nextLabel;
        // The clock is the ANIMATION's phase, not the label's. Restarting it on
        // a label change snapped the spinner back to phase zero mid-spin, which
        // an HL2 connect now does once per receiver as the DSP build reports
        // progress. Restart only when the overlay is actually appearing.
        if (becomingVisible || !m_connectionAnimationClock.isValid())
            m_connectionAnimationClock.restart();
        m_connectionAnimationTimer->start();
    } else {
        m_connectionAnimationLabel.clear();
        m_connectionAnimationTimer->stop();
    }
    markStaticOverlayDirty("connectionAnim");
}

void SpectrumWidget::setKiwiSdrConnectionOverlay(bool visible,
                                                 const QString& detail,
                                                 const QString& title)
{
    const QString trimmedDetail = detail.trimmed();
    const QString trimmedTitle = title.trimmed();

    if (!visible) {
        removeOverlayMessage(QStringLiteral("kiwi.connection"));
        return;
    }

    PanadapterOverlayMessage message;
    message.id = QStringLiteral("kiwi.connection");
    message.title = trimmedTitle.isEmpty()
        ? QStringLiteral("Not connected to KiwiSDR")
        : trimmedTitle;
    message.detail = trimmedDetail.isEmpty()
        ? QStringLiteral("Disconnected")
        : trimmedDetail;
    message.timeoutMs = 0;
    // Non-dismissible: syncKiwiSdrPanadapterUiState re-asserts this card on every
    // event, and it is the only indicator that the pan has reverted to local FFT
    // with TX inhibited; setKiwiSdrConnectionOverlay(false) owns its lifecycle.
    // Collapsible to a pill instead (#4387); the overlay keys that by message id,
    // and removeMessage() resets it so the next drop gets a full card.
    message.dismissible = false;
    message.collapsible = true;
    upsertOverlayMessage(std::move(message));
}

void SpectrumWidget::upsertOverlayMessage(PanadapterOverlayMessage message)
{
    if (!m_panadapterMessageOverlay) {
        return;
    }
    positionPanadapterMessageOverlay();
    m_panadapterMessageOverlay->upsertMessage(std::move(message));
    raisePanadapterMessageOverlay();
}

bool SpectrumWidget::removeOverlayMessage(const QString& id)
{
    if (!m_panadapterMessageOverlay) {
        return false;
    }
    return m_panadapterMessageOverlay->removeMessage(id);
}

void SpectrumWidget::clearOverlayMessages()
{
    if (m_panadapterMessageOverlay) {
        m_panadapterMessageOverlay->clearMessages();
    }
}

bool SpectrumWidget::automationUpsertOverlayMessage(const QString& id,
                                                    const QString& title,
                                                    const QString& detail,
                                                    int timeoutMs,
                                                    const QString& toneName)
{
    PanadapterOverlayMessage message;
    message.id = id;
    message.title = title;
    message.detail = detail;
    message.timeoutMs = timeoutMs;
    message.dismissible = true;
    message.tone = toneName.compare(QStringLiteral("warning"), Qt::CaseInsensitive) == 0
        ? PanadapterOverlayMessageTone::Warning
        : PanadapterOverlayMessageTone::Info;
    upsertOverlayMessage(std::move(message));
    return true;
}

bool SpectrumWidget::automationRemoveOverlayMessage(const QString& id)
{
    return removeOverlayMessage(id);
}

void SpectrumWidget::automationClearOverlayMessages()
{
    clearOverlayMessages();
}

QVariantList SpectrumWidget::overlayMessageSnapshot() const
{
    if (!m_panadapterMessageOverlay) {
        return {};
    }
    return m_panadapterMessageOverlay->messageSnapshot();
}

void SpectrumWidget::showInterlockNotification(const QString& message,
                                               const QString& key,
                                               int durationMs)
{
    const QString text = message.trimmed();
    if (text.isEmpty()) {
        return;
    }

    // Fixed id → latest-wins: the radio's authoritative denial supersedes an
    // earlier local preflight message in place, instead of the two stacking
    // side-by-side for the full 5s (the pre-PR single QLabel showed latest
    // only, and the operator could otherwise act on the stale card). (#3999 review)
    // Classify by the producer's stable, translation-invariant key, not by
    // sniffing the localized message text: the old startsWith("Transmit is
    // disabled") match broke in every non-English locale, and the radio's most
    // authoritative reasons ("radio:...") never matched the prefix at all and
    // degraded to the low-salience "Notice" heading. (#3999 review)
    const bool txBlock = key.startsWith(QStringLiteral("radio:"))
        || key.startsWith(QStringLiteral("pan-tx-inhibit:"))
        || key.startsWith(QStringLiteral("local-ptt:"))
        || key.startsWith(QStringLiteral("tx-filter:"));
    // A keyed transmission that did not go out (RadioModel, "tx-failed:N").
    const bool txFailed = key.startsWith(QStringLiteral("tx-failed:"));
    raiseWarningCard(QStringLiteral("interlock.active"),
                     txFailed ? tr("TX failed") : txBlock ? tr("Transmit disabled") : tr("Notice"),
                     text, durationMs, {});
}

void SpectrumWidget::raiseWarningCard(const QString& id, const QString& title,
                                     const QString& detail, int durationMs,
                                     const QVector<PanadapterOverlayAction>& actions)
{
    PanadapterOverlayMessage overlay;
    overlay.id = id;
    overlay.title = title;
    overlay.detail = detail;
    overlay.timeoutMs = qMax(1, durationMs);
    overlay.dismissible = true;
    overlay.tone = PanadapterOverlayMessageTone::Warning;
    overlay.actions = actions;
    upsertOverlayMessage(std::move(overlay));
}

void SpectrumWidget::showNoticeCard(const QString& detail,
                                    const QString& id,
                                    int durationMs)
{
    showNoticeCard(detail, id, durationMs, {});
}

void SpectrumWidget::showNoticeCard(const QString& detail,
                                    const QString& id,
                                    int durationMs,
                                    const QVector<PanadapterOverlayAction>& actions)
{
    const QString text = detail.trimmed();
    if (text.isEmpty() || id.trimmed().isEmpty()) {
        return;
    }
    // THE CALLER'S ID, not "interlock.active". That fixed id exists so the
    // radio's authoritative denial can supersede a local preflight of the SAME
    // refusal in place (#3999). A notice about something else is not the same
    // thing: it must neither evict a live "Transmit disabled" card nor be
    // evicted by one -- exactly the argument showTxFilterNotification already
    // made for taking an id of its own.
    //
    // Never "Transmit disabled". Nothing here is refusing to key, and a card
    // that says otherwise teaches the operator to distrust the one that means it.
    raiseWarningCard(id.trimmed(), tr("Notice"), text, durationMs, actions);
}

void SpectrumWidget::showTxFilterNotification(const QString& title,
                                              const QString& detail,
                                              int durationMs)
{
    if (title.trimmed().isEmpty() && detail.trimmed().isEmpty()) {
        return;
    }
    // Own id, so re-keying replaces this card in place rather than stacking,
    // and so it never collides with "interlock.active" -- the two describe
    // different things and either must be able to appear without evicting the
    // other.
    raiseWarningCard(QStringLiteral("txfilter.audio-loss"), title, detail, durationMs, {});
}

void SpectrumWidget::drawConnectionAnimation(QPainter& p, const QRect& contentRect)
{
    if (!m_connectionAnimationVisible || !m_connectionAnimationClock.isValid()) {
        return;
    }

    const qreal insetX = qMin(40.0, contentRect.width() * 0.10);
    const qreal insetTop = qMin(18.0, contentRect.height() * 0.08);
    const qreal insetBottom = qMin(22.0, contentRect.height() * 0.10);
    const QRectF available = QRectF(contentRect).adjusted(insetX, insetTop, -insetX, -insetBottom);
    if (available.width() < 140.0 || available.height() < 96.0) {
        return;
    }

    const qreal seconds = m_connectionAnimationClock.elapsed() / 1000.0;
    const qreal towerHeight = qMin(available.height() * 0.27, 90.0);
    const qreal towerWidth = towerHeight * 0.34;
    const qreal anchorX = static_cast<qreal>(mhzToX(m_centerMhz));
    const qreal centerX = qBound(available.left() + towerWidth * 1.5,
                                 anchorX,
                                 available.right() - towerWidth * 1.5);
    const qreal baseY = available.top() + available.height() * 0.66;
    const qreal topY = baseY - towerHeight;
    const qreal phase = std::fmod(seconds * 0.7, 1.0);

    auto withAlpha = [](QColor color, int alpha) {
        color.setAlpha(alpha);
        return color;
    };

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);

    QRadialGradient glow(QPointF(centerX, topY + towerHeight * 0.42),
                         towerHeight * 1.05);
    glow.setColorAt(0.0, withAlpha(kAetherBrandBlue(), 48));
    glow.setColorAt(0.55, withAlpha(kAetherBrandGreen(), 22));
    glow.setColorAt(1.0, AetherSDR::theme::withAlpha("color.background.spectrum", 0));
    p.setPen(Qt::NoPen);
    p.setBrush(glow);
    p.drawEllipse(QPointF(centerX, topY + towerHeight * 0.44),
                  towerHeight * 0.98, towerHeight * 0.72);

    static constexpr qreal kTau = 6.28318530717958647692;
    const qreal pulse = 0.55 + 0.45 * std::sin(seconds * kTau);
    const qreal waveCenterY = topY + towerHeight * 0.38;
    for (int ring = 0; ring < 3; ++ring) {
        const qreal ringProgress = std::fmod(phase + ring * 0.24, 1.0);
        const qreal radiusX = towerWidth * 0.50 + ringProgress * towerHeight * 0.68;
        const qreal radiusY = radiusX * 0.86;
        QColor waveColor = (ring % 2 == 0) ? kAetherBrandBlue() : kAetherBrandGreen();
        const qreal fade = 1.0 - ringProgress;
        waveColor.setAlphaF(qBound(0.10, 0.16 + fade * 0.48 * pulse, 0.70));
        QPen wavePen(waveColor,
                     qMax(1.8, towerWidth * (0.075 + fade * 0.05)),
                     Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        p.setPen(wavePen);
        p.setBrush(Qt::NoBrush);
        const QRectF leftArcRect(centerX - towerWidth * 0.16 - radiusX * 2.0,
                                 waveCenterY - radiusY,
                                 radiusX * 2.0, radiusY * 2.0);
        const QRectF rightArcRect(centerX + towerWidth * 0.16,
                                  waveCenterY - radiusY,
                                  radiusX * 2.0, radiusY * 2.0);
        p.drawArc(leftArcRect, 100 * 16, 160 * 16);
        p.drawArc(rightArcRect, -80 * 16, 160 * 16);
    }

    QLinearGradient towerGradient(QPointF(centerX, topY), QPointF(centerX, baseY));
    towerGradient.setColorAt(0.0, kAetherBrandBlue().lighter(115));
    towerGradient.setColorAt(0.55, kAetherBrandBlue());
    towerGradient.setColorAt(1.0, kAetherBrandGreen());

    QPainterPath towerFill;
    towerFill.moveTo(centerX - towerWidth * 0.48, baseY);
    towerFill.lineTo(centerX, topY + towerHeight * 0.08);
    towerFill.lineTo(centerX + towerWidth * 0.48, baseY);
    towerFill.closeSubpath();
    QLinearGradient fillGradient(QPointF(centerX, topY), QPointF(centerX, baseY));
    fillGradient.setColorAt(0.0, withAlpha(kAetherBrandBlue(), 28));
    fillGradient.setColorAt(1.0, withAlpha(kAetherBrandGreen(), 12));
    p.fillPath(towerFill, fillGradient);

    QPen towerPen(QBrush(towerGradient), qMax(2.2, towerWidth * 0.11),
                  Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(towerPen);
    p.drawLine(QPointF(centerX - towerWidth * 0.48, baseY),
               QPointF(centerX, topY));
    p.drawLine(QPointF(centerX + towerWidth * 0.48, baseY),
               QPointF(centerX, topY));

    const qreal mastBottomY = topY + towerHeight * 0.28;
    p.drawLine(QPointF(centerX, topY - towerHeight * 0.10),
               QPointF(centerX, mastBottomY));

    for (qreal t : {0.25, 0.45, 0.66, 0.84}) {
        const qreal y = topY + towerHeight * t;
        const qreal halfWidth = towerWidth * 0.48 * t;
        p.drawLine(QPointF(centerX - halfWidth, y), QPointF(centerX + halfWidth, y));
        if (t < 0.8) {
            const qreal nextT = qMin(t + 0.16, 0.98);
            const qreal nextY = topY + towerHeight * nextT;
            const qreal nextHalfWidth = towerWidth * 0.48 * nextT;
            p.drawLine(QPointF(centerX - halfWidth, y),
                       QPointF(centerX + nextHalfWidth, nextY));
            p.drawLine(QPointF(centerX + halfWidth, y),
                       QPointF(centerX - nextHalfWidth, nextY));
        }
    }

    p.drawLine(QPointF(centerX - towerWidth * 0.72, baseY),
               QPointF(centerX + towerWidth * 0.72, baseY));
    p.setBrush(kAetherBrandBlue());
    p.setPen(Qt::NoPen);
    p.drawEllipse(QPointF(centerX, topY - towerHeight * 0.10),
                  towerWidth * 0.10, towerWidth * 0.10);

    QFont titleFont = p.font();
    titleFont.setPointSizeF(qBound(10.5, available.height() * 0.078, 18.0));
    titleFont.setBold(true);
    p.setFont(titleFont);
    QFontMetricsF titleFm(titleFont);

    QString subtitle = QStringLiteral("Getting everything ready");
    if (m_connectionAnimationLabel.contains(QStringLiteral("remote"), Qt::CaseInsensitive)
        || m_connectionAnimationLabel.contains(QStringLiteral("smartlink"), Qt::CaseInsensitive)) {
        subtitle = QStringLiteral("Establishing a secure radio link");
    } else if (m_connectionAnimationLabel.contains(QStringLiteral("reconnect"), Qt::CaseInsensitive)) {
        subtitle = QStringLiteral("Restoring your session");
    }

    QFont subtitleFont = titleFont;
    subtitleFont.setPointSizeF(qMax(9.0, titleFont.pointSizeF() - 2.5));
    subtitleFont.setBold(false);
    QFontMetricsF subtitleFm(subtitleFont);

    const qreal titleY = baseY + towerHeight * 0.18;
    const QRectF titleRect(available.left(), titleY, available.width(), titleFm.height() + 6.0);
    const QRectF subtitleRect(available.left(), titleRect.bottom() + 4.0,
                              available.width(), subtitleFm.height() + 4.0);

    QLinearGradient titleGradient(titleRect.topLeft(), titleRect.topRight());
    titleGradient.setColorAt(0.0, kAetherBrandBlue().lighter(108));
    titleGradient.setColorAt(1.0, kAetherBrandGreen().lighter(105));
    p.setFont(titleFont);
    p.setPen(QPen(QBrush(titleGradient), 1.0));
    p.drawText(titleRect, Qt::AlignHCenter | Qt::AlignTop, m_connectionAnimationLabel);

    p.setFont(subtitleFont);
    p.setPen(withAlpha(kConnectionTextColor(), 180));
    p.drawText(subtitleRect, Qt::AlignHCenter | Qt::AlignTop, subtitle);

    p.restore();
}

void SpectrumWidget::resetGpuResources()
{
    if (m_shutdownPrepared) {
        clearFrequencyPreview();
    } else {
        commitFrequencyPreview();
    }
#ifdef AETHER_GPU_SPECTRUM
    // On macOS/Windows, the GPU surface doesn't survive reparenting — tear
    // down old pipelines so initialize() rebuilds them for the new window.
    // On Linux (OpenGL), a simple update() is sufficient (#1240).
#ifndef Q_OS_LINUX
    releaseResources();
#endif
#endif
    if (!m_shutdownPrepared) {
        update();
    }
}

// Horizontally reproject a waterfall image from one frequency frame
// (oldCenter/oldBw) to another (newCenter/newBw). Overlapping spectrum is
// remapped to its new pixel columns; newly-exposed columns become floorRgb.
// Called from reprojectWaterfall() on each pan step of the Legacy pipeline.
// floorRgb is threaded in rather than read from the widget because this is a
// file-static free function with no `this` — see SpectrumWidget::waterfallFloorRgb().
static void reprojectWaterfallImage(QImage& image,
                                    double oldCenterMhz, double oldBandwidthMhz,
                                    double newCenterMhz, double newBandwidthMhz,
                                    QRgb floorRgb)
{
    if (image.isNull() || oldBandwidthMhz <= 0.0 || newBandwidthMhz <= 0.0) {
        return;
    }

    const int imageWidth = image.width();
    const int imageHeight = image.height();
    if (imageWidth <= 0 || imageHeight <= 0) {
        return;
    }

    const double oldStartMhz = oldCenterMhz - oldBandwidthMhz / 2.0;
    const double newStartMhz = newCenterMhz - newBandwidthMhz / 2.0;
    const double overlapStartMhz = std::max(oldStartMhz, newCenterMhz - newBandwidthMhz / 2.0);
    const double overlapEndMhz = std::min(oldCenterMhz + oldBandwidthMhz / 2.0,
                                          newCenterMhz + newBandwidthMhz / 2.0);

    QImage reprojected(imageWidth, imageHeight, QImage::Format_RGB32);
    // Non-overlap columns after a pan must read as the palette floor, not as a
    // black gap.
    reprojected.fill(floorRgb);

    if (overlapEndMhz > overlapStartMhz) {
        const double srcLeft = (overlapStartMhz - oldStartMhz) / oldBandwidthMhz * imageWidth;
        const double srcRight = (overlapEndMhz - oldStartMhz) / oldBandwidthMhz * imageWidth;
        const double dstLeft = (overlapStartMhz - newStartMhz) / newBandwidthMhz * imageWidth;
        const double dstRight = (overlapEndMhz - newStartMhz) / newBandwidthMhz * imageWidth;

        if (srcRight > srcLeft && dstRight > dstLeft) {
            QPainter painter(&reprojected);
            painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
            painter.drawImage(QRectF(dstLeft, 0.0, dstRight - dstLeft, imageHeight),
                              image,
                              QRectF(srcLeft, 0.0, srcRight - srcLeft, imageHeight));
        }
    }

    image = std::move(reprojected);
}

void SpectrumWidget::reprojectWaterfall(double oldCenterMhz, double oldBandwidthMhz,
                                        double newCenterMhz, double newBandwidthMhz)
{
    if (oldBandwidthMhz <= 0.0 || newBandwidthMhz <= 0.0) {
        return;
    }

    // Prefer the per-row history. Rows can be captured across several pan/zoom
    // frames, especially when switching between native and Kiwi waterfall data;
    // rebuilding from stamped history preserves each row's own frequency frame.
    if (m_waterfallHistory.isConfigured() && m_wfHistoryRowCount > 0) {
        // rebuildWaterfallViewportForFrame() applies the effective-bandwidth
        // crop itself -- pass the true bandwidth through unmodified here.
        rebuildWaterfallViewportForFrame(newCenterMhz, newBandwidthMhz);
    } else {
        // This branch doesn't route through rebuildWaterfallViewportForFrame(),
        // so crop locally -- same effective bandwidth mhzToX()/xToMhz() use.
        // Crop the OLD/NEW parameters directly (not m_bandwidthMhz, which may
        // already have moved on from oldBandwidthMhz by the time this runs).
        const double effOldBw = panEdgeCropActive()
            ? oldBandwidthMhz * (1.0 - 2.0 * kEdgeTaperFraction) : oldBandwidthMhz;
        const double effNewBw = panEdgeCropActive()
            ? newBandwidthMhz * (1.0 - 2.0 * kEdgeTaperFraction) : newBandwidthMhz;
        reprojectWaterfallImage(m_waterfall, oldCenterMhz, effOldBw,
                                newCenterMhz, effNewBw, waterfallFloorRgb());
        m_wfVisibleValues.blank();
        resetVisibleWaterfallFrequencyFrames(newCenterMhz, effNewBw);
    }
    m_prevTileLevels.clear();
    resetWfBlankerState();
#ifdef AETHER_GPU_SPECTRUM
    m_wfTexFullUpload = true;
#endif

    // History image is intentionally NOT reprojected here: each row carries its
    // own capture frame (m_wfHistoryRowCenterMhz/BwMhz) and is remapped on
    // demand into the current visible viewport.
}

bool SpectrumWidget::reprojectSpectrum(double oldCenterMhz, double oldBandwidthMhz,
                                       double newCenterMhz, double newBandwidthMhz)
{
    const bool hadSpectrum = !m_bins.isEmpty() || !m_smoothed.isEmpty()
        || !m_kiwiSdrFftTrace.isEmpty();
    if (oldBandwidthMhz <= 0.0 || newBandwidthMhz <= 0.0) {
        m_resetFftSmoothingOnNextFrame = m_resetFftSmoothingOnNextFrame || hadSpectrum;
        m_fftFallbackSeedMask.clear();
        m_kiwiSdrFftFallbackSeedMask.clear();
        return hadSpectrum;
    }

    const double oldStartMhz = oldCenterMhz - oldBandwidthMhz / 2.0;
    const double oldEndMhz = oldCenterMhz + oldBandwidthMhz / 2.0;
    const double newStartMhz = newCenterMhz - newBandwidthMhz / 2.0;
    const double newEndMhz = newCenterMhz + newBandwidthMhz / 2.0;
    const double overlapStartMhz = std::max(oldStartMhz, newStartMhz);
    const double overlapEndMhz = std::min(oldEndMhz, newEndMhz);
    if (overlapEndMhz <= overlapStartMhz) {
        // Large gesture jumps can have no overlap with the previous spectrum
        // frame. Keep the last trace visible until the next real FFT row instead
        // of flashing the line off for one frame.
        m_resetFftSmoothingOnNextFrame = m_resetFftSmoothingOnNextFrame || hadSpectrum;
        m_fftFallbackSeedMask.clear();
        m_kiwiSdrFftFallbackSeedMask.clear();
        return hadSpectrum;
    }

    auto reprojectBins = [&](QVector<float>& bins, float fallback,
                             QVector<quint8>* fallbackSeedMask = nullptr,
                             bool extendFallbackEdges = false) {
        const int binCount = bins.size();
        if (binCount <= 0) {
            if (fallbackSeedMask) {
                fallbackSeedMask->clear();
            }
            return;
        }

        QVector<quint8> oldFallbackSeedMask;
        if (fallbackSeedMask) {
            oldFallbackSeedMask = std::move(*fallbackSeedMask);
        }
        const bool hadFallbackSeedMask = oldFallbackSeedMask.size() == binCount;

        const QVector<float> oldBins = std::move(bins);
        QVector<float> reprojected(binCount, fallback);
        QVector<quint8> reprojectedFallbackSeedMask;
        if (fallbackSeedMask) {
            reprojectedFallbackSeedMask = QVector<quint8>(binCount, quint8(1));
        }

        int firstProjected = -1;
        int lastProjected = -1;

        for (int dst = 0; dst < binCount; ++dst) {
            const double dstFrac = (static_cast<double>(dst) + 0.5) / binCount;
            const double freqMhz = newStartMhz + dstFrac * newBandwidthMhz;
            if (freqMhz < overlapStartMhz || freqMhz > overlapEndMhz) {
                continue;
            }

            const double srcPos = ((freqMhz - oldStartMhz) / oldBandwidthMhz) * binCount - 0.5;
            const int srcLeft = static_cast<int>(std::floor(srcPos));
            const int srcRight = srcLeft + 1;
            if (srcLeft < 0 || srcRight >= binCount) {
                const int src = std::clamp(static_cast<int>(std::round(srcPos)), 0, binCount - 1);
                reprojected[dst] = oldBins[src];
                if (fallbackSeedMask) {
                    reprojectedFallbackSeedMask[dst] =
                        hadFallbackSeedMask ? oldFallbackSeedMask[src] : quint8(0);
                }
                if (firstProjected < 0) {
                    firstProjected = dst;
                }
                lastProjected = dst;
                continue;
            }

            const float t = static_cast<float>(srcPos - srcLeft);
            reprojected[dst] = oldBins[srcLeft] * (1.0f - t) + oldBins[srcRight] * t;
            if (fallbackSeedMask) {
                reprojectedFallbackSeedMask[dst] =
                    hadFallbackSeedMask
                    ? quint8(oldFallbackSeedMask[srcLeft] || oldFallbackSeedMask[srcRight])
                    : quint8(0);
            }
            if (firstProjected < 0) {
                firstProjected = dst;
            }
            lastProjected = dst;
        }

        if (extendFallbackEdges && firstProjected >= 0) {
            for (int dst = 0; dst < firstProjected; ++dst) {
                reprojected[dst] = reprojected[firstProjected];
            }
            for (int dst = lastProjected + 1; dst < binCount; ++dst) {
                reprojected[dst] = reprojected[lastProjected];
            }
        }

        bins = std::move(reprojected);
        if (fallbackSeedMask) {
            *fallbackSeedMask = std::move(reprojectedFallbackSeedMask);
        }
    };

    reprojectBins(m_bins, m_refLevel - m_dynamicRange);
    reprojectBins(m_smoothed, m_refLevel - m_dynamicRange,
                  &m_fftFallbackSeedMask, true);
    reprojectBins(m_kiwiSdrFftTrace, kKiwiSdrWaterfallMinDbm,
                  &m_kiwiSdrFftFallbackSeedMask, true);
    return !m_bins.isEmpty() || !m_smoothed.isEmpty()
        || !m_kiwiSdrFftTrace.isEmpty();
}

double SpectrumWidget::panCenterTargetMhz() const
{
    const bool animating = m_panCenterAnim
        && m_panCenterAnim->state() != QAbstractAnimation::Stopped;
    return followReferenceCenterMhz(m_centerMhz, m_panCenterTarget, animating);
}

bool SpectrumWidget::waterfallRowFramesReady() const
{
#ifdef AETHER_GPU_SPECTRUM
    return m_wfPipelineMode == WaterfallPipelineMode::RowFrequencyFrames
        && m_wfFrameTexReady && m_wfSupplementalGpuTex != nullptr;
#else
    return false;
#endif
}

void SpectrumWidget::setFrequencyRange(double centerMhz, double bandwidthMhz)
{
    if (!panGeometryConfirmationRequired()) {
        setFrequencyRangeInternal(centerMhz, bandwidthMhz, true);
    }
}

void SpectrumWidget::setFrequencyRangeImmediate(double centerMhz, double bandwidthMhz)
{
    if (!panGeometryConfirmationRequired()) {
        setFrequencyRangeInternal(centerMhz, bandwidthMhz, false);
    }
}

void SpectrumWidget::setPanGeometryConfirmationRequired(bool required)
{
    if (m_panGeometryConfirmationRequired == required) { return; }
    cancelPanGeometryRequests();
    m_panGeometryConfirmationRequired = required;
    if (required) {
        if (m_panCenterAnim) { m_panCenterAnim->stop(); }
        clearFrequencyPreview();
        m_deferredRangeValid = false;
    }
}

void SpectrumWidget::cancelPanGeometryRequests()
{
    const bool cancelledVfoDrag = m_draggingVfo;
    m_draggingPan = false;
    m_draggingBandwidth = false;
    m_draggingVfo = false;
    m_panDragPendingCenterValid = false;
    m_frequencyRangeSettlePending = false;
    m_frequencyRangePendingValid = false;
    m_frequencyRangeCommandThrottle.clear();
    m_frequencyRangeCommandClock.invalidate();
    m_traceCapture.cancelRequest();
    for (QTimer* timer : {m_panDragSettleTimer, m_frequencyRangeSettleTimer,
                         m_frequencyRangeCommandTimer, m_vfoDragEdgePanTimer}) {
        if (timer) { timer->stop(); }
    }
    if (cancelledVfoDrag) {
        // Cancellation releases the owner's drag hold without the final
        // tune/recenter that belongs to an ordinary mouse release.
        emit sliceDragCancelled();
    }
}

void SpectrumWidget::observeFrequencyRange(double centerMhz, double bandwidthMhz)
{
    const bool confirmed = panGeometryConfirmationRequired();
    setFrequencyRangeInternal(centerMhz, bandwidthMhz, !confirmed, confirmed);
}

void SpectrumWidget::deferIncomingRange(double centerMhz, double bandwidthMhz)
{
    // Record only that geometry WAS suppressed. The value itself is not kept:
    // see applyDeferredRangeIfIdle() for why replaying it would be wrong.
    Q_UNUSED(centerMhz);
    Q_UNUSED(bandwidthMhz);
    m_deferredRangeValid = true;
    if (!m_deferredRangeTimer) {
        m_deferredRangeTimer = new QTimer(this);
        m_deferredRangeTimer->setSingleShot(true);
        connect(m_deferredRangeTimer, &QTimer::timeout,
                this, &SpectrumWidget::applyDeferredRangeIfIdle);
    }
    // Poll rather than hook every gesture-release site: the holds clear from
    // several places (mouse release, animation end, a timed echo hold), and a
    // missed hook would reinstate exactly the permanent-drop bug this fixes.
    m_deferredRangeTimer->start(60);
}

void SpectrumWidget::applyDeferredRangeIfIdle()
{
    if (!m_deferredRangeValid)
        return;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const bool vfoDragPanEchoHold =
        m_vfoDragPanEchoHoldUntilMs > 0 && nowMs < m_vfoDragPanEchoHoldUntilMs;
    if (m_draggingPan || m_draggingVfo || vfoDragPanEchoHold
        || m_frequencyRangeSettlePending) {
        m_deferredRangeTimer->start(60);   // still busy — check again shortly
        return;
    }
    m_deferredRangeValid = false;
    // Deliberately do NOT replay the value we stashed. By the time a gesture
    // releases, that value may be a stale echo — replaying it is exactly the
    // "view claims a center the radio never took" failure #4142 exists to
    // prevent. Instead ask the owner to re-push whatever the authoritative
    // model holds RIGHT NOW. Correct for a chatty backend (the value is
    // current) and for an edge-triggered one (this is its only second chance).
    emit panGeometryResyncNeeded();
}

void SpectrumWidget::setFrequencyRangeInternal(double centerMhz, double bandwidthMhz,
                                               bool animateSmallNudges,
                                               bool confirmedObservation)
{
    m_traceCapture.noteRangeObserved(centerMhz, bandwidthMhz);
    if (centerMhz == m_centerMhz && bandwidthMhz == m_bandwidthMhz)
        return;

    // While the user is actively dragging the pan or a VFO/slice, the local
    // drag path owns the visual center. Radio echoes for intermediate drag
    // positions are stale by the time they arrive and would force the flag and
    // waterfall back through old frames.
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const bool vfoDragPanEchoHold =
        m_vfoDragPanEchoHoldUntilMs > 0 && nowMs < m_vfoDragPanEchoHoldUntilMs;
    if (!confirmedObservation && (m_draggingPan || m_draggingVfo || vfoDragPanEchoHold)
        && mhzNearlyEqual(bandwidthMhz, m_bandwidthMhz)) {
        deferIncomingRange(centerMhz, bandwidthMhz);
        return;
    }

    // While a local zoom/range gesture is settling, the widget owns the visual
    // center and bandwidth. Flex can echo older center-only statuses after a
    // combined center+bandwidth command; accepting those stale centers retargets
    // the local view and can churn remote Kiwi W/F zoom/start requests.
    if (!confirmedObservation && m_frequencyRangeSettlePending
        && m_frequencyRangePendingValid
        && !mhzNearlyEqual(centerMhz, m_centerMhz)
        && !mhzNearlyEqual(centerMhz, m_frequencyRangePendingCenterMhz)) {
        deferIncomingRange(centerMhz, bandwidthMhz);
        return;
    }

    // Past every hold: this value is being applied, so anything still deferred
    // is superseded.
    m_deferredRangeValid = false;

    const double oldCenterMhz = m_centerMhz;
    const double oldBandwidthMhz = m_bandwidthMhz;
    const bool panAnimationRunning = m_panCenterAnim &&
        m_panCenterAnim->state() != QAbstractAnimation::Stopped;
    const double waterfallFrameCenterMhz =
        panAnimationRunning ? m_panCenterTarget : oldCenterMhz;

    // Stale-echo guard: if animation is running and the incoming center equals
    // the value m_centerMhz had when the animation started, this is a status
    // echo from a radio command sent *before* the pan-follow (e.g. a floor-level
    // change whose echo-back includes the pre-animation center).  Accepting it
    // would either reverse the in-flight animation or trigger a false large-shift
    // that blanks the spectrum, so skip it — but only when the bandwidth is also
    // unchanged, so that bandwidth corrections (e.g. after xpixels resize) are
    // not silently dropped (#1729).
    if (!confirmedObservation && m_panCenterAnim &&
        m_panCenterAnim->state() != QAbstractAnimation::Stopped &&
        std::abs(centerMhz - m_panCenterStart) < 1e-9 &&
        bandwidthMhz == m_bandwidthMhz) {
        return;
    }

    // Distinguish pan-follow nudges (#989) from large jumps (band change, click-to-tune).
    // Nudges shift center by ~10% of halfBw; 25% threshold comfortably separates the two.
    const double halfBw = bandwidthMhz / 2.0;
    const bool bwChanged = (bandwidthMhz != m_bandwidthMhz);
    if (bwChanged || !mhzNearlyEqual(centerMhz, oldCenterMhz)) {
        clearDbmReleaseRebase();
    }
    // Only a change away from an already-established span is a zoom. This is
    // the radio-echo entry point, so the first geometry push of a pan (no
    // prior bandwidth) is the radio establishing it on connect — re-anchoring
    // there would push a client-computed aperture over the min/max dBm the
    // radio just restored for this GUIClientID (Constitution II/III).
    if (bwChanged && m_bandwidthMhz > 0.0) {
        m_dssZoomFloorSync.noteBandwidthChange();
        if (!m_frequencyRangeSettlePending && m_dssZoomFloorSyncTimer) {
            m_dssZoomFloorSyncTimer->start();
        }
    }
    // Compare incoming center against the animation's *destination* (m_panCenterTarget),
    // not the mid-animation position (m_centerMhz). During a short retargetable
    // nudge, the animated center is far from its start, so a subsequent nudge
    // of similar magnitude would
    // falsely exceed the 25 % threshold and trigger a large-shift clear+blank.
    const double refForShiftCheck = (m_panCenterAnim &&
        m_panCenterAnim->state() != QAbstractAnimation::Stopped)
        ? m_panCenterTarget : m_centerMhz;
    const bool largeShift = bwChanged ||
        (halfBw > 0.0 && std::abs(centerMhz - refForShiftCheck) > halfBw * 0.25);

    if (bwChanged) {
        m_bandwidthMhz = bandwidthMhz;
        noteTraceGeometryChange();
    }

    if (largeShift || !animateSmallNudges) {
        // Large jumps and explicit immediate updates snap without pan-follow
        // animation, but still share the same stale-echo and waterfall guards.
        if (m_panCenterAnim && m_panCenterAnim->state() != QAbstractAnimation::Stopped) {
            m_panCenterAnim->stop();
        }
        if (oldBandwidthMhz > 0.0 && bandwidthMhz > 0.0) {
            handleWaterfallFrequencyFrameChange(waterfallFrameCenterMhz,
                                                oldBandwidthMhz,
                                                centerMhz,
                                                bandwidthMhz);
        }
        const bool keptSpectrum = reprojectSpectrum(oldCenterMhz, oldBandwidthMhz,
                                                    centerMhz, bandwidthMhz);
        if (!keptSpectrum) {
            m_bins.clear();
            m_smoothed.clear();
            m_resetFftSmoothingOnNextFrame = true;
            if (!bwChanged) {
                m_wfWriteRow = 0;
            }
        }
        m_centerMhz       = centerMhz;
        m_panCenterTarget = centerMhz;
        noteTraceGeometryChange();
        resetNoiseFloorBaseline();
        if (m_radioOwnsDbmScale && !m_panBinsAbsolute && !m_kiwiSdrWaterfallActive) {
            prepareForFftScaleChange();
        }
        markOverlayDirty("freqRange");
        emit frequencyRangeChanged(m_centerMhz, m_bandwidthMhz);
        return;
    }

    // Small nudge: animate m_centerMhz smoothly so the VFO widget glides rather
    // than snapping. The radio command has already been sent with the final center
    // by panFollowVfo; the echo-back will be a no-op once the animation lands.

    // Guard: if already animating toward this exact target (e.g. radio echo-back
    // arriving mid-animation), don't restart — just let the current animation finish.
    if (m_panCenterAnim &&
        m_panCenterAnim->state() != QAbstractAnimation::Stopped &&
        std::abs(m_panCenterTarget - centerMhz) < 1e-9) {
        return;
    }

    const bool animAlreadyRunning = m_panCenterAnim &&
        m_panCenterAnim->state() != QAbstractAnimation::Stopped;
    const double waterfallSourceCenterMhz =
        animAlreadyRunning ? m_panCenterTarget : m_centerMhz;

    if (!animAlreadyRunning) {
        // Record the start position so the stale-echo guard above can
        // recognise echo-backs that refer to the pre-animation center.
        m_panCenterStart = m_centerMhz;
    }

    // Row-frame pipelines leave the rows alone and follow m_centerMhz as it
    // animates, in step with the trace and scale. The legacy pipeline stores
    // view-frame pixels, already in the previous target's frame during rapid
    // edge-follow retargets, so it reprojects from m_panCenterTarget.
    applyWaterfallViewFrameChange(waterfallSourceCenterMhz,
                                  m_bandwidthMhz,
                                  centerMhz,
                                  m_bandwidthMhz);

    m_panCenterTarget = centerMhz;

    if (!m_panCenterAnim) {
        m_panCenterAnim = new QVariantAnimation(this);
        // InOutQuad: slow start → fast middle → slow end.
        // First frame moves ~1% of total distance so the widget eases in rather
        // than snapping, while still completing in a perceptually short time.
        m_panCenterAnim->setEasingCurve(QEasingCurve::InOutQuad);
        connect(m_panCenterAnim, &QVariantAnimation::valueChanged, this,
            [this](const QVariant& v) {
                m_centerMhz = v.toDouble();
                noteTraceGeometryChange();
                markOverlayDirty("panAnim");
            });
        connect(m_panCenterAnim, &QVariantAnimation::finished, this,
            [this]() {
                m_centerMhz = m_panCenterTarget;  // land exactly on target
                noteTraceGeometryChange();
                markOverlayDirty("panAnim");
            });
    }

    // Stop any in-progress animation toward a *different* target and restart
    // from the current visual position toward the new one.
    if (m_panCenterAnim->state() != QAbstractAnimation::Stopped) {
        m_panCenterAnim->stop();
    }
    m_panCenterAnim->setStartValue(m_centerMhz);
    m_panCenterAnim->setEndValue(centerMhz);
    m_panCenterAnim->setDuration(110);
    noteTraceGeometryChange();
    m_panCenterAnim->start();
    emit frequencyRangeChanged(centerMhz, m_bandwidthMhz);
}

void SpectrumWidget::setSpectrumFrac(float f)
{
    const float clamped = std::clamp(f, 0.10f, 0.90f);
    const bool changed = (m_spectrumFrac != clamped);
    m_spectrumFrac = clamped;
    auto& s = AppSettings::instance();
    s.setValue(settingsKey("SpectrumSplitRatio"), QString::number(m_spectrumFrac, 'f', 3));
    s.save();
    positionFpsMeterLabels();
    if (width() >= 100 && spectrumPixelHeight() >= 20) {
        emit dimensionsChanged(width(), spectrumPixelHeight());
    }
    if (changed) {
        markOverlayDirty("spectrumFrac");
    }
}

void SpectrumWidget::setDbmRange(float minDbm, float maxDbm)
{
    if (m_transmitting && txWaterfallAffectsThisPan()) {
        if (!m_txDbmRangeFrozen)
            beginTxDbmRangeFreeze();
        if (m_txDbmRangeFrozen) {
            deferTxDbmRange(minDbm, maxDbm);
            return;
        }
    }

    bool preserveFrameTransition = false;
    if (m_pendingDbmRangeEcho) {
        const bool matchesPending = std::abs(minDbm - m_pendingMinDbm) < 0.01f
            && std::abs(maxDbm - m_pendingMaxDbm) < 0.01f;
        const bool pendingFromAutoFloor = m_pendingDbmRangeEchoFromAutoFloor;
        const bool autoFloorMovedPastEcho = pendingFromAutoFloor
            && !isDraggingDbmScale()
            && (std::abs(minDbm - (m_refLevel - m_dynamicRange))
                    > kDbmReleasePreviewChangeThresholdDb
                || std::abs(maxDbm - m_refLevel)
                    > kDbmReleasePreviewChangeThresholdDb);
        if (!matchesPending) {
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            if (m_pendingDbmRangeEchoStartMs <= 0
                || nowMs - m_pendingDbmRangeEchoStartMs <= kDbmRangeHandshakeTimeoutMs) {
                return;
            }
        }
        preserveFrameTransition = matchesPending;
        m_pendingDbmRangeEcho = false;
        m_pendingDbmRangeEchoFromAutoFloor = false;
        m_pendingDbmRangeEchoStartMs = 0;
        if (matchesPending && autoFloorMovedPastEcho) {
            clearDbmReleaseRebase();
            sendNoiseFloorRangeCommand(QDateTime::currentMSecsSinceEpoch(), true);
            return;
        }
    }

    applyDbmRangeImmediate(minDbm, maxDbm, preserveFrameTransition);
}

void SpectrumWidget::cancelPendingDbmRangeChange()
{
    m_pendingDbmRangeEcho = false;
    m_pendingDbmRangeEchoFromAutoFloor = false;
    m_pendingDbmRangeEchoStartMs = 0;
    clearDbmReleaseRebase();
    m_resetFftSmoothingOnNextFrame = true;
}

void SpectrumWidget::applyDbmRangeImmediate(float minDbm, float maxDbm, bool preserveFrameTransition)
{
    if (!clampDbmRange(minDbm, maxDbm)) {
        return;
    }
    const float clampedMinDbm = minDbm;
    float ref = maxDbm;
    float dyn = maxDbm - clampedMinDbm;
    if (m_noiseFloorEnable && m_radioOwnsDbmScale && !m_panBinsAbsolute
        && !m_kiwiSdrWaterfallActive) {
        // Radio endpoints describe the pixel encoder. Preserve the current
        // floor placement when the span changes; settled bins choose the axis.
        ref = std::max(m_noiseFloorBaselineValid
                          ? m_noiseFloorBaselineDbm + m_noiseFloorTargetFrac * dyn
                          : m_refLevel,
                       kMinDisplayDbm + dyn);
    }
    if (ref == m_refLevel && dyn == m_dynamicRange) {
        return;
    }
    if (!preserveFrameTransition) {
        clearDbmReleaseRebase();
    }
    m_refLevel     = ref;
    m_dynamicRange = dyn;
    m_resetFftSmoothingOnNextFrame = true;
    resetNoiseFloorBaseline();
    if (m_noiseFloorEnable) {
        // Do not repaint the radio-owned range as an intermediate state when
        // client-side auto floor is about to place the trace on the next frame.
        armNoiseFloorFastLock(5, 1);
        if (m_radioOwnsDbmScale && !m_panBinsAbsolute && !m_kiwiSdrWaterfallActive) {
            prepareForFftScaleChange();
        }
    } else {
        markDbmScaleDirty("dbmRange");
    }
}

// ─── Slice color table (shared via SliceColors.h) ────────────────────────────

// Variant that respects the SliceLetterDisplay mode (#2606): when set to
// RadioIndexed, the colour follows the radio-provided per-client letter
// rather than the global slice id so the slice marker / passband colour
// keeps pace with the badge above the VFO.
static QColor sliceColorForOverlay(const SpectrumWidget::SliceOverlay& so) {
    const int colourIdx = SliceLabel::displayColorIndex(so.sliceId, so.perClientLetter);
    if (so.isActive) return SliceColorManager::instance().activeColor(colourIdx);
    return SliceColorManager::instance().dimColor(colourIdx);
}

// ─── Multi-slice overlay management ──────────────────────────────────────────

int SpectrumWidget::overlayIndex(int sliceId) const
{
    for (int i = 0; i < m_sliceOverlays.size(); ++i)
        if (m_sliceOverlays[i].sliceId == sliceId) return i;
    return -1;
}

const SpectrumWidget::SliceOverlay* SpectrumWidget::activeOverlay() const
{
    for (const auto& o : m_sliceOverlays)
        if (o.isActive) return &o;
    return m_sliceOverlays.isEmpty() ? nullptr : &m_sliceOverlays.first();
}

const SpectrumWidget::SliceOverlay* SpectrumWidget::txOverlay() const
{
    for (const auto& o : m_sliceOverlays)
        if (o.isTxSlice) return &o;
    return nullptr;
}

void SpectrumWidget::beginTxDbmRangeFreeze()
{
    if (!txWaterfallAffectsThisPan()) {
        resetTxDbmRangeFreeze();
        return;
    }

    const float frozenMinDbm = std::max(m_refLevel - m_dynamicRange, kMinDisplayDbm);
    m_txDbmRangeFrozen = true;
    m_txFrozenMinDbm = frozenMinDbm;
    m_txFrozenMaxDbm = m_refLevel;
    m_txSourceMinDbm = frozenMinDbm;
    m_txSourceMaxDbm = m_refLevel;
    m_txDeferredDbmRangeValid = false;
    m_txDeferredMinDbm = 0.0f;
    m_txDeferredMaxDbm = 0.0f;

    m_pendingDbmRangeEcho = false;
    m_pendingDbmRangeEchoFromAutoFloor = false;
    m_pendingDbmRangeEchoStartMs = 0;
    clearDbmReleaseRebase();
}

void SpectrumWidget::endTxDbmRangeFreeze()
{
    const bool applyDeferred = m_txDbmRangeFrozen && m_txDeferredDbmRangeValid;
    const float deferredMinDbm = m_txDeferredMinDbm;
    const float deferredMaxDbm = m_txDeferredMaxDbm;

    resetTxDbmRangeFreeze();

    if (applyDeferred)
        applyDbmRangeImmediate(deferredMinDbm, deferredMaxDbm);
}

void SpectrumWidget::resetTxDbmRangeFreeze()
{
    m_txDbmRangeFrozen = false;
    m_txFrozenMinDbm = 0.0f;
    m_txFrozenMaxDbm = 0.0f;
    m_txSourceMinDbm = 0.0f;
    m_txSourceMaxDbm = 0.0f;
    m_txDeferredDbmRangeValid = false;
    m_txDeferredMinDbm = 0.0f;
    m_txDeferredMaxDbm = 0.0f;
}

void SpectrumWidget::deferTxDbmRange(float minDbm, float maxDbm)
{
    const float clampedMinDbm = std::max(minDbm, kMinDisplayDbm);
    const float clampedMaxDbm = std::max(maxDbm, clampedMinDbm + 10.0f);

    m_txSourceMinDbm = clampedMinDbm;
    m_txSourceMaxDbm = clampedMaxDbm;
    m_txDeferredDbmRangeValid = true;
    m_txDeferredMinDbm = clampedMinDbm;
    m_txDeferredMaxDbm = clampedMaxDbm;
}

void SpectrumWidget::reprojectBinsToFrozenTxDbmRange(QVector<float>& bins) const
{
    if (!m_txDbmRangeFrozen || bins.isEmpty())
        return;

    const float sourceRange = m_txSourceMaxDbm - m_txSourceMinDbm;
    const float targetRange = m_txFrozenMaxDbm - m_txFrozenMinDbm;
    if (sourceRange <= 0.0f || targetRange <= 0.0f)
        return;
    if (std::abs(m_txSourceMinDbm - m_txFrozenMinDbm) < 0.01f &&
        std::abs(m_txSourceMaxDbm - m_txFrozenMaxDbm) < 0.01f) {
        return;
    }

    for (float& bin : bins) {
        if (!std::isfinite(bin))
            continue;
        const float frac = (m_txSourceMaxDbm - bin) / sourceRange;
        bin = m_txFrozenMaxDbm - frac * targetRange;
    }
}

void SpectrumWidget::setTransmitting(bool tx)
{
    if (tx && !m_transmitting) {
        m_preTxAutoBlack = m_autoBlackThresh;  // save before TX
        m_nextFallbackWaterfallRowMs = 0;      // first TX FFT row should render immediately
        beginTxDbmRangeFreeze();
    }
    if (!tx && m_transmitting) {
        m_autoBlackThresh = m_preTxAutoBlack;  // restore after TX
        m_hasNativeWaterfall = false;  // wait for native tiles to resume
        m_wfPrevTimecode   = 0;
        m_wfPrevTimecodeMs = 0;
        m_txEndMs = QDateTime::currentMSecsSinceEpoch(); // post-TX blanking (#2117)
        resetWfBlankerState();                            // forget stale TX-era blanker rows
        // Drop the FFT trace's client-side EMA so the first clean RX frame is
        // taken raw instead of weighted against TX-contaminated history. During
        // the UNKEY_REQUESTED window the radio keeps streaming TX-contaminated
        // FFT frames (#1927); those poison m_smoothed, and at SMOOTH_ALPHA=0.35
        // the EMA otherwise takes ~5-7 frames (~200-300 ms at 25 fps) to wash
        // out, leaving the displayed floor visibly elevated after key-up (#3804).
        // This does not address the radio firmware's own averaging buffer, which
        // is the dominant slow-decay source and is not client-fixable.
        m_resetFftSmoothingOnNextFrame = true;
        endTxDbmRangeFreeze();
    }
    m_transmitting = tx;
}

void SpectrumWidget::setTxWaterfallSlice(double freqMhz, int filterLowHz,
                                         int filterHighHz, bool xitOn,
                                         int xitFreq)
{
    const bool valid = freqMhz > 0.0 && filterHighHz > filterLowHz;
    const bool changed =
        m_txWaterfallSliceValid != valid ||
        m_txWaterfallFreqMhz != freqMhz ||
        m_txWaterfallFilterLowHz != filterLowHz ||
        m_txWaterfallFilterHighHz != filterHighHz ||
        m_txWaterfallXitOn != xitOn ||
        m_txWaterfallXitFreq != xitFreq;

    m_txWaterfallSliceValid = valid;
    m_txWaterfallFreqMhz = freqMhz;
    m_txWaterfallFilterLowHz = filterLowHz;
    m_txWaterfallFilterHighHz = filterHighHz;
    m_txWaterfallXitOn = xitOn;
    m_txWaterfallXitFreq = xitFreq;

    if (changed && m_transmitting) {
        if (txWaterfallAffectsThisPan()) {
            if (!m_txDbmRangeFrozen)
                beginTxDbmRangeFreeze();
        } else if (m_txDbmRangeFrozen) {
            endTxDbmRangeFreeze();
        }
    }
}

void SpectrumWidget::clearTxWaterfallSlice()
{
    if (!m_txWaterfallSliceValid &&
        m_txWaterfallFreqMhz == 0.0 &&
        m_txWaterfallFilterLowHz == 0 &&
        m_txWaterfallFilterHighHz == 0 &&
        !m_txWaterfallXitOn &&
        m_txWaterfallXitFreq == 0) {
        return;
    }

    m_txWaterfallSliceValid = false;
    m_txWaterfallFreqMhz = 0.0;
    m_txWaterfallFilterLowHz = 0;
    m_txWaterfallFilterHighHz = 0;
    m_txWaterfallXitOn = false;
    m_txWaterfallXitFreq = 0;

    if (m_transmitting) {
        if (m_txDbmRangeFrozen)
            endTxDbmRangeFreeze();
    }
}

bool SpectrumWidget::txWaterfallMaskRange(double& lowMhz, double& highMhz) const
{
    if (m_txWaterfallSliceValid &&
        m_txWaterfallFreqMhz > 0.0 &&
        m_txWaterfallFilterHighHz > m_txWaterfallFilterLowHz) {
        const double txCarrierMhz =
            m_txWaterfallFreqMhz +
            (m_txWaterfallXitOn ? m_txWaterfallXitFreq / 1.0e6 : 0.0);
        lowMhz = txCarrierMhz + m_txWaterfallFilterLowHz / 1.0e6;
        highMhz = txCarrierMhz + m_txWaterfallFilterHighHz / 1.0e6;
        if (lowMhz > highMhz)
            std::swap(lowMhz, highMhz);
        return true;
    }

    if (const SliceOverlay* tx = txOverlay()) {
        if (tx->freqMhz > 0.0 && tx->filterHighHz > tx->filterLowHz) {
            const double txCarrierMhz =
                tx->freqMhz + (tx->xitOn ? tx->xitFreq / 1.0e6 : 0.0);
            lowMhz = txCarrierMhz + tx->filterLowHz / 1.0e6;
            highMhz = txCarrierMhz + tx->filterHighHz / 1.0e6;
            if (lowMhz > highMhz)
                std::swap(lowMhz, highMhz);
            return true;
        }
    }

    return false;
}

bool SpectrumWidget::txWaterfallAffectsThisPan() const
{
    double txLowMhz = 0.0;
    double txHighMhz = 0.0;
    if (!txWaterfallMaskRange(txLowMhz, txHighMhz))
        return m_hasTxSlice;

    if (m_bandwidthMhz <= 0.0)
        return m_hasTxSlice;

    const double panLowMhz = m_centerMhz - m_bandwidthMhz / 2.0;
    const double panHighMhz = m_centerMhz + m_bandwidthMhz / 2.0;
    const double edgePadMhz = width() > 0
        ? m_bandwidthMhz / static_cast<double>(width())
        : 0.0;

    return txHighMhz >= panLowMhz - edgePadMhz &&
           txLowMhz <= panHighMhz + edgePadMhz;
}

void SpectrumWidget::setSliceOverlay(int sliceId, double freq, int fLow, int fHigh,
                                     bool tx, bool active, const QString& mode,
                                     int rttyMark, int rttyShift,
                                     bool ritOn, int ritFreq,
                                     bool xitOn, int xitFreq,
                                     bool diversity, bool diversityParent,
                                     bool diversityChild, int diversityIndex, bool rttyMarkRelative)
{
    int idx = overlayIndex(sliceId);
    if (idx < 0) {
        SliceOverlay o;
        o.sliceId = sliceId; o.freqMhz = freq;
        o.filterLowHz = fLow; o.filterHighHz = fHigh;
        o.isTxSlice = tx; o.isActive = active;
        o.diversity = diversity;
        o.diversityParent = diversityParent;
        o.diversityChild = diversityChild;
        o.diversityIndex = diversityIndex;
        o.mode = mode; o.rttyMark = rttyMark; o.rttyShift = rttyShift;
        o.rttyMarkRelative = rttyMarkRelative;
        o.ritOn = ritOn; o.ritFreq = ritFreq;
        o.xitOn = xitOn; o.xitFreq = xitFreq;
        m_sliceOverlays.append(o);
        markFrequencyOverlayDirty("sliceAdd");
    } else {
        auto& o = m_sliceOverlays[idx];
        const bool frequencyChanged = o.freqMhz != freq;
        const bool otherFieldsChanged =
            o.filterLowHz != fLow || o.filterHighHz != fHigh ||
            o.isTxSlice != tx || o.isActive != active || o.mode != mode ||
            o.rttyMark != rttyMark || o.rttyShift != rttyShift || o.rttyMarkRelative != rttyMarkRelative ||
            o.ritOn != ritOn || o.ritFreq != ritFreq ||
            o.xitOn != xitOn || o.xitFreq != xitFreq ||
            o.diversity != diversity || o.diversityParent != diversityParent ||
            o.diversityChild != diversityChild || o.diversityIndex != diversityIndex;
        const OverlayRepaint repaint = overlayRepaintForSliceChange(
            frequencyChanged, otherFieldsChanged, cursorReadoutShowing());
        if (repaint == OverlayRepaint::None)
            return;
        o.freqMhz = freq; o.filterLowHz = fLow; o.filterHighHz = fHigh;
        o.isTxSlice = tx; o.isActive = active;
        o.diversity = diversity;
        o.diversityParent = diversityParent;
        o.diversityChild = diversityChild;
        o.diversityIndex = diversityIndex;
        o.mode = mode; o.rttyMark = rttyMark; o.rttyShift = rttyShift;
        o.rttyMarkRelative = rttyMarkRelative;
        o.ritOn = ritOn; o.ritFreq = ritFreq;
        o.xitOn = xitOn; o.xitFreq = xitFreq;
        if (repaint == OverlayRepaint::FrequencyLayer) {
            markFrequencyOverlayDirty();
        } else {
            markOverlayDirty("slice");
        }
    }
    scheduleAdaptiveAccessibilityUpdate();
}

void SpectrumWidget::setSliceOverlayInCapture(int sliceId, bool inCapture)
{
    const int index = overlayIndex(sliceId);
    if (index < 0 || m_sliceOverlays[index].inCapture == inCapture) { return; }
    m_sliceOverlays[index].inCapture = inCapture;
    markFrequencyOverlayDirty("sliceCapture");
}

void SpectrumWidget::setSliceOverlayMarkerStyle(int sliceId, int markerWidth, bool filterEdgesHidden)
{
    int idx = overlayIndex(sliceId);
    if (idx < 0) return;
    auto& o = m_sliceOverlays[idx];
    if (o.markerWidth == markerWidth && o.filterEdgesHidden == filterEdgesHidden) return;
    o.markerWidth = markerWidth;
    o.filterEdgesHidden = filterEdgesHidden;
    markFrequencyOverlayDirty("sliceStyle");
}

void SpectrumWidget::setSliceOverlayAdaptive(int sliceId, bool enabled)
{
    int idx = overlayIndex(sliceId);
    if (idx < 0) return;
    auto& o = m_sliceOverlays[idx];
    if (o.adaptiveEnabled == enabled) return;
    o.adaptiveEnabled = enabled;
    scheduleAdaptiveAccessibilityUpdate();
    markFrequencyOverlayDirty("sliceAdaptive");
}

void SpectrumWidget::setSliceOverlayAdaptiveActive(int sliceId, bool active)
{
    int idx = overlayIndex(sliceId);
    if (idx < 0) return;
    auto& o = m_sliceOverlays[idx];
    if (o.adaptiveActive == active) return;
    o.adaptiveActive = active;
    scheduleAdaptiveAccessibilityUpdate();
    markFrequencyOverlayDirty("sliceAdaptive");
}

QString SpectrumWidget::accessibleAdaptiveFilterSummary() const
{
    QStringList markers;
    for (const SliceOverlay& overlay : m_sliceOverlays) {
        if (!hasAdaptiveFilterMarkers(overlay)) {
            continue;
        }
        const qint64 edge1 = qAbs(qint64{overlay.filterLowHz});
        const qint64 edge2 = qAbs(qint64{overlay.filterHighHz});
        const QString status = overlay.adaptiveActive ? tr("AUTO engaged") : tr("AUTO idle");
        const QString summary = tr("Slice %1. %2. Audio low cut %L3 Hz. High cut %L4 Hz.")
            .arg(SliceLabel::plainText(overlay.sliceId, overlay.perClientLetter), status)
            .arg(std::min(edge1, edge2))
            .arg(std::max(edge1, edge2));
        if (overlay.isActive) {
            markers.prepend(summary);
        } else {
            markers.append(summary);
        }
    }
    return markers.isEmpty() ? tr("No adaptive RX filter markers on this panadapter.")
                             : markers.join(QLatin1Char(' '));
}

void SpectrumWidget::scheduleAdaptiveAccessibilityUpdate()
{
    if (isVisible() && QAccessible::isActive() && !m_adaptiveAccessibilityTimer.isActive()) {
        m_adaptiveAccessibilityTimer.start();
    }
}

void SpectrumWidget::setCapturePlacementAction(QAction* action)
{
    m_capturePlacementAction = action;
}

QAction* SpectrumWidget::capturePlacementAction() const
{
    return m_capturePlacementAction.data();
}

void SpectrumWidget::setCenterLockSliceId(int sliceId)
{
    if (m_centerLockSliceId == sliceId) {
        return;
    }
    m_centerLockSliceId = sliceId;
    updateAccessibleStateDescription();
    QAccessibleValueChangeEvent event(this, sliceId);
    QAccessible::updateAccessibility(&event);
    markFrequencyOverlayDirty("centerLock");
}

void SpectrumWidget::setViewLocked(bool locked)
{
    if (m_viewLocked == locked) {
        return;
    }
    if (locked) {
        // A restore or the bridge can lock mid-gesture. The span gesture is
        // dropped, not landed. A pan drag goes inert under the lock, so the
        // owner re-pushes the radio's range once it is released.
        discardSpanGesture();
        if (m_draggingPan && !m_kiwiSdrDisplaySourceKiwi) {
            deferIncomingRange(m_centerMhz, m_bandwidthMhz);
        }
    }
    m_viewLocked = locked;
    if (m_viewLockBtn) {
        const QSignalBlocker blocker(m_viewLockBtn);
        m_viewLockBtn->setChecked(locked);
        m_viewLockBtn->setText(locked ? QString::fromUtf8("\xF0\x9F\x94\x92")    // 🔒
                                      : QString::fromUtf8("\xF0\x9F\x94\x93"));  // 🔓
    }
    // Engaging mid-drag must stop an edge pan already in flight.
    if (locked && m_vfoDragEdgePanTimer && m_vfoDragEdgePanTimer->isActive()) {
        m_vfoDragEdgePanTimer->stop();
    }
    setBandSegmentZoomAvailable(m_bandSegZoomAvailable, m_bandSegZoomNativeSpan,
                                m_bandSegZoomBlockedReason);
    setSpanControlPlacement(m_spanControlLive, m_spanControlRadioWide, m_spanControlFixed);
    updateAccessibleStateDescription();
    QAccessibleEvent event(this, QAccessible::DescriptionChanged);
    QAccessible::updateAccessibility(&event);
}

double SpectrumWidget::viewLockHoldBandwidthMhz() const
{
    return PanViewLockPolicy::holdBandwidthMhz(effectiveBandwidthMhz(), m_bandwidthMhz,
                                               m_viewHoldFraction);
}

QString SpectrumWidget::viewLockZoomTip() const
{
    return tr("Lock view is on: unlock the view to zoom.");
}

bool SpectrumWidget::frequencyInView(double mhz) const
{
    return PanViewLockPolicy::targetInView(mhz, m_centerMhz, viewLockHoldBandwidthMhz());
}

void SpectrumWidget::setViewHoldFraction(double fraction)
{
    m_viewHoldFraction = std::clamp(fraction, 0.0, 1.0);
    updateViewLockToolTip();
}

void SpectrumWidget::setViewLockAvailable(bool available, const QString& reason)
{
    m_viewLockAvailable = available;
    m_viewLockUnavailableReason = reason;
    if (m_viewLockBtn) {
        m_viewLockBtn->setEnabled(available);
    }
    updateViewLockToolTip();
}

void SpectrumWidget::updateViewLockToolTip()
{
    if (!m_viewLockBtn) {
        return;
    }
    QString text = m_viewLockUnavailableReason;
    if (m_viewLockAvailable) {
        text = tr("Lock view: freeze this panadapter's frequency range. Panning "
                  "and zooming are off and a dragged slice stops at the edge; "
                  "jumping to an off-screen frequency still moves the view.");
        if (m_viewHoldFraction < 1.0) {
            text += QLatin1Char(' ')
                + tr("This radio holds only the middle %1% of the display.")
                      .arg(qRound(m_viewHoldFraction * 100.0));
        }
    }
    m_viewLockBtn->setToolTip(text);
    m_viewLockBtn->setAccessibleDescription(text);
}

void SpectrumWidget::setSliceLinkPairs(const QVector<SliceLinkPair>& pairs)
{
    if (m_sliceLinkPairs == pairs) {
        return;
    }
    m_sliceLinkPairs = pairs;
    updateAccessibleStateDescription();
    QAccessibleEvent event(this, QAccessible::DescriptionChanged);
    QAccessible::updateAccessibility(&event);
    markFrequencyOverlayDirty("sliceLink");
}

// Center Lock and Slice Link share the widget-level accessible description,
// so it is composed from both states — neither setter may overwrite the
// other's announcement (screen readers hold only one description per widget).
void SpectrumWidget::updateAccessibleStateDescription()
{
    QStringList parts;
    if (m_centerLockSliceId >= 0) {
        QString sliceName = QString::number(m_centerLockSliceId);
        const int overlay = overlayIndex(m_centerLockSliceId);
        if (overlay >= 0) {
            sliceName = SliceLabel::unicodeForm(
                m_sliceOverlays.at(overlay).sliceId,
                m_sliceOverlays.at(overlay).perClientLetter);
        }
        parts << tr("Center Lock enabled for Slice %1").arg(sliceName);
    } else {
        parts << tr("Center Lock is off");
    }
    if (m_viewLocked) {
        parts << tr("View locked");
    }
    for (const SliceLinkPair& pair : std::as_const(m_sliceLinkPairs)) {
        QString aName = QString::number(pair.aSliceId);
        QString bName = QString::number(pair.bSliceId);
        for (const SliceLinkCandidate& candidate :
             std::as_const(m_sliceLinkCandidates)) {
            if (candidate.sliceId == pair.aSliceId) {
                aName = candidate.display;
            } else if (candidate.sliceId == pair.bSliceId) {
                bName = candidate.display;
            }
        }
        parts << (pair.suspended
                      ? tr("Slice Link %1 to %2 suspended; a member is "
                           "VFO-locked").arg(aName, bName)
                      : tr("Slice Link %1 to %2 active").arg(aName, bName));
    }
    setAccessibleDescription(parts.join(QStringLiteral("; ")));
}

void SpectrumWidget::setSliceLinkCandidates(
    const QVector<SliceLinkCandidate>& candidates)
{
    m_sliceLinkCandidates = candidates;
    updateAccessibleStateDescription();
}

void SpectrumWidget::setSliceOverlayFreq(int sliceId, double freqMhz)
{
    for (auto& so : m_sliceOverlays) {
        if (so.sliceId == sliceId) {
            if (so.freqMhz == freqMhz) return;  // unchanged — no repaint needed
            so.freqMhz = freqMhz;
            // Repaint so markers reflect the new frequency (#1272).
            if (overlayRepaintForSliceChange(true, false, cursorReadoutShowing())
                    == OverlayRepaint::FrequencyLayer) {
                markFrequencyOverlayDirty();
            } else {
                markOverlayDirty("slice");
            }
            return;
        }
    }
}

void SpectrumWidget::setSliceOverlayLetter(int sliceId, const QString& letter)
{
    for (auto& so : m_sliceOverlays) {
        if (so.sliceId == sliceId) {
            if (so.perClientLetter == letter) return;
            so.perClientLetter = letter;
            scheduleAdaptiveAccessibilityUpdate();
            markFrequencyOverlayDirty("sliceLetter");
            return;
        }
    }
}

void SpectrumWidget::removeSliceOverlay(int sliceId)
{
    int idx = overlayIndex(sliceId);
    if (idx < 0) {
        return;
    }
    m_sliceOverlays.remove(idx);
    scheduleAdaptiveAccessibilityUpdate();
    markFrequencyOverlayDirty("sliceRemove");
}

void SpectrumWidget::setSplitPair(int rxSliceId, int txSliceId)
{
    bool changed = false;
    for (auto& so : m_sliceOverlays) {
        int nextPartner = -1;
        if (rxSliceId >= 0 && txSliceId >= 0) {
            if (so.sliceId == rxSliceId) {
                nextPartner = txSliceId;
            } else if (so.sliceId == txSliceId) {
                nextPartner = rxSliceId;
            }
        }
        if (so.splitPartnerId != nextPartner) {
            so.splitPartnerId = nextPartner;
            changed = true;
        }
    }
    if (changed) {
        markFrequencyOverlayDirty("splitPair");
    }
}

QVariantMap SpectrumWidget::automationSliceOverlay(int sliceId) const
{
    const int index = overlayIndex(sliceId);
    if (index < 0) {
        return {};
    }
    const SliceOverlay& overlay = m_sliceOverlays.at(index);
    return {
        {QStringLiteral("splitPartnerId"), overlay.splitPartnerId},
        {QStringLiteral("markerWidth"), overlay.markerWidth},
        {QStringLiteral("filterEdgesHidden"), overlay.filterEdgesHidden},
        {QStringLiteral("adaptiveEnabled"), overlay.adaptiveEnabled},
        {QStringLiteral("adaptiveActive"), overlay.adaptiveActive},
    };
}

// ─── Legacy single-slice convenience wrappers ────────────────────────────────

void SpectrumWidget::setVfoFrequency(double freqMhz)
{
    auto* o = const_cast<SliceOverlay*>(activeOverlay());
    if (!o) { return; }
    o->freqMhz = freqMhz;
    if (overlayRepaintForSliceChange(true, false, cursorReadoutShowing())
            == OverlayRepaint::FrequencyLayer) {
        markFrequencyOverlayDirty();
    } else {
        markOverlayDirty("slice");
    }
}

void SpectrumWidget::setVfoFilter(int lowHz, int highHz)
{
    auto* o = const_cast<SliceOverlay*>(activeOverlay());
    if (!o || (o->filterLowHz == lowHz && o->filterHighHz == highHz)) {
        return;
    }
    o->filterLowHz = lowHz;
    o->filterHighHz = highHz;
    scheduleAdaptiveAccessibilityUpdate();
    markFrequencyOverlayDirty("vfoFilter");
}

void SpectrumWidget::setSliceInfo(int sliceId, bool isTxSlice)
{
    int idx = overlayIndex(sliceId);
    if (idx < 0 || m_sliceOverlays[idx].isTxSlice == isTxSlice) {
        return;
    }
    m_sliceOverlays[idx].isTxSlice = isTxSlice;
    markFrequencyOverlayDirty("sliceInfo");
}

void SpectrumWidget::updateSpectrum(const QVector<float>& binsDbm, const SpectrumDecodeScale& decodeScale,
                                    bool heldForPresentation)
{
    ++m_fftFrameSequence;
    PerfUpdateScope perfScope(PerfUpdateScope::Kind::Panadapter);
    m_panStats.updateSpectrumCalls++;
    struct IngestCost {
        quint64& acc;
        QElapsedTimer t;
        explicit IngestCost(quint64& a) : acc(a) { t.start(); }
        ~IngestCost() { acc += static_cast<quint64>(t.nsecsElapsed() / 1000); }
    } panStatsIngestCost(m_panStats.updateSpectrumUs);
    if (!binsDbm.isEmpty()) {
        recordPanadapterFrame();
        if (PerfTelemetry::instance().enabled())
            PerfTelemetry::instance().recordPanFrame();
    }

    QVector<float> txRangeAdjustedBins;
    QVector<float> adjustedBins;
    const QVector<float>* spectrumBins = &binsDbm;
    if (m_txDbmRangeFrozen && m_transmitting && !binsDbm.isEmpty()) {
        txRangeAdjustedBins = binsDbm;
        reprojectBinsToFrozenTxDbmRange(txRangeAdjustedBins);
        spectrumBins = &txRangeAdjustedBins;
    }

    // The stream decoder switches to the requested dBm range immediately, but
    // the radio can continue sending FFT frames encoded with the old range for
    // several hundred milliseconds. Carry the observation's decoder scale and
    // compare in-flight apertures against the last corrected frame before the
    // trace, floor tracker, waterfall fallback, or 3D history consume it.
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (m_dbmReleaseRebaseUntilMs > 0 && nowMs > m_dbmReleaseRebaseUntilMs) {
        clearDbmReleaseRebase();
    }
    if (decodeScale.valid() && !m_panBinsAbsolute && !m_txDbmRangeFrozen) {
        DbmRangeTransition::Evaluation evaluation =
            m_dbmFrameGuard.evaluate(*spectrumBins, m_bins, decodeScale, nowMs);
        if (evaluation.useRebasedBins) {
            adjustedBins = std::move(evaluation.rebasedBins);
            spectrumBins = &adjustedBins;
        }
        if (evaluation.newEncodingObserved) {
            clearDbmReleaseRebase(false);
        }
    } else if (m_dbmReleaseRebaseUntilMs > 0) {
        const QVector<float>& sourceBins = *spectrumBins;
        const float oldRange =
            m_dbmReleasePreviewOldMaxDbm - m_dbmReleasePreviewOldMinDbm;
        const float newRange =
            m_dbmReleasePreviewNewMaxDbm - m_dbmReleasePreviewNewMinDbm;
        if (oldRange <= 0.0f || newRange <= 0.0f) {
            clearDbmReleaseRebase();
        } else if (!m_bins.isEmpty() && m_bins.size() == sourceBins.size()) {
            DbmRangeTransition::Evaluation evaluation =
                DbmRangeTransition::evaluate(
                    sourceBins, m_bins,
                    m_dbmReleasePreviewOldMinDbm,
                    m_dbmReleasePreviewOldMaxDbm,
                    m_dbmReleasePreviewNewMinDbm,
                    m_dbmReleasePreviewNewMaxDbm,
                    kDbmReleaseRebaseMinImprovementDb);
            if (evaluation.useRebasedBins) {
                adjustedBins = std::move(evaluation.rebasedBins);
                spectrumBins = &adjustedBins;
            } else if (evaluation.newEncodingObserved) {
                clearDbmReleaseRebase();
            }
        }
    }

    // The frame's own decode scale when the stream reports one, else the
    // encoder range the widget holds as the frame arrives.
    const SpectrumTraceBins::FrameCapture::Encoder traceEncoder = decodeScale.valid()
        ? SpectrumTraceBins::FrameCapture::Encoder{true, decodeScale.minDbm,
                                                   decodeScale.maxDbm, m_encoderYPixels}
        : SpectrumTraceBins::FrameCapture::Encoder{m_encoderRangeValid, m_encoderMinDbm,
                                                   m_encoderMaxDbm, m_encoderYPixels};
    m_traceCapture.ingest(binsDbm, m_fftFrameSequence, m_centerMhz, m_bandwidthMhz,
                          spectrumBins == &adjustedBins, traceEncoder, heldForPresentation);

    if (m_resetFftSmoothingOnNextFrame || !m_clientFftSmoothing) {
        m_smoothed = *spectrumBins;
        m_resetFftSmoothingOnNextFrame = false;
        m_fftFallbackSeedMask.clear();
    } else if (m_smoothed.size() != spectrumBins->size()) {
        m_smoothed = *spectrumBins;
        m_fftFallbackSeedMask.clear();
    } else {
        const bool seedFallbackBins =
            m_fftFallbackSeedMask.size() == spectrumBins->size();
        for (int i = 0; i < spectrumBins->size(); ++i) {
            if (seedFallbackBins && m_fftFallbackSeedMask[i]) {
                m_smoothed[i] = (*spectrumBins)[i];
            } else {
                m_smoothed[i] = SMOOTH_ALPHA * (*spectrumBins)[i]
                    + (1.0f - SMOOTH_ALPHA) * m_smoothed[i];
            }
        }
        m_fftFallbackSeedMask.clear();
    }
    m_bins = *spectrumBins;
    // Decoder floor clipping affects the shared FLEX FFT input, not only the
    // 3D renderer. Recover the radio encoder aperture for 2D as well, even when
    // client-side automatic floor placement is disabled.
    requestFlexRadioHeadroom(nowMs);
    syncDssRangeFromFreshZoomFrame(*spectrumBins);

    if (m_kiwiSdrWaterfallActive) {
        // The cached Flex FFT trace (m_bins, updated above) stays current for an
        // immediate source switch. Warm the small hidden-Flex DSS live ring too,
        // so switching back to Flex shows current 3D history instead of an old
        // surface that refills over ~96 frames (#4081). The deep retained DSS
        // history is already released for hidden sources (capacity 0), so
        // pushDssRowForWaterfallStream() keeps only the small live surface warm
        // and retains no scrollback (#4083). Then stop: hidden Flex frames must
        // not drive fallback waterfall rows or schedule QRhi redraws for the
        // visible Kiwi view.
        pushDssRowForWaterfallStream(false, m_bins);
        return;
    }

    if (!m_kiwiSdrWaterfallActive) {
        // ── Live noise floor measurement (two-pass trimmed mean) ─────────
        // Same technique as the waterfall auto-black: compute the mean of ALL
        // bins, then average only the bins at-or-below that mean. Signal peaks
        // inflate the first-pass mean and therefore exclude themselves from the
        // second pass, leaving only the flat noise baseline a human eye reads
        // as the noise floor on the scope.
        if (!spectrumBins->isEmpty()) {
            const float frameFloor = estimateNoiseFloorDbm(*spectrumBins);
            constexpr float kAlpha = 0.05f;  // ~20-frame window ≈ 0.8 s at 25 fps
            m_measuredNoiseFloorDbm = (m_measuredNoiseFloorDbm <= -500.0f)
                ? frameFloor
                : m_measuredNoiseFloorDbm * (1.0f - kAlpha)
                    + frameFloor * kAlpha;
            refreshAdaptiveMarkersForFloor();
        }

        // Noise-floor auto-adjust (Display → Floor slider) follows the visible
        // FFT source. Native Flex FFT frames drive it only while Flex is visible;
        // Kiwi rows update it from the Kiwi-derived FFT trace below.
        const bool useFreshLockFrame =
            m_noiseFloorFreshFrameCount > 0 && !spectrumBins->isEmpty();
        const bool noiseFloorFrameConsumed =
            updateNoiseFloorBaseline(useFreshLockFrame ? *spectrumBins : m_smoothed,
                                     useFreshLockFrame);
        if (useFreshLockFrame && noiseFloorFrameConsumed && m_noiseFloorFreshFrameCount > 0) {
            --m_noiseFloorFreshFrameCount;
        }
    }

    if (!m_kiwiSdrWaterfallActive) {
        updateAutoSquelchFromBins(*spectrumBins);
    }

    // Native VITA waterfall tiles are the primary RX source. If they stop
    // arriving, fall back to FFT-derived rows, but pace that fallback at the
    // current observed/requested waterfall cadence so slow rates do not look
    // falsely stale and so the rate slider still governs visible scrolling.
    if (m_transmitting) {
        // TX rendering is global, not limited to the pan that owns the TX
        // slice. Any pan whose visible range intersects the TX passband uses
        // the same paced FFT rows and TX filter mask; unrelated pans keep their
        // native waterfall path.
        const bool txAffectsPan = txWaterfallAffectsThisPan();
        if (txAffectsPan && m_showTxInWaterfall) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (m_nextFallbackWaterfallRowMs <= 0) {
                m_nextFallbackWaterfallRowMs = now;
            }
            if (now >= m_nextFallbackWaterfallRowMs) {
                const bool visibleStream = beginWaterfallStreamWrite(false);
                auto restoreStream = qScopeGuard([&] {
                    endWaterfallStreamWrite(false, visibleStream);
                });
                if (!m_waterfall.isNull()) {
                    pushWaterfallRow(*spectrumBins, m_waterfall.width());
                    m_nextFallbackWaterfallRowMs = now + waterfallFallbackIntervalMs();
                }
            }
        } else if (!txAffectsPan) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            updateNativeWaterfallFallbackState(now);
            if (!m_hasNativeWaterfall) {
                pushRxWaterfallFallbackIfDue(*spectrumBins, now);
            }
        }
    } else {
        // Suppress post-TX transient noise rows (#2117).  The receiver AGC
        // needs ~400 ms to settle after TX→RX; discard waterfall data during
        // that window so the user doesn't see the bright transient stripe.
        bool postTxBlanking = false;
        if (m_txEndMs > 0) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (now - m_txEndMs < kPostTxAgcSettleMs)
                postTxBlanking = true;
            else
                m_txEndMs = 0;
        }
        if (!postTxBlanking) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            updateNativeWaterfallFallbackState(now);
            if (!m_hasNativeWaterfall) {
                pushRxWaterfallFallbackIfDue(*spectrumBins, now);
            }
        }
    }

    m_lastFftFrameClock.restart();
    coalescedUpdate();
}

void SpectrumWidget::updateWaterfallRow(const QVector<float>& rawIntensity,
                                        double lowFreqMhz, double highFreqMhz,
                                        quint32 timecode, bool coherentSpectrumCoverage)
{
    PerfUpdateScope perfScope(PerfUpdateScope::Kind::Waterfall);
    // Native waterfall tiles carry intensity values (int16/128.0f, ~96-120 on HF).
    if (rawIntensity.isEmpty()) return;
    if (coherentSpectrumCoverage && (!std::isfinite(lowFreqMhz) || !std::isfinite(highFreqMhz)
        || lowFreqMhz < 0 || highFreqMhz <= lowFreqMhz)) { return; }
    // Record the extent this row claims, before any early-out below, so an
    // automated pan/waterfall alignment check sees what the producer asserted
    // even when the row is not rendered (e.g. the Kiwi path).
    m_lastWfRowLowMhz = lowFreqMhz;
    m_lastWfRowHighMhz = highFreqMhz;
    ++m_panStats.nativeWaterfallCalls;
    if (m_kiwiSdrWaterfallActive) {
        ++m_panStats.nativeWaterfallHiddenCalls;
    }
    struct WaterfallIngestCost {
        quint64& acc;
        QElapsedTimer timer;
        explicit WaterfallIngestCost(quint64& value) : acc(value) { timer.start(); }
        ~WaterfallIngestCost() {
            acc += static_cast<quint64>(timer.nsecsElapsed() / 1000);
        }
    } ingestCost(m_panStats.nativeWaterfallUs);
    if (m_kiwiSdrWaterfallActive) {
        // The cached Flex viewport remains available for an immediate source
        // switch. Do not spend a full state swap, color conversion, viewport
        // write, and DSS update on data that cannot be displayed; the first
        // fresh Flex tile replaces the snapshot within one radio frame.
        return;
    }
    const bool visibleStream = beginWaterfallStreamWrite(false);
    auto restoreStream = qScopeGuard([&] {
        endWaterfallStreamWrite(false, visibleStream);
    });

    // Forward to GPU renderer (#502)


    if (m_waterfall.isNull()) return;

    // During TX, any pan that can see the TX passband uses FFT-derived rows as
    // the sole waterfall source. Mixing native tiles with FFT rows double-
    // advances the waterfall and produces timing/row artifacts.
    if (m_transmitting && txWaterfallAffectsThisPan()) return;

    // Suppress post-TX transient noise rows (#2117). The receiver AGC needs
    // ~400 ms to settle after TX→RX; discard waterfall data during that
    // window.
    if (m_txEndMs > 0) {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (now - m_txEndMs < kPostTxAgcSettleMs) return;
        m_txEndMs = 0;
    }

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const bool nativeFlex = !m_wfRateShapedLocally && !m_panBinsAbsolute
        && !coherentSpectrumCoverage && !m_transmitting;
    if (!nativeFlex || !m_hasNativeWaterfall) {
        m_wfPanFilter = {};
    }
    const QVector<float> binsIntensity = nativeFlex
        ? m_wfPanFilter.process(rawIntensity, lowFreqMhz, highFreqMhz, timecode,
                                m_wfMsPerRow, m_radioAutoBlackRaw)
        : rawIntensity;

    // Client-side auto-black: track the noise floor from tile data and adjust
    // the black threshold to sit just above it. This replaces the radio's
    // auto_black which targets SmartSDR's different rendering engine.
    // 16-bit rows record the estimate even while it is unused, so turning
    // auto-black on maps the rows already on screen correctly.
    const bool valueRows = !m_wfScrollback.enabled;
    if ((m_wfAutoBlack || valueRows) && !m_transmitting) {
        // Estimate noise floor from incoming tiles using a two-pass trimmed mean.
        // Freeze during TX; threshold is restored to pre-TX value on TX→RX transition.
        // Pass 1: compute overall mean (sampled every 8th bin for speed).
        float sum = 0;
        int count = 0;
        for (int i = 0; i < binsIntensity.size(); i += 8) {
            sum += binsIntensity[i];
            count++;
        }
        if (count > 0) {
            const float mean = sum / count;
            // Pass 2: mean of bins at or below overall mean — filters out
            // strong signals that would pull the noise floor estimate upward.
            float noiseSum = 0;
            int noiseCount = 0;
            for (int i = 0; i < binsIntensity.size(); i += 8) {
                if (binsIntensity[i] <= mean) {
                    noiseSum += binsIntensity[i];
                    noiseCount++;
                }
            }
            const float noiseFloor = (noiseCount > 0) ? (noiseSum / noiseCount) : mean;
            // Use noise floor directly as threshold — noise maps to black,
            // signals above stand out with better contrast.
            const float target = noiseFloor;
            // Smooth to prevent jitter
            m_autoBlackThresh = 0.95f * m_autoBlackThresh + 0.05f * target;
        }
    }

    m_hasNativeWaterfall = true;
    m_lastNativeTileMs = nowMs;
    m_waterfallFallbackActive = false;
    m_nextFallbackWaterfallRowMs = 0;
    m_nativeWaterfallFallbackHoldUntilMs = 0;

    const int destWidth = m_waterfall.width();
    if (destWidth <= 0) return;

    const int h = m_waterfall.height();
    if (h <= 1) return;

    int rowsToPush = kMaxWaterfallRowsPerUpdate;
    rowsToPush = std::min(rowsToPush, h - 1);

    // Render the tile row into a temporary scanline.
    // Per FlexRadio community guidance: tiles extend BEYOND the panadapter edges.
    // For each display pixel, calculate its frequency, then find the corresponding
    // tile bin via: binIdx = (freq - tileLowFreq) / binBandwidth.
    const int srcSize = binsIntensity.size();
    const double tileBw = (srcSize > 0) ? (highFreqMhz - lowFreqMhz) / srcSize : 0.0;
    const double displayBw = effectiveBandwidthMhz();
    const double panStartMhz = m_centerMhz - displayBw / 2.0;

    // One pair is filled: levels with scrollback on, values with it off.
    QVector<quint8> levels(valueRows ? 0 : destWidth, 0);
    QVector<quint8> supplementalLevels(valueRows ? 0 : destWidth, 0);
    QVector<quint16> values(valueRows ? destWidth : 0, WaterfallValue::kNoData);
    QVector<quint16> supplementalValues(valueRows ? destWidth : 0,
                                        WaterfallValue::kNoData);
    WaterfallValue::RowScale rowScale = tileRowScale();
    if (nativeFlex) {
        rowScale.high = m_wfPanFilter.displayBlackRaw();
    }
    if (tileBw > 0) {
        for (int x = 0; x < destWidth; ++x) {
            const double freq = panStartMhz + (static_cast<double>(x) / destWidth) * displayBw;
            const double binF = (freq - lowFreqMhz) / tileBw;
            const int binIdx = static_cast<int>(binF);
            if (binIdx >= 0 && binIdx < srcSize) {
                // Linear interpolation between adjacent bins
                const float frac = static_cast<float>(binF - binIdx);
                const float i0 = binsIntensity[binIdx];
                const float i1 = (binIdx + 1 < srcSize) ? binsIntensity[binIdx + 1] : i0;
                const float intensity = i0 + frac * (i1 - i0);
                if (valueRows) {
                    values[x] = WaterfallValue::encode(intensity);
                } else {
                    levels[x] = encodeWaterfallLevel(
                        intensityToWaterfallLevel(intensity, rowScale.high));
                }
            }

            // Preserve the complete native tile independently from the exact
            // viewport row above. The row-frequency shader consults this only
            // when a later pan asks for a frequency outside the viewport frame.
            const double supplementalBinF = std::clamp(
                (static_cast<double>(x) + 0.5)
                    / static_cast<double>(destWidth) * srcSize - 0.5,
                0.0, static_cast<double>(srcSize - 1));
            const int supplementalBin = std::clamp(
                static_cast<int>(std::floor(supplementalBinF)),
                0, srcSize - 1);
            const int supplementalNext =
                std::min(supplementalBin + 1, srcSize - 1);
            const float supplementalFrac = static_cast<float>(
                supplementalBinF - supplementalBin);
            const float supplementalIntensity =
                binsIntensity[supplementalBin]
                + supplementalFrac
                    * (binsIntensity[supplementalNext]
                       - binsIntensity[supplementalBin]);
            if (valueRows) {
                supplementalValues[x] =
                    WaterfallValue::encode(supplementalIntensity);
            } else {
                supplementalLevels[x] = encodeWaterfallLevel(
                    intensityToWaterfallLevel(supplementalIntensity, rowScale.high));
            }
        }
    }

    const double incomingSupplementalCenterMhz =
        (lowFreqMhz + highFreqMhz) * 0.5;
    const double incomingSupplementalBandwidthMhz =
        highFreqMhz - lowFreqMhz;
    const WaterfallBlankerFrameBundle incomingFrames{
        FrequencyFrame{m_centerMhz, displayBw},
        FrequencyFrame{incomingSupplementalCenterMhz,
                       incomingSupplementalBandwidthMhz},
    };
    WaterfallBlankerFrameBundle outputFrames = incomingFrames;
    bool blankerSubstitutedRow = false;

    // NB Waterfall Blanker (#277) — suppress impulse rows.
    // Skip entirely during TX: with show-tx-in-waterfall enabled, TX-era tiles
    // flow through and would otherwise poison the rolling baseline.  Post-TX,
    // real RX rows would then read as huge "impulses" against the suppressed
    // TX-era baseline, causing the blanker to substitute m_wfLastGoodLevels (a
    // TX-era row) for ~10–18 s while baseline slowly re-converges —
    // visible as a frozen, striped waterfall.  Freezing the ring across TX
    // means post-TX rows are compared against the pre-TX baseline instead.
    if (m_wfBlankerEnabled && !m_transmitting) {
        float rowSum = 0.0f;
        const int binCount = binsIntensity.size();
        for (int i = 0; i < binCount; ++i)
            rowSum += binsIntensity[i];
        const float rowMean = (binCount > 0) ? (rowSum / binCount) : 0.0f;

        // Compute rolling baseline
        float baseline = 0.0f;
        for (int i = 0; i < m_wfBlankerRingCount; ++i)
            baseline += m_wfBlankerRing[i];
        if (m_wfBlankerRingCount > 0)
            baseline /= m_wfBlankerRingCount;

        // Detect impulse (need ≥8 rows of history). The test depends on the
        // row's unit: a ratio for a tile, a dB difference for an absolute dB
        // row. The unit is the declared capability, not the sign of the data —
        // see WaterfallImpulseBlanker.h.
        const WaterfallImpulseBlanker::Decision blankerDecision =
            WaterfallImpulseBlanker::decide(
                m_panBinsAbsolute
                    ? WaterfallImpulseBlanker::RowKind::AbsoluteDb
                    : WaterfallImpulseBlanker::RowKind::TileIntensity,
                m_wfBlankerRingCount, baseline, rowMean, m_wfBlankerThreshold);
        if (blankerDecision.impulse) {
            // Impulse detected — replace the complete last-good capture. The
            // two pixel rows and their frequency frames are one value: mixing
            // an old viewport row with the rejected tile's supplemental row
            // produces a permanently misregistered line after pan/zoom.
            const bool haveCachedBundle = m_wfLastGoodFrames.isValid()
                && (valueRows
                        ? m_wfLastGoodValues.size() == destWidth
                            && m_wfLastGoodSupplementalValues.size() == destWidth
                        : m_wfLastGoodLevels.size() == destWidth
                            && m_wfLastGoodSupplementalLevels.size()
                                == destWidth);
            if (haveCachedBundle) {
                levels = m_wfLastGoodLevels;
                supplementalLevels = m_wfLastGoodSupplementalLevels;
                values = m_wfLastGoodValues;
                supplementalValues = m_wfLastGoodSupplementalValues;
                if (valueRows) {
                    rowScale = m_wfLastGoodScale;
                }
                outputFrames = waterfallBlankerFrameBundleForOutput(
                    true, m_wfLastGoodFrames, incomingFrames);
            } else {
                // No previous good row yet — fill with noise floor color
                const quint8 floorLevel = encodeWaterfallLevel(
                    intensityToWaterfallLevel(baseline, rowScale.high));
                std::fill(levels.begin(), levels.end(), floorLevel);
                std::fill(supplementalLevels.begin(),
                          supplementalLevels.end(), floorLevel);
                values.fill(WaterfallValue::encode(baseline));
                supplementalValues.fill(WaterfallValue::encode(baseline));
            }
            blankerSubstitutedRow = true;
        } else {
            m_wfLastGoodLevels = levels;
            m_wfLastGoodSupplementalLevels = supplementalLevels;
            m_wfLastGoodValues = values;
            m_wfLastGoodSupplementalValues = supplementalValues;
            m_wfLastGoodScale = rowScale;
            m_wfLastGoodFrames = incomingFrames;
        }
        static_assert(WF_BLANKER_N == WaterfallImpulseBlanker::kRingRows,
                      "the blanker test models a ring of kRingRows rows");
        m_wfBlankerRing[m_wfBlankerRingIdx] = blankerDecision.ringValue;
        m_wfBlankerRingIdx = (m_wfBlankerRingIdx + 1) % WF_BLANKER_N;
        if (m_wfBlankerRingCount < WF_BLANKER_N)
            ++m_wfBlankerRingCount;
    }

    // Write rows into history + visible viewport.
    // A substituted row may come from a different frequency frame. Do not
    // blend it with the current temporal endpoint or seed the next blend with
    // it; interpolation across coordinate systems recreates the same defect.
    const bool canInterp = !blankerSubstitutedRow
        && m_prevTileLevels.size() == destWidth && rowsToPush > 1;
    const std::array<QRgb, 256> colorLut = waterfallHistoryColorLut();
    // Every row delivered by one native tile shares this calibration. Keep the
    // overlap scan, quantile sort, and whole-tile conversion out of the row
    // loop if a backend ever delivers more than one row per update. Skip it
    // entirely in 2D mode since appendDssWaterfallRow() is a no-op there.
    const bool is3DMode = (m_spectrumRenderMode == SpectrumRenderMode::Mode3D);
    const QVector<float> dssSupplemental = is3DMode
        ? buildNativeDssSupplementalRow(
            binsIntensity, lowFreqMhz, highFreqMhz, coherentSpectrumCoverage)
        : QVector<float>{};
    QVector<float> coherentPrimary;
    double coherentCenterMhz = 0, coherentBandwidthMhz = 0;
    if (is3DMode && coherentSpectrumCoverage) {
        // A later live FFT may already have reached the widget while this
        // history row waited for presentation. Derive both surfaces from THIS
        // observation. Keep the close-view bin density and stamp only genuine
        // captured frequencies, including a partially covered viewport.
        int first = 0, end = srcSize;
        const double viewHigh = m_centerMhz + displayBw / 2;
        if (std::isfinite(panStartMhz) && std::isfinite(viewHigh) && displayBw > 0
            && panStartMhz < highFreqMhz && viewHigh > lowFreqMhz) {
            const double firstPosition = std::clamp((panStartMhz - lowFreqMhz) / tileBw,
                                                    0.0, double(srcSize));
            const double endPosition = std::clamp((viewHigh - lowFreqMhz) / tileBw,
                                                  0.0, double(srcSize));
            // Quantized view edges can differ by a few floating-point ulps.
            first = std::clamp(int(std::floor(firstPosition + 1e-7)), 0, srcSize - 1);
            end = std::clamp(int(std::ceil(endPosition - 1e-7)), first + 1, srcSize);
        }
        coherentPrimary = binsIntensity.sliced(first, end - first);
        coherentBandwidthMhz = (end - first) * tileBw;
        coherentCenterMhz = lowFreqMhz + (first + (end - first) / 2.0) * tileBw;
    }
    WaterfallValue::RowSamples valueRow;
    if (valueRows) {
        valueRow = {values.constData(), supplementalValues.constData(), rowScale};
    }
    for (int r = 0; r < rowsToPush; ++r) {
        QVector<quint8> interpolatedLevels(destWidth, 0);
        QVector<QRgb> interpolatedRow(destWidth, qRgb(0, 0, 0));
        QVector<QRgb> supplementalRow(destWidth, qRgb(0, 0, 0));
        if (canInterp) {
            // t=0 at row 0 (current), t=1 at last row (previous)
            const float t = static_cast<float>(r) / rowsToPush;
            for (int x = 0; x < destWidth; ++x) {
                const int current = levels[x];
                const int previous = m_prevTileLevels[x];
                interpolatedLevels[x] = static_cast<quint8>(std::clamp(
                    current + static_cast<int>(
                        std::lround(t * (previous - current))),
                    0, 255));
            }
        } else {
            interpolatedLevels = levels;
        }
        if (valueRows) {
            const WaterfallValue::CodeWindow window =
                waterfallValueWindow(rowScale);
            const QVector<QRgb>& palette = waterfallValuePalette();
            WaterfallValue::colorizeRow(interpolatedRow.data(), values.constData(),
                                        destWidth, window, palette);
            WaterfallValue::colorizeRow(supplementalRow.data(),
                                        supplementalValues.constData(),
                                        destWidth, window, palette);
        } else {
            for (int x = 0; x < destWidth; ++x) {
                interpolatedRow[x] = colorLut[interpolatedLevels[x]];
                supplementalRow[x] = colorLut[supplementalLevels[x]];
            }
        }

        appendHistoryRow(
            valueRows ? nullptr : interpolatedLevels.constData(), nowMs,
            outputFrames.primaryFrame.centerMhz,
            outputFrames.primaryFrame.bandwidthMhz,
            valueRows ? nullptr : supplementalLevels.constData(),
            outputFrames.supplementalFrame.centerMhz,
            outputFrames.supplementalFrame.bandwidthMhz, valueRow);
        if (coherentSpectrumCoverage) {
            appendDssWaterfallRow(coherentPrimary, coherentCenterMhz, coherentBandwidthMhz,
                true, dssSupplemental, incomingSupplementalCenterMhz,
                incomingSupplementalBandwidthMhz, true);
        } else if (panEdgeCropActive()) {
            appendDssWaterfallRow(croppedBinsForDisplay(displaySpectrumBins()),
                                 m_centerMhz, displayBw, true,
                                 dssSupplemental, incomingSupplementalCenterMhz,
                                 incomingSupplementalBandwidthMhz, coherentSpectrumCoverage);
        } else {
            appendDssWaterfallRow(
                displaySpectrumBins(),
                -1.0,
                -1.0,
                true,
                dssSupplemental,
                incomingSupplementalCenterMhz,
                incomingSupplementalBandwidthMhz, coherentSpectrumCoverage);
        }
        if (m_wfLive) {
            // The whole tile gets one start() after the loop; don't restart the
            // scroll clock once per appended row.
            appendVisibleRow(
                interpolatedRow.constData(),
                outputFrames.primaryFrame.centerMhz,
                outputFrames.primaryFrame.bandwidthMhz,
                /*startScrollAnimation=*/false,
                supplementalRow.constData(),
                outputFrames.supplementalFrame.centerMhz,
                outputFrames.supplementalFrame.bandwidthMhz, valueRow);
        } else {
            rebuildWaterfallViewport();
        }
    }
    if (m_wfLive) {
        // One scroll start for the whole tile (rowsToPush >= 1), replacing the
        // per-row starts the appendVisibleRow calls above used to issue.
        startWaterfallScrollAnimation(static_cast<float>(rowsToPush));
    }
    if (blankerSubstitutedRow) {
        m_prevTileLevels.clear();
    } else {
        m_prevTileLevels = levels;
    }
    recordWaterfallFrame(rowsToPush);
    if (PerfTelemetry::instance().enabled())
        PerfTelemetry::instance().recordWaterfallNativeRows(rowsToPush);

    // While FFT frames are presenting, the next one shows this row; a present
    // of its own would be a second whole-window composite per frame (#6883).
    if (visibleStream && !deferPresentToFft()) {
        coalescedUpdate();
    }
}

void SpectrumWidget::setKiwiSdrWaterfallActive(bool active)
{
    if (m_kiwiSdrWaterfallActive == active) {
        return;
    }

    commitFrequencyPreview();
    stopWaterfallScrollAnimation();
    setNoiseFloorPositionForSource(m_kiwiSdrWaterfallActive,
                                   m_noiseFloorPosition,
                                   false);
    setDssFloorDepthForSource(m_kiwiSdrWaterfallActive,
                              DbmRangeTransition::floorDepthFromOffsetDb(
                                  m_dssFloorOffsetDb),
                              false);
    saveCurrentWaterfallStreamState();
    // Blanker history is native-stream state and is not part of the cached
    // per-source viewport. Never carry its baseline or last-good capture
    // through a Flex/Kiwi source transition.
    resetWfBlankerState();
    // Retained intensity/DSS scrollback follows the visible source. Keep the
    // small live viewport/DSS rings in every cached state for an immediate
    // toggle, but release all deep histories before choosing the new owner.
    discardParkedWaterfallHistory();
    m_kiwiSdrWaterfallActive = active;
    m_noiseFloorReacquisition.cancel();
    m_noiseFloorScaleSettlingUntilMs = 0;
    m_lastAutoSquelchLevel = -1;
    if (!active) {
        m_sqlNoiseFloorDbm = -999.0f;
    }
    restoreCurrentWaterfallStreamState();
    resetDssUploadState();
    restoreNoiseFloorPositionForCurrentSource(true);
    restoreDssFloorDepthForCurrentSource(true);
    // The newly-active stream is no longer reprojected on every pan step
    // (handleWaterfallFrequencyFrameChange now touches only the active stream),
    // so its restored viewport can lag the current frequency frame. Remap it now
    // that it is visible -- exact, since each history row keeps its own capture
    // frame (#3578). This is the lazy counterpart to the per-pan reproject the
    // inactive stream used to receive.
    rebuildWaterfallViewportForFrame(m_centerMhz, m_bandwidthMhz);
    m_pendingDbmRangeEcho = false;
    m_pendingDbmRangeEchoFromAutoFloor = false;
    m_pendingDbmRangeEchoStartMs = 0;
    clearDbmReleaseRebase();
    resetNoiseFloorBaseline();
    if (!active) {
        clearKiwiSdrSquelchLine();
        m_resetFftSmoothingOnNextFrame = true;
    }
    reacquireNoiseFloorLockFromVisibleSource();
    updateFpsMeterLabels();
#ifdef AETHER_GPU_SPECTRUM
    m_wfTexFullUpload = true;
#endif
    coalescedUpdate();
}

void SpectrumWidget::setKiwiSdrDisplaySourceControlVisible(bool visible)
{
    if (!m_kiwiSdrDisplaySourceBtn
        || m_kiwiSdrDisplaySourceBtn->isHidden() != visible) {
        return;
    }

    m_kiwiSdrDisplaySourceBtn->setVisible(visible);
    if (visible) {
        m_kiwiSdrDisplaySourceBtn->raise();
    }
}

void SpectrumWidget::setKiwiSdrDisplaySourceKiwi(bool kiwi)
{
    m_kiwiSdrDisplaySourceKiwi = kiwi;
    if (m_kiwiSdrDisplaySourceBtn) {
        const QSignalBlocker blocker(m_kiwiSdrDisplaySourceBtn);
        m_kiwiSdrDisplaySourceBtn->setChecked(kiwi);
        m_kiwiSdrDisplaySourceBtn->setText(
            kiwi ? QStringLiteral("Kiwi") : QStringLiteral("Flex"));
        m_kiwiSdrDisplaySourceBtn->setToolTip(
            kiwi
                ? tr("Showing KiwiSDR spectrum/waterfall. Audio and meters are unchanged.")
                : tr("Showing Flex spectrum/waterfall. Audio and meters are unchanged."));
    }
}

void SpectrumWidget::setKiwiSdrWaterfallAvailable(bool available)
{
    if (m_kiwiSdrWaterfallAvailable == available) {
        return;
    }

    m_kiwiSdrWaterfallAvailable = available;
    if (!available) {
        setKiwiSdrWaterfallActive(false);
    }
}

void SpectrumWidget::setKiwiSdrWaterfallProfile(const QString& profileId)
{
    const QString normalized = profileId.trimmed();
    if (m_kiwiSdrWaterfallProfileId == normalized) {
        return;
    }

    if (m_kiwiSdrWaterfallActive) {
        commitFrequencyPreview();
        saveCurrentWaterfallStreamState();
        discardParkedWaterfallHistory();
    }
    m_kiwiSdrWaterfallProfileId = normalized;
    if (m_kiwiSdrWaterfallActive) {
        restoreCurrentWaterfallStreamState();
        resetDssUploadState();
#ifdef AETHER_GPU_SPECTRUM
        m_wfTexFullUpload = true;
#endif
        reacquireNoiseFloorLockFromVisibleSource();
        coalescedUpdate();
    }
}

void SpectrumWidget::clearKiwiSdrWaterfallRows()
{
    m_kiwiWaterfallState = WaterfallStreamState{};
    m_kiwiProfileWaterfallStates.clear();
    m_kiwiWaterfallCadenceByProfile.clear();
    m_kiwiWaterfallRateByProfile.clear();
    m_kiwiTimeScaleAnchorsByProfile.clear();
    m_kiwiDssFloorAnchorsByProfile.clear();
    resetKiwiSdrWaterfallDisplayRange();
    m_kiwiSdrFftTrace.clear();
    m_kiwiSdrFftFallbackSeedMask.clear();
    m_kiwiSdrFftTraceFloorDbm = -1000.0f;
    m_kiwiSdrFftTraceFloorValid = false;
    if (m_kiwiSdrWaterfallActive) {
        clearCurrentWaterfallRows();
        coalescedUpdate();
    }
}

void SpectrumWidget::clearKiwiSdrWaterfallRowsForProfile(const QString& profileId)
{
    const QString normalized = profileId.trimmed();
    if (normalized.isEmpty()) {
        return;
    }

    m_kiwiProfileWaterfallStates.remove(normalized);
    m_kiwiWaterfallCadenceByProfile.remove(normalized);
    if (m_kiwiSdrWaterfallActive
        && m_kiwiSdrWaterfallProfileId == normalized) {
        resetKiwiSdrWaterfallDisplayRange();
        clearCurrentWaterfallRows();
        coalescedUpdate();
    }
}

void SpectrumWidget::resetKiwiSdrWaterfallCadence()
{
    m_kiwiWaterfallCadenceByProfile.remove(m_kiwiSdrWaterfallProfileId);
    m_kiwiTimeScaleAnchorsByProfile.remove(m_kiwiSdrWaterfallProfileId);
    if (m_kiwiSdrWaterfallActive) {
        stopWaterfallScrollAnimation();
        coalescedUpdate();
    }
}

void SpectrumWidget::setKiwiSdrWaterfallRate(int rate)
{
    const int clampedRate = std::clamp(rate, 0, 4);
    const QString profileId = m_kiwiSdrWaterfallProfileId;
    const auto previous = m_kiwiWaterfallRateByProfile.constFind(profileId);
    if (previous != m_kiwiWaterfallRateByProfile.constEnd()
        && previous.value() == clampedRate) {
        return;
    }

    const bool changedExistingRate =
        previous != m_kiwiWaterfallRateByProfile.constEnd();
    m_kiwiWaterfallRateByProfile.insert(profileId, clampedRate);
    if (changedExistingRate) {
        resetKiwiSdrWaterfallCadence();
    }
}

const QVector<float>& SpectrumWidget::displaySpectrumBins() const
{
    return m_kiwiSdrWaterfallActive ? m_kiwiSdrFftTrace : m_smoothed;
}

void SpectrumWidget::shapeFftTrace(std::span<float> bins, double hzPerBin,
                                   double hzPerPx) const
{
    // FFT De-comb, then FFT Smooth, on source bins: the source resolution is
    // what can or cannot hold a comb, and shaping the source rather than the
    // up-to-4x oversampled drawn trace keeps the per-frame UI-thread cost
    // down. De-comb's width is in Hz -- the voice comb is a fixed spacing in Hz
    // at any zoom; FFT Smooth's is in the main trace's logical pixels.
    if (bins.size() < 4 || !(hzPerBin > 0.0)) {
        return;
    }
    const double windowPoints = AetherSDR::decombWindowPoints(hzPerBin, m_fftDecombHz);
    if (windowPoints > 0.0) {
        if (!m_fftDecombEnvelope) {
            m_fftDecombEnvelope = std::make_unique<AetherSDR::SpectralEnvelope>();
            m_fftDecombScratch = std::make_unique<AetherSDR::DecombScratch>();
        }
        // At an uncached length, frames draw without De-comb until the planner
        // lock becomes available; each frame retries.
        AetherSDR::decombTrace(bins, windowPoints, *m_fftDecombEnvelope, *m_fftDecombScratch);
    }
    if (m_fftSmoothing > 0) {
        const int halfPoints = static_cast<int>(
            std::lround(static_cast<double>(m_fftSmoothing) * hzPerPx / hzPerBin));
        AetherSDR::smoothFftTraceLinearPower(bins, bins, halfPoints, m_fftSmoothLinearScratch);
    }
}

const QVector<float>& SpectrumWidget::buildFftDisplayTrace(const QVector<float>& bins,
                                                           int targetPoints,
                                                           int logicalWidthPx) const
{
    const int srcCount = bins.size();
    if (srcCount < 2) {
        return bins;
    }

    // Display-only spatial smoothing (m_smoothed is only temporal). The 5-tap
    // blend melts RBW stair-steps when zoomed in (#3932/#3967) but blurs carriers
    // and the floor at wide spans, so it is gated on the measured plateau fraction:
    // full blend above ~0.65, none below ~0.35, ramped between.
    int plateauPairs = 0;
    for (int i = 1; i < srcCount; ++i) {
        if (std::abs(bins[i] - bins[i - 1]) < 0.01f) {
            ++plateauPairs;
        }
    }
    const float plateauFrac =
        static_cast<float>(plateauPairs) / static_cast<float>(srcCount - 1);
    const float smoothBlend = kFftDisplaySpatialSmoothBlend
        * std::clamp((plateauFrac - 0.35f) / 0.30f, 0.0f, 1.0f);

    QVector<float>& displayBins = m_fftDisplaySmoothScratch;
    if (smoothBlend <= 0.0f) {
        displayBins = bins;
    } else {
        displayBins.resize(srcCount);
        displayBins[0] = bins[0];
        displayBins[srcCount - 1] = bins[srcCount - 1];
        for (int i = 1; i < srcCount - 1; ++i) {
            const float localSmooth = (i >= 2 && i + 2 < srcCount)
                ? (bins[i - 2] + 4.0f * bins[i - 1] + 6.0f * bins[i]
                   + 4.0f * bins[i + 1] + bins[i + 2]) * 0.0625f
                : (bins[i - 1] + 2.0f * bins[i] + bins[i + 1]) * 0.25f;
            displayBins[i] = bins[i] * (1.0f - smoothBlend)
                + localSmooth * smoothBlend;
        }
    }

    // FFT De-comb and FFT Smooth on the source bins, before the resample.
    if (m_fftDecombHz > 0 || m_fftSmoothing > 0) {
        const double spanHz = effectiveBandwidthMhz() * 1.0e6;
        shapeFftTrace(std::span<float>(displayBins.data(), static_cast<std::size_t>(srcCount)),
                      spanHz / static_cast<double>(srcCount - 1),
                      spanHz / static_cast<double>(std::max(1, logicalWidthPx)));
    }

    int dstCount = std::max(targetPoints, srcCount);
    dstCount = std::clamp(dstCount, 2, kMaxFftDisplayTracePoints);
    if (dstCount == srcCount) {
        return displayBins;
    }

    QVector<float>& trace = m_fftDisplayTraceScratch;
    trace.resize(dstCount);
    const double srcLast = static_cast<double>(srcCount - 1);
    const double dstLast = static_cast<double>(dstCount - 1);
    for (int dst = 0; dst < dstCount; ++dst) {
        const double srcPos = static_cast<double>(dst) * srcLast / dstLast;
        const int i1 = std::min(static_cast<int>(std::floor(srcPos)), srcCount - 1);
        if (i1 >= srcCount - 1) {
            trace[dst] = displayBins.constLast();
            continue;
        }

        const float t = static_cast<float>(srcPos - static_cast<double>(i1));
        const float p0 = displayBins[std::max(i1 - 1, 0)];
        const float p1 = displayBins[i1];
        const float p2 = displayBins[i1 + 1];
        const float p3 = displayBins[std::min(i1 + 2, srcCount - 1)];
        trace[dst] = clampedCatmullRom(p0, p1, p2, p3, t);
    }
    return trace;
}

const QVector<float>& SpectrumWidget::noiseFloorAutoLevelBins() const
{
    if (m_kiwiSdrWaterfallActive) {
        return m_kiwiSdrFftTrace;
    }
    return !m_smoothed.isEmpty() ? m_smoothed : m_bins;
}

void SpectrumWidget::setKiwiSdrWaterfallDisplayRange(float minDbm,
                                                     float maxDbm,
                                                     bool autoRange)
{
    if (!std::isfinite(minDbm) || !std::isfinite(maxDbm)) {
        return;
    }

    const float clampedCeil = qMax(minDbm + 1.0f, maxDbm);
    if (m_kiwiSdrDisplayRangeValid
        && m_kiwiSdrDisplayRangeAutoRange == autoRange
        && std::abs(m_kiwiSdrDisplayFloorDbm - minDbm) < 0.05f
        && std::abs(m_kiwiSdrDisplayCeilDbm - clampedCeil) < 0.05f) {
        return;
    }

    m_kiwiSdrDisplayFloorDbm = minDbm;
    m_kiwiSdrDisplayCeilDbm = clampedCeil;
    m_kiwiSdrDisplayRangeValid = true;
    m_kiwiSdrDisplayRangeAutoRange = autoRange;
    resetDssUploadState();
    if (m_kiwiSdrWaterfallActive) {
        refreshWaterfallValueLevels();
    }
    if (m_kiwiSdrWaterfallActive) {
        coalescedUpdate();
    }
}

void SpectrumWidget::updateKiwiSdrWaterfallRow(const QVector<float>& binsDbm,
                                               double lowFreqMhz,
                                               double highFreqMhz,
                                               quint32 timecode)
{
    Q_UNUSED(timecode);
    if (binsDbm.isEmpty()) {
        return;
    }

    ++m_panStats.kiwiWaterfallCalls;
    if (!m_kiwiSdrWaterfallActive) {
        ++m_panStats.kiwiWaterfallHiddenCalls;
    }
    struct KiwiWaterfallIngestCost {
        quint64& acc;
        QElapsedTimer timer;
        explicit KiwiWaterfallIngestCost(quint64& value) : acc(value) { timer.start(); }
        ~KiwiWaterfallIngestCost() {
            acc += static_cast<quint64>(timer.nsecsElapsed() / 1000);
        }
    } ingestCost(m_panStats.kiwiWaterfallUs);
    if (!m_kiwiSdrWaterfallActive) {
        // Mirror the native path: retain the last Kiwi viewport snapshot while
        // hidden and resume from the first fresh row after the operator selects
        // Kiwi. Background rows must not consume GUI-thread render budget.
        return;
    }

    const bool visibleStream = beginWaterfallStreamWrite(true);
    auto restoreStream = qScopeGuard([&] {
        endWaterfallStreamWrite(true, visibleStream);
    });

    const int destWidth = m_waterfall.width();
    if (destWidth <= 0) {
        return;
    }
    const int destHeight = m_waterfall.height();
    if (destHeight <= 1) {
        return;
    }

    double rowLowMhz = lowFreqMhz;
    double rowHighMhz = highFreqMhz;
    if (rowHighMhz <= rowLowMhz || rowLowMhz < 0.0 || m_bandwidthMhz <= 0.0) {
        return;
    }
    const double rowCenterMhz = (rowLowMhz + rowHighMhz) * 0.5;
    const double rowBandwidthMhz = rowHighMhz - rowLowMhz;
    const double centerToleranceMhz = std::max(1.0e-9, rowBandwidthMhz * 1.0e-6);
    const double bandwidthToleranceMhz = std::max(1.0e-9, rowBandwidthMhz * 1.0e-6);
    if (m_kiwiSdrWaterfallActive) {
        ensureWaterfallHistory();
    }
    const bool sameWaterfallFrame = m_kiwiSdrLastWaterfallFrameValid
        && std::abs(rowCenterMhz - m_kiwiSdrLastWaterfallCenterMhz) <= centerToleranceMhz
        && std::abs(rowBandwidthMhz - m_kiwiSdrLastWaterfallBandwidthMhz) <= bandwidthToleranceMhz;
    const double rowLowBoundMhz = rowCenterMhz - rowBandwidthMhz * 0.5;
    const double rowHighBoundMhz = rowCenterMhz + rowBandwidthMhz * 0.5;
    const double viewLowBoundMhz = m_centerMhz - m_bandwidthMhz * 0.5;
    const double viewHighBoundMhz = m_centerMhz + m_bandwidthMhz * 0.5;
    const double overlapMhz = std::max(
        0.0,
        std::min(rowHighBoundMhz, viewHighBoundMhz)
            - std::max(rowLowBoundMhz, viewLowBoundMhz));
    const double viewCoverage = (m_bandwidthMhz > 0.0)
        ? overlapMhz / m_bandwidthMhz
        : 0.0;
    const bool rowHasUsableTraceCoverage = viewCoverage >= 0.05;
    const bool rowCanDriveAutoLevel =
        viewCoverage >= 0.98
        && !m_draggingPan
        && !m_draggingBandwidth
        && !m_frequencyRangeSettlePending;
    if (!sameWaterfallFrame) {
        m_kiwiSdrLastWaterfallBins.clear();
        m_kiwiSdrLastWaterfallCenterMhz = rowCenterMhz;
        m_kiwiSdrLastWaterfallBandwidthMhz = rowBandwidthMhz;
        m_kiwiSdrLastWaterfallFrameValid = true;
    }

    // Keep the trace/3DSS smoothing local to those consumers; the scrolling
    // waterfall below uses decoded bins so narrow Kiwi carriers stay sharp.
    const QVector<float> smoothedBins = smoothKiwiSdrWaterfallBins(binsDbm);
    bool pushedKiwiDssHistory = false;
    if (rowHasUsableTraceCoverage) {
        // 3DSS rows must be in the visible panadapter frequency frame. Raw Kiwi
        // rows often span a wider quantized server window, so feeding them
        // directly makes the stacked trace drift away from the remapped waterfall.
        const QVector<float> kiwiDssTrace = KiwiSdrTraceMath::mapRowToTrace(
            smoothedBins, m_dss.cols(), rowCenterMhz, rowBandwidthMhz,
            m_centerMhz, m_bandwidthMhz, kKiwiSdrWaterfallMinDbm);
        if (!kiwiDssTrace.isEmpty()) {
            pushDssRowForWaterfallStream(true, kiwiDssTrace);
            pushedKiwiDssHistory = true;
        }
    }
    if (destWidth > 0 && rowHasUsableTraceCoverage) {
        // The waterfall preserves narrow peaks, but the FFT line must not rise
        // just because a pan/zoom step changes the sampled row window. Average
        // the covered bins and normalize the row below.
        QVector<float> kiwiTrace = KiwiSdrTraceMath::mapRowToTrace(
            smoothedBins, destWidth, rowCenterMhz, rowBandwidthMhz,
            m_centerMhz, m_bandwidthMhz, kKiwiSdrWaterfallMinDbm);
        const QVector<quint8> kiwiTraceCoverage =
            KiwiSdrTraceMath::mapRowCoverageMask(
                smoothedBins.size(), destWidth, rowCenterMhz, rowBandwidthMhz,
                m_centerMhz, m_bandwidthMhz);
        stabilizeKiwiSdrFftTrace(kiwiTrace, rowCanDriveAutoLevel);
        if (m_kiwiSdrFftTrace.size() != kiwiTrace.size()) {
            m_kiwiSdrFftTrace = kiwiTrace;
            m_kiwiSdrFftFallbackSeedMask.clear();
        } else {
            const bool seedFallbackBins =
                m_kiwiSdrFftFallbackSeedMask.size() == kiwiTrace.size();
            const bool hasCoverageMask = kiwiTraceCoverage.size() == kiwiTrace.size();
            QVector<quint8> nextFallbackSeedMask;
            if (seedFallbackBins) {
                nextFallbackSeedMask = m_kiwiSdrFftFallbackSeedMask;
            }
            for (int i = 0; i < kiwiTrace.size(); ++i) {
                const bool pendingFallback =
                    seedFallbackBins && m_kiwiSdrFftFallbackSeedMask[i];
                if (hasCoverageMask && !kiwiTraceCoverage[i] && pendingFallback) {
                    continue;
                }
                if (pendingFallback) {
                    m_kiwiSdrFftTrace[i] = kiwiTrace[i];
                    nextFallbackSeedMask[i] = quint8(0);
                } else {
                    m_kiwiSdrFftTrace[i] = SMOOTH_ALPHA * kiwiTrace[i]
                        + (1.0f - SMOOTH_ALPHA) * m_kiwiSdrFftTrace[i];
                }
            }
            if (seedFallbackBins) {
                bool hasPendingFallback = false;
                for (quint8 pending : nextFallbackSeedMask) {
                    if (pending) {
                        hasPendingFallback = true;
                        break;
                    }
                }
                if (hasPendingFallback) {
                    m_kiwiSdrFftFallbackSeedMask = std::move(nextFallbackSeedMask);
                } else {
                    m_kiwiSdrFftFallbackSeedMask.clear();
                }
            } else {
                m_kiwiSdrFftFallbackSeedMask.clear();
            }
        }
        if (visibleStream && !m_kiwiSdrFftTrace.isEmpty()) {
            if (rowCanDriveAutoLevel) {
                const float previousMeasuredNoiseFloorDbm = m_measuredNoiseFloorDbm;
                const float frameFloor = estimateNoiseFloorDbm(m_kiwiSdrFftTrace);
                const float visualFloor =
                    estimateKiwiSdrVisualNoiseFloorDbm(m_kiwiSdrFftTrace);
                updateKiwiSdrSquelchVisualFloor(visualFloor);
                constexpr float kAlpha = 0.05f;
                m_measuredNoiseFloorDbm = (m_measuredNoiseFloorDbm <= -500.0f)
                    ? frameFloor
                    : m_measuredNoiseFloorDbm * (1.0f - kAlpha)
                        + frameFloor * kAlpha;
                if (m_kiwiSdrSquelchLineVisible
                    && (previousMeasuredNoiseFloorDbm <= -500.0f
                        || std::abs(previousMeasuredNoiseFloorDbm
                                    - m_measuredNoiseFloorDbm) > 0.25f)) {
                    markStaticOverlayDirty("kiwiSquelch");
                }
                refreshAdaptiveMarkersForFloor();

                const bool useFreshLockFrame = m_noiseFloorFreshFrameCount > 0;
                const bool noiseFloorFrameConsumed =
                    updateNoiseFloorBaseline(m_kiwiSdrFftTrace, useFreshLockFrame);
                if (useFreshLockFrame && noiseFloorFrameConsumed) {
                    --m_noiseFloorFreshFrameCount;
                }
                updateAutoSquelchFromBins(m_kiwiSdrFftTrace);
            }
        }
    }
    if (!pushedKiwiDssHistory) {
        pushDssRowForWaterfallStream(true, QVector<float>{}, -1.0, -1.0, false);
    }
    pushKiwiSdrWaterfallRow(binsDbm, destWidth,
                            rowCenterMhz, rowBandwidthMhz);
    if (visibleStream) {
        coalescedUpdate();
    }
}

// ─── Layout helpers ────────────────────────────────────────────────────────────

int SpectrumWidget::contentWidth() const
{
    // The right DBM_STRIP_W pixels are covered by the dBm scale (spectrum) and
    // the waterfall time-scale (both DBM_STRIP_W wide while live), so the usable
    // frequency canvas ends there.  Mapping frequency across this width — and
    // painting the trace/waterfall into it — keeps the band from hiding under
    // the tape and makes the pan-follow trigger symmetric in pixels (#3482).
    return std::max(1, width() - DBM_STRIP_W);
}

double SpectrumWidget::frequencyCanvasFractionAtGlobal(
    const QPointF& globalPosition) const
{
    // Native gestures are delivered through QWidget::event() rather than the
    // mouse handlers. Normalize every zoom path from the stable global point
    // so its anchor does not depend on how event propagation translated the
    // local position for a composited QRhiWidget.
    const QPointF localPosition = mapFromGlobal(globalPosition);
    return frequencyCanvasFraction(localPosition.x(), contentWidth());
}

bool SpectrumWidget::panEdgeCropActive() const
{
    return panEdgeCropApplies(m_edgeTaperEnabled, m_kiwiSdrWaterfallActive);
}

double SpectrumWidget::effectiveBandwidthMhz() const
{
    return panDisplayBandwidthMhz(m_bandwidthMhz, panEdgeCropActive());
}

QVector<float> SpectrumWidget::croppedBinsForDisplay(const QVector<float>& bins) const
{
    if (!panEdgeCropActive()) return bins;
    const int n = bins.size();
    const int margin = panEdgeCropMarginBins(n);
    if (margin <= 0 || n - 2 * margin < 2) return bins;
    return bins.mid(margin, n - 2 * margin);
}

int SpectrumWidget::mhzToX(double mhz) const
{
    const double bwMhz = effectiveBandwidthMhz();
    if (bwMhz <= 0.0) return -1;
    const double startMhz = m_centerMhz - bwMhz / 2.0;
    const double px = (mhz - startMhz) / bwMhz * contentWidth();
    if (std::isnan(px) || std::isinf(px)) return -1;
    // Round to nearest pixel so all vertical markers (VFO, TNF, filter edges) are
    // centred on the true frequency.  Truncation caused ±1 px jitter during
    // continuous tuning because the same frequency mapped to different pixels
    // depending on floating-point remainder (#1272, also fixes cursor snap #1369).
    return static_cast<int>(std::round(std::clamp(px, -1.0e6, 1.0e6)));
}

double SpectrumWidget::xToMhz(int x) const
{
    const double bwMhz = effectiveBandwidthMhz();
    const double startMhz = m_centerMhz - bwMhz / 2.0;
    return startMhz + (static_cast<double>(x) / contentWidth()) * bwMhz;
}

void SpectrumWidget::updateTrackedCursorState(const QPoint& localPos, bool insideWidget)
{
    const QPoint oldCursorPos = m_cursorPos;
    const int oldHoveredTnfId = m_hoveredTnfId;
    const bool oldTuneGuideVisible = m_tuneGuideVisible;

    if (!insideWidget) {
        m_cursorPos = {-1, -1};
        m_hoveredTnfId = -1;
        m_tuneGuideVisible = false;
        m_tuneGuideTimer->stop();
        QToolTip::hideText();
    } else {
        const int chromeH = freqScaleH() + DIVIDER_H;
        const int contentH = height() - chromeH;
        const int specH = static_cast<int>(contentH * m_spectrumFrac);
        const bool inSpectrum = localPos.y() >= 0
            && localPos.y() < specH
            && localPos.x() >= 0
            && localPos.x() < width();
        const int preferredTnfId = (m_draggingTnfId >= 0) ? m_draggingTnfId : m_hoveredTnfId;

        m_cursorPos = localPos;
        m_hoveredTnfId = inSpectrum ? tnfAtPixel(localPos.x(), preferredTnfId) : -1;

        if (m_showTuneGuides && m_hoveredTnfId < 0) {
            m_tuneGuideVisible = true;
            m_tuneGuideTimer->start();
        } else {
            m_tuneGuideVisible = false;
            m_tuneGuideTimer->stop();
        }

        if (m_hoveredTnfId >= 0) {
            QToolTip::hideText();
        }
    }

    // A bare cursor-position change only changes the static overlay when the
    // cursor-frequency readout (#726) or a tune guide is actually drawn there.
    // With both off (the default) re-baking on every mouse-move produces a
    // byte-identical overlay and needlessly defeats the GPU overlay-upload cache
    // (#719) — measured ~6 ms/frame of pure waste while the cursor moves over the
    // panadapter. TNF-hover and tune-guide-visibility changes are genuine content
    // changes and still invalidate unconditionally.
    const bool cursorReadoutShown = m_showCursorFreq || m_tuneGuideVisible;
    const bool staticChanged = (m_cursorPos != oldCursorPos && cursorReadoutShown)
        || m_tuneGuideVisible != oldTuneGuideVisible;
    const bool tnfHoverChanged = m_hoveredTnfId != oldHoveredTnfId;
    if (staticChanged) {
        markStaticOverlayDirty("cursor");
    }
    if (tnfHoverChanged) {
        markFrequencyOverlayDirty("tnfHover");
        // The cursor readout hides while a TNF is hovered.
        if (m_showCursorFreq) {
            markStaticOverlayDirty("tnfHover");
        }
    }
    updateTnfHoverPopup();
}

void SpectrumWidget::setSpectrumCursor(Qt::CursorShape shape)
{
    // Avoid redundant cursor installs on every hover mouse-move. On macOS, even
    // standard Qt cursor changes can pass through QImage::toCGImage() in the
    // Cocoa platform plugin; issue #2458 crashed in that path while dispatching
    // enter/leave events.
    shape = normalizedSpectrumCursorShape(shape);
    if (cursor().shape() == shape) {
        return;
    }
    setCursor(shape);
}

bool SpectrumWidget::sliceCursorShapeAt(const QPoint& localPos,
                                        Qt::CursorShape& shape) const
{
    const int chromeH = freqScaleH() + DIVIDER_H;
    const int contentH = height() - chromeH;
    const int specH = static_cast<int>(contentH * m_spectrumFrac);
    const int mx = localPos.x();
    const int y = localPos.y();
    if (y < 0 || y >= specH || mx < 0 || mx >= width() - DBM_STRIP_W) {
        return false;
    }

    const SliceOverlay* ao = activeOverlay();
    for (const auto& so : m_sliceOverlays) {
        if (so.isActive) {
            continue;
        }
        if (overlaysAreAttachedDiversityPair(ao, so)) {
            continue;
        }
        const int sliceX = mhzToX(so.freqMhz);
        const int loX = mhzToX(so.freqMhz + so.filterLowHz / 1.0e6);
        const int hiX = mhzToX(so.freqMhz + so.filterHighHz / 1.0e6);
        if (filterEdgeHitAtPixel(mx, loX, hiX, kFilterEdgeGrabPx) != 0) {
            shape = Qt::SizeHorCursor;
            return true;
        }

        if ((mx >= sliceX - 8 && mx <= sliceX + 35 && y <= flagTopPad() + 25)
            || std::abs(mx - sliceX) <= 8) {
            shape = Qt::PointingHandCursor;
            return true;
        }

        const int left = std::min(loX, hiX);
        const int right = std::max(loX, hiX);
        if (mx >= left && mx <= right) {
            shape = Qt::OpenHandCursor;
            return true;
        }
    }

    if (ao) {
        const int loX = mhzToX(ao->freqMhz + ao->filterLowHz / 1.0e6);
        const int hiX = mhzToX(ao->freqMhz + ao->filterHighHz / 1.0e6);
        if (filterEdgeHitAtPixel(mx, loX, hiX, kFilterEdgeGrabPx) != 0) {
            shape = Qt::SizeHorCursor;
            return true;
        }
        if (filterPassbandBodyHitAtPixel(mx, loX, hiX, kFilterEdgeGrabPx)) {
            shape = Qt::OpenHandCursor;
            return true;
        }
    }

    return false;
}

bool SpectrumWidget::spectrumDefaultsToCrosshairAt(const QPoint& localPos) const
{
    const int chromeH = freqScaleH() + DIVIDER_H;
    const int contentH = height() - chromeH;
    const int specH = static_cast<int>(contentH * m_spectrumFrac);
    const int mx = localPos.x();
    const int y = localPos.y();
    if (y < 0 || y >= specH || mx < 0 || mx >= width() - DBM_STRIP_W) {
        return false;
    }

    for (const QRect& rect : m_offScreenRects) {
        if (!rect.isNull() && rect.contains(localPos)) {
            return false;
        }
    }

    if (tnfAtPixel(mx, m_hoveredTnfId) >= 0) {
        return false;
    }

    if (m_showSpots && m_spotMarkersOnPan) {
        for (const auto& hitRect : m_spotClickRects) {
            if (hitRect.rect.contains(localPos)) {
                return false;
            }
        }
        for (const auto& cluster : m_spotClusters) {
            if (cluster.rect.contains(localPos)) {
                return false;
            }
        }
    }

    if (!m_propClickRect.isNull() && m_propClickRect.contains(localPos)) {
        return false;
    }

    return true;
}

// ─── Mouse ────────────────────────────────────────────────────────────────────

// Snap a frequency (MHz) to the nearest multiple of m_stepHz.
static double snapToStep(double mhz, int stepHz)
{
    if (stepHz <= 0) return mhz;
    const double stepMhz = stepHz / 1e6;
    return std::round(mhz / stepMhz) * stepMhz;
}

double SpectrumWidget::snapClickTarget(double rawMhz) const
{
    return m_viewLocked
        ? PanViewLockPolicy::snapClickOnStep(rawMhz, m_centerMhz,
                                             viewLockHoldBandwidthMhz(), m_stepHz)
        : snapToStep(rawMhz, m_stepHz);
}

void SpectrumWidget::mousePressEvent(QMouseEvent* ev)
{
    PerfInputScope perfScope("mousePress");
    // A menu's nested event loop can destroy this panadapter during shutdown.
    const QPointer<SpectrumWidget> self(this);
    const auto dragStatePublisher = makeScopeExit([self] {
        if (self) {
            self->publishPerfDragState();
        }
    });
    (void)dragStatePublisher;

    // A prior off-screen-pill press is relevant only to Qt's immediately
    // following mouseDoubleClickEvent. Any new press starts a new gesture.
    m_offScreenSliceCenterPressPending = false;

    const int chromeH  = freqScaleH() + DIVIDER_H;
    const int contentH = height() - chromeH;
    const int specH = static_cast<int>(contentH * m_spectrumFrac);
    const int y = static_cast<int>(ev->position().y());

    // Save press position for single-click-to-tune drag threshold
    if (ev->button() == Qt::LeftButton) {
        m_spotClickConsumed = false;
        m_clickPressPos = ev->position().toPoint();
    }

    // Click on prop forecast overlay → open dashboard
    if (ev->button() == Qt::LeftButton && !m_propClickRect.isNull()) {
        const QPoint pos(static_cast<int>(ev->position().x()), y);
        if (m_propClickRect.contains(pos)) {
            emit propForecastClicked();
            m_spotClickConsumed = true;   // suppress release-to-tune (#1647)
            ev->accept();
            return;
        }
    }

    // Click on KiwiSDR DX Community spot marker
    const int bandH = m_bandPlanFontSize + 4;
    const int bandY = specH - bandH + 1;
    if (m_showKiwiDxSpots && m_bandPlanFontSize > 0 && ev->button() == Qt::LeftButton && y >= bandY && y <= specH) {
        const int mx = static_cast<int>(ev->position().x());
        const auto& kiwiSpots = m_bandPlanMgr ? m_bandPlanMgr->kiwiDxSpots()
                                               : QVector<BandPlanManager::KiwiDxSpot>{};
        for (const auto& spot : kiwiSpots) {
            const int sx = mhzToX(spot.freqMhz);
            if (std::abs(mx - sx) <= 5) {
                emit kiwiSpotClicked(spot.freqMhz, spot.mode, spot.loOffsetHz, spot.hiOffsetHz);
                m_spotClickConsumed = true;
                ev->accept();
                return;
            }
        }
    }

    // Click on a spot label → tune to that frequency
    if (m_showSpots && m_spotMarkersOnPan && ev->button() == Qt::LeftButton) {
        const QPoint pos(static_cast<int>(ev->position().x()), y);
        for (const auto& hr : m_spotClickRects) {
            if (hr.rect.contains(pos)) {
                if (hr.markerIndex >= 0 && hr.markerIndex < m_spotMarkers.size()) {
                    const auto& marker = m_spotMarkers[hr.markerIndex];
                    if (marker.source == "Memory") {
                        emit spotTriggered(marker.index);
                    } else {
                        emit frequencyClicked(hr.freqMhz);
                        // Notify the radio that a spot was clicked (#341)
                        emit spotTriggered(marker.index);
                    }
                } else {
                    // S-History / QRM marker. Optionally snap to the slice's step size to
                    // counter detector edge-bin imprecision.
                    const double tuneMhz = m_sHistorySnapToStep
                        ? snapClickTarget(hr.freqMhz)
                        : hr.freqMhz;
                    emit frequencyClicked(tuneMhz);
                }
                m_spotClickConsumed = true;  // suppress release-to-tune (#530)
                ev->accept();
                return;
            }
        }
        // Click on a cluster badge → show popup with collapsed spots
        for (const auto& cluster : m_spotClusters) {
            if (cluster.rect.contains(pos)) {
                showSpotClusterPopup(cluster, mapToGlobal(pos));
                ev->accept();
                return;
            }
        }
    }

    // Click on the divider bar → start split drag
    if (y >= specH && y < specH + DIVIDER_H) {
        m_draggingDivider = true;
        setSpectrumCursor(Qt::SplitVCursor);
        ev->accept();
        return;
    }

    // Click on the freq scale bar → start bandwidth drag
    const int scaleY = specH + DIVIDER_H;
    if (y >= scaleY && y < scaleY + freqScaleH()) {
        const QRect wfRect(0, scaleY + freqScaleH(), width(), height() - (scaleY + freqScaleH()));
        if (waterfallLiveButtonRect(wfRect).contains(ev->position().toPoint())) {
            setWaterfallLive(true);
            ev->accept();
            return;
        }

        if (m_viewLocked || m_spanControlFixed) {
            ev->accept();
            return;
        }
        m_draggingBandwidth = true;
        const QPointF localPosition = mapFromGlobal(ev->globalPosition());
        m_bwDragStartX = static_cast<int>(std::lround(localPosition.x()));
        m_bwDragStartBw = m_bandwidthMhz;
        // Clamp to the canvas: the cursor can sit over the strip, and at
        // degenerate widths contentWidth()=1 would extrapolate the anchor
        // wildly off-canvas (#3482 review).
        m_bwDragAnchorFraction = frequencyCanvasFractionAtGlobal(
            ev->globalPosition());
        // Effective (cropped) bandwidth, not the raw one: mouseXFrac is a
        // pixel-fraction position, and mhzToX()/xToMhz() now lay pixels out
        // against the cropped span -- using the raw bandwidth here would
        // anchor a different frequency than the one actually under the
        // cursor. newBw itself (below) stays on the raw bandwidth, so what
        // gets requested from the backend is unaffected.
        m_bwDragAnchorMhz = frequencyAtFraction(
            FrequencyFrame{m_centerMhz, effectiveBandwidthMhz()},
            m_bwDragAnchorFraction);
        setSpectrumCursor(Qt::SizeHorCursor);
        ev->accept();
        return;
    }

    // Left-click in waterfall area -> start pan drag (tune on double-click only)
    const int wfY = scaleY + freqScaleH();
    if (y >= wfY) {
        const QRect wfRect(0, wfY, width(), height() - wfY);
        const QRect timeScaleRect = waterfallTimeScaleRect(wfRect);
        const QPoint pos = ev->position().toPoint();
        const Qt::KeyboardModifiers modifiers =
            ev->modifiers() | QGuiApplication::keyboardModifiers();
#ifdef Q_OS_MACOS
        const bool rateModifier = modifiers.testFlag(Qt::ControlModifier)
            || modifiers.testFlag(Qt::MetaModifier);
        const bool rateClick = rateModifier
            && (ev->button() == Qt::LeftButton || ev->button() == Qt::RightButton);
#else
        const bool rateModifier = modifiers.testFlag(Qt::ControlModifier);
        const bool rateClick = rateModifier && ev->button() == Qt::LeftButton;
#endif
        if (rateClick && timeScaleRect.contains(pos)) {
            m_draggingTimeScaleRate = true;
            m_timeScaleDragStartY = y;
            m_timeScaleDragStartRatePercent = clampWaterfallRate(m_wfLineDuration);
            setSpectrumCursor(Qt::SizeVerCursor);
            ev->accept();
            return;
        }

        if (ev->button() == Qt::LeftButton) {
            if (timeScaleRect.contains(pos)) {
                m_draggingTimeScale = true;
                m_timeScaleDragStartY = y;
                m_timeScaleDragStartOffsetRows = m_wfHistoryOffsetRows;
                setSpectrumCursor(Qt::SizeVerCursor);
                ev->accept();
                return;
            }

            beginPanDrag(*ev);
            setSpectrumCursor(Qt::ClosedHandCursor);
            ev->accept();
            return;
        }
    }

    // Left-click on an off-screen slice indicator → let MainWindow activate
    // and center it through the canonical profile-load and Kiwi-safe path.
    if (ev->button() == Qt::LeftButton) {
        for (int oi = 0; oi < m_offScreenRects.size(); ++oi) {
            if (!m_offScreenRects[oi].isNull() &&
                m_offScreenRects[oi].contains(QPoint(static_cast<int>(ev->position().x()), y))) {
                const auto& so = m_sliceOverlays[oi];
                m_offScreenSliceCenterPressPending = true;
                emit offScreenSliceCenterRequested(so.sliceId);
                m_spotClickConsumed = true;   // suppress release-to-tune (#1772)
                ev->accept();
                return;
            }
        }
    }

    // Check for click on dBm scale strip (right edge of FFT area)
    if (y < specH) {
        const int mx = static_cast<int>(ev->position().x());
        const int stripX = width() - DBM_STRIP_W;

        if (mx >= stripX) {
            const Qt::KeyboardModifiers modifiers =
                ev->modifiers() | QGuiApplication::keyboardModifiers();
            const bool primaryClick = ev->button() == Qt::LeftButton;
            const bool is3D = (m_spectrumRenderMode == SpectrumRenderMode::Mode3D);
#ifdef Q_OS_MACOS
            const bool rangeDrag = modifiers.testFlag(Qt::ControlModifier)
                || modifiers.testFlag(Qt::MetaModifier);
            const bool controlClick = rangeDrag
                && (primaryClick || ev->button() == Qt::RightButton);
#else
            const bool rangeDrag = modifiers.testFlag(Qt::ControlModifier);
            const bool controlClick = rangeDrag && primaryClick;
#endif
            if (controlClick) {
                m_draggingDbmRange = true;
                m_dbmDragStartY = y;
                float startMinDbm = m_refLevel - m_dynamicRange;
                float startMaxDbm = m_refLevel;
                if (clampDbmRange(startMinDbm, startMaxDbm)) {
                    m_refLevel = startMaxDbm;
                    m_dynamicRange = startMaxDbm - startMinDbm;
                }
                m_dbmDragStartRef = m_refLevel;
                m_dbmDragStartRange = m_dynamicRange;
                m_dbmDragStartBottom =
                    clampDbmBottom(m_refLevel - m_dynamicRange);
                setSpectrumCursor(Qt::SizeVerCursor);
                ev->accept();
                return;
            }

            if (primaryClick) {
                // Arrow row (side by side: left = up, right = down)
                const int arrowRowTop = dbmArrowRowTop(m_topInset, specH, DBM_ARROW_H);
                if (y >= arrowRowTop && y < arrowRowTop + DBM_ARROW_H) {
                    const float bottom =
                        clampDbmBottom(m_refLevel - m_dynamicRange);
                    const float oldRefLevel = m_refLevel;
                    const bool flex3dActive = is3D && !m_kiwiSdrWaterfallActive;
                    const DbmRangeTransition::Range oldRequestRange =
                        DbmRangeTransition::manualRequestRange(
                            bottom, oldRefLevel, flex3dActive,
                            peekDssFloorDbm(), oldRefLevel - bottom);
                    const float requestedRef =
                        m_refLevel + ((mx < stripX + DBM_STRIP_W / 2) ? 10.0f : -10.0f);
                    m_dynamicRange =
                        clampDbmRangeForBottom(bottom, requestedRef - bottom);
                    m_refLevel = bottom + m_dynamicRange;
                    const DbmRangeTransition::Range requestRange =
                        DbmRangeTransition::manualRequestRange(
                            bottom, m_refLevel, flex3dActive,
                            peekDssFloorDbm(), m_dynamicRange);
                    beginDbmRangeTransition(
                        oldRequestRange.minDbm, oldRequestRange.maxDbm,
                        requestRange.minDbm, requestRange.maxDbm);
                    markDbmScaleDirty("dbmArrow");
                    refreshNoiseFloorTarget(true, true);
                    emit dbmRangeChangeRequested(
                        requestRange.minDbm, requestRange.maxDbm);
                    ev->accept();
                    return;
                }
                if (is3D) {
                    m_draggingDssFloor = true;
                    m_dbmDragStartY = y;
                    m_dssFloorDragStartDepth = -m_dssFloorOffsetDb;
                    setSpectrumCursor(Qt::SizeVerCursor);
                    ev->accept();
                    return;
                }
                // Below arrows: start dBm drag (pan reference)
                m_draggingDbm = true;
                m_dbmDragStartY = y;
                float startMinDbm = m_refLevel - m_dynamicRange;
                float startMaxDbm = m_refLevel;
                if (clampDbmRange(startMinDbm, startMaxDbm)) {
                    m_refLevel = startMaxDbm;
                    m_dynamicRange = startMaxDbm - startMinDbm;
                }
                m_dbmDragStartRef = m_refLevel;
                setSpectrumCursor(Qt::SizeVerCursor);
                ev->accept();
                return;
            }
        }
    }

    // Right-click context menu on spectrum or waterfall (cancel any active TNF drag first)
    if (ev->button() == Qt::RightButton) {
        m_draggingTnfId = -1;
        const int mx = static_cast<int>(ev->position().x());

        auto sliceDisplayName = [](const SliceOverlay& so) {
            return SliceLabel::unicodeForm(so.sliceId, so.perClientLetter);
        };
        auto addCenterLockAction =
            [this, sliceDisplayName](QMenu* targetMenu, const SliceOverlay& so,
                                     bool includeCommandName) {
            const QString sliceName = QStringLiteral("Slice %1").arg(sliceDisplayName(so));
            QAction* action = targetMenu->addAction(
                includeCommandName
                    ? QStringLiteral("Center Lock %1").arg(sliceName)
                    : sliceName);
            action->setCheckable(true);
            action->setChecked(m_centerLockSliceId == so.sliceId);
            connect(action, &QAction::triggered, this,
                    [this, sliceId = so.sliceId]() {
                emit centerLockRequested(sliceId, m_centerLockSliceId != sliceId);
            });
        };
        auto addCenterLockControls = [this, addCenterLockAction](QMenu& targetMenu) {
            if (m_sliceOverlays.isEmpty()) {
                return;
            }

            targetMenu.addSeparator();
            if (m_sliceOverlays.size() == 1) {
                addCenterLockAction(&targetMenu, m_sliceOverlays.first(), true);
                return;
            }

            QMenu* centerLockMenu = targetMenu.addMenu(QStringLiteral("Center Lock"));
            const SliceOverlay* active = activeOverlay();
            if (active) {
                addCenterLockAction(centerLockMenu, *active, false);
            }
            for (const SliceOverlay& so : m_sliceOverlays) {
                if (active && so.sliceId == active->sliceId) {
                    continue;
                }
                addCenterLockAction(centerLockMenu, so, false);
            }
        };
        // Slice Link (cross-panadapter VFO link). Keep every operation under
        // one explicit menu: no active/first-overlay anchor is inferred from
        // where the background happened to be clicked.
        auto addSliceLinkControls = [this](QMenu& targetMenu) {
            if (m_sliceLinkPairs.isEmpty()
                && m_sliceLinkCandidates.size() < 2) {
                return;
            }
            targetMenu.addSeparator();
            QMenu* linkMenu = targetMenu.addMenu(QStringLiteral("Link Slice"));

            const auto linkedPeer = [this](int sliceId) {
                for (const SliceLinkPair& pair :
                     std::as_const(m_sliceLinkPairs)) {
                    if (pair.aSliceId == sliceId) {
                        return pair.bSliceId;
                    }
                    if (pair.bSliceId == sliceId) {
                        return pair.aSliceId;
                    }
                }
                return -1;
            };
            const auto displayFor = [this](int sliceId) {
                for (const SliceLinkCandidate& candidate :
                     std::as_const(m_sliceLinkCandidates)) {
                    if (candidate.sliceId == sliceId) {
                        return candidate.display;
                    }
                }
                return QString::number(sliceId);
            };
            const auto addSectionHeader = [linkMenu](const QString& text) {
                QAction* header = linkMenu->addAction(text);
                header->setEnabled(false);
                QFont headerFont = header->font();
                headerFont.setBold(true);
                header->setFont(headerFont);
            };

            struct MenuPair {
                int aId;
                int bId;
                QString aDisplay;
                QString bDisplay;
            };
            QVector<MenuPair> currentLinks;
            for (const SliceLinkPair& pair :
                 std::as_const(m_sliceLinkPairs)) {
                MenuPair menuPair{pair.aSliceId, pair.bSliceId,
                                  displayFor(pair.aSliceId),
                                  displayFor(pair.bSliceId)};
                if (QString::localeAwareCompare(menuPair.aDisplay,
                                                menuPair.bDisplay) > 0) {
                    std::swap(menuPair.aId, menuPair.bId);
                    std::swap(menuPair.aDisplay, menuPair.bDisplay);
                }
                currentLinks.append(std::move(menuPair));
            }
            std::sort(currentLinks.begin(), currentLinks.end(),
                      [](const MenuPair& lhs, const MenuPair& rhs) {
                const int first = QString::localeAwareCompare(
                    lhs.aDisplay, rhs.aDisplay);
                if (first != 0) {
                    return first < 0;
                }
                return QString::localeAwareCompare(
                           lhs.bDisplay, rhs.bDisplay) < 0;
            });

            if (!currentLinks.isEmpty()) {
                addSectionHeader(QStringLiteral("Current Links"));
                for (const MenuPair& pair : std::as_const(currentLinks)) {
                    QAction* action = linkMenu->addAction(
                        QStringLiteral("    Slice %1 ⇄ Slice %2")
                            .arg(pair.aDisplay, pair.bDisplay));
                    action->setCheckable(true);
                    action->setChecked(true);
                    connect(action, &QAction::triggered, this,
                            [this, aId = pair.aId, bId = pair.bId]() {
                        emit sliceLinkRequested(aId, bId, false);
                    });
                }
            }

            QVector<const SliceLinkCandidate*> available;
            for (const SliceLinkCandidate& candidate :
                 std::as_const(m_sliceLinkCandidates)) {
                if (linkedPeer(candidate.sliceId) < 0) {
                    available.append(&candidate);
                }
            }
            std::sort(available.begin(), available.end(),
                      [](const SliceLinkCandidate* lhs,
                         const SliceLinkCandidate* rhs) {
                const int displayOrder = QString::localeAwareCompare(
                    lhs->display, rhs->display);
                if (displayOrder != 0) {
                    return displayOrder < 0;
                }
                return lhs->sliceId < rhs->sliceId;
            });
            if (available.size() >= 2) {
                if (!currentLinks.isEmpty()) {
                    linkMenu->addSeparator();
                }
                addSectionHeader(QStringLiteral("Available Links"));
                for (int sourceIndex = 0;
                     sourceIndex < available.size() - 1; ++sourceIndex) {
                    const SliceLinkCandidate* source =
                        available.at(sourceIndex);
                    for (int peerIndex = sourceIndex + 1;
                         peerIndex < available.size(); ++peerIndex) {
                        const SliceLinkCandidate* peer =
                            available.at(peerIndex);
                        QAction* action = linkMenu->addAction(
                            QStringLiteral("    Slice %1 ⇄ Slice %2")
                                .arg(source->display, peer->display));
                        action->setCheckable(true);
                        action->setChecked(false);
                        connect(action, &QAction::triggered, this,
                                [this, aId = source->sliceId,
                                 bId = peer->sliceId]() {
                            emit sliceLinkRequested(aId, bId, true);
                        });
                    }
                }
            }
        };

        // Right-click on off-screen slice indicator → slice context menu
        for (int oi = 0; oi < m_offScreenRects.size(); ++oi) {
            if (!m_offScreenRects[oi].isNull() &&
                m_offScreenRects[oi].contains(QPoint(mx, y))) {
                const auto& so = m_sliceOverlays[oi];
                // Follow display mode so menu labels match the pill above (#2606).
                const QString letter =
                    SliceLabel::unicodeForm(so.sliceId, so.perClientLetter);
                ScopedChildWidget<QMenu> menuOwner(this);
                QMenu& menu = *menuOwner.get();
                menu.addAction(QString("Close Slice %1").arg(letter), this,
                    [this, id = so.sliceId]{ emit sliceCloseRequested(id); });
                menu.addAction(QString("Move Slice %1 Here").arg(letter), this,
                    [this, id = so.sliceId]{ emit sliceTuneRequested(id, m_centerMhz); });
                QAction* centerAct = menu.addAction(QString("Center Slice %1").arg(letter), this,
                    [this, freq = so.freqMhz]{
                        if (!panGeometryConfirmationRequired()) {
                            m_centerMhz = freq;
                            noteTraceGeometryChange();
                            markOverlayDirty("centerSlice");
                        }
                        emit centerChangeRequested(freq);
                    });
                if (m_viewLocked) {
                    centerAct->setEnabled(false);
                    centerAct->setStatusTip(tr("Lock view is on: unlock the view to center the slice."));
                }
                menu.addSeparator();
                addCenterLockAction(&menu, so, true);
                addSliceLinkControls(menu);
                ev->accept();
                menu.exec(ev->globalPosition().toPoint());
                return;
            }
        }

        const double freqMhz = xToMhz(mx);
        const int hitTnf = tnfAtPixel(mx);

        // Check if right-click is on an existing spot label. Presence comes
        // from the rect hit, never from the spot ID: client-side IDs (memory,
        // passive-local — DX/RBN/WSJT-X/POTA/manual on HL2, Icom, Passive
        // mode) are negative by construction, TCI-injected ones positive, so
        // the sign says nothing about presence (#6037).
        const SpotLabelPolicy::LabelHit hit = SpotLabelPolicy::resolveLabelHit(
            m_spotClickRects, m_spotMarkers,
            QPoint(mx, static_cast<int>(ev->position().y())));

        ScopedChildWidget<QMenu> menuOwner(this);
        QMenu& menu = *menuOwner.get();

        // Spot-on-label context menu
        if (hit.menu != SpotLabelPolicy::Menu::General) {
            SpotLabelPolicy::SpotLabelActions actions;
            actions.applyMemory = [this](int id) { emit spotTriggered(id); };
            actions.tune = [this](double mhz) { emit frequencyClicked(mhz); };
            actions.copyCallsign = [](const QString& call) {
                QApplication::clipboard()->setText(call);
            };
            actions.lookupQrz = [](const QString& call) {
                QDesktopServices::openUrl(QUrl("https://www.qrz.com/db/" + call));
            };
            actions.remove = [this](int id) { emit spotRemoveRequested(id); };
            SpotLabelPolicy::addSpotLabelActions(menu, this, hit.menu, hit.spotId,
                                                 hit.callsign, hit.freqMhz, actions);
        }
        // TNF context menu (when clicking on a TNF marker)
        else if (hitTnf >= 0) {
            const TnfMarker* tnf = tnfMarkerById(hitTnf);
            if (tnf) {
                auto* infoAction = new QWidgetAction(&menu);
                auto* infoWidget = new QWidget(&menu);
                auto* infoLayout = new QVBoxLayout(infoWidget);
                infoLayout->setContentsMargins(10, 6, 10, 6);
                infoLayout->setSpacing(2);

                auto* freqLabel = new QLabel(QString("%1 MHz").arg(formatFlagFrequency(tnf->freqMhz)), infoWidget);
                auto* widthLabel = new QLabel(QString("Width: %1 Hz").arg(tnf->widthHz), infoWidget);
                auto* separator = new QFrame(infoWidget);
                separator->setFrameShape(QFrame::HLine);
                separator->setFrameShadow(QFrame::Plain);
                separator->setStyleSheet("color: rgba(90, 110, 130, 180);");

                infoWidget->setStyleSheet(
                    "background: rgba(40, 48, 58, 190);"
                    "color: rgba(200, 216, 232, 170);");
                infoLayout->addWidget(freqLabel);
                infoLayout->addWidget(widthLabel);
                infoLayout->addSpacing(4);
                infoLayout->addWidget(separator);
                // Prevent the info header from closing the menu on click
                infoWidget->setAttribute(Qt::WA_TransparentForMouseEvents);
                infoAction->setEnabled(false);
                infoAction->setDefaultWidget(infoWidget);
                menu.addAction(infoAction);
            }
            menu.addAction("Remove TNF", this, [this, hitTnf]{ emit tnfRemoveRequested(hitTnf); });
            auto* widthMenu = menu.addMenu("Width");
            // Only the presets the radio can actually produce. On a host-DSP
            // notch the floor is real — WDSP widens anything narrower without
            // saying so — so offering 50 Hz against a 200 Hz floor would put
            // three menu entries on screen that all give the same notch.
            for (int w : {50, 100, 200, 500}) {
                if (w < m_notchMinWidthHz || w > m_notchMaxWidthHz)
                    continue;
                QAction* action = widthMenu->addAction(QString("%1 Hz").arg(w), this,
                    [this, hitTnf, w]{ emit tnfWidthRequested(hitTnf, w); });
                action->setCheckable(true);
                action->setChecked(tnf && tnf->widthHz == w);
            }
            // Depth is a Flex TNF concept. A host-DSP notch is a full null with
            // no depth parameter, so the submenu is omitted rather than left
            // offering three settings that behave identically.
            if (m_notchHasDepth) {
                auto* depthMenu = menu.addMenu("Depth");
                const int currentDepth = tnf ? tnf->depthDb : 1;
                for (const auto& option : std::initializer_list<std::pair<const char*, int>>{
                         {"Normal", 1}, {"Deep", 2}, {"Very Deep", 3}}) {
                    QAction* action = depthMenu->addAction(option.first, this,
                        [this, hitTnf, depth = option.second]{ emit tnfDepthRequested(hitTnf, depth); });
                    action->setCheckable(true);
                    action->setChecked(currentDepth == option.second);
                }
            }
            // Client-side render preference, not a notch attribute, so it is
            // separated from the radio-owned Width/Depth entries above it.
            // Global on purpose (like Extended Passband): TNF ids are
            // radio-assigned and get recycled, so a per-notch flag would follow
            // the id onto a different notch after a reconnect.
            menu.addSeparator();
            QAction* extendedTnfAction = menu.addAction("Extended TNF");
            extendedTnfAction->setCheckable(true);
            extendedTnfAction->setChecked(m_extendedTnf);
            connect(extendedTnfAction, &QAction::toggled, this, &SpectrumWidget::setExtendedTnf);

            // "Permanent" means the RADIO keeps the notch across a power cycle,
            // so it needs a radio with somewhere to keep it — which an HL2, with
            // no configuration store at all, does not have.
            //
            // Gated on the same flag as depth because both are radio-OWNED notch
            // attributes and today no family has one without the other. Split
            // them into their own capability the moment one does.
            if (m_notchHasDepth) {
                menu.addSeparator();
                bool isPerm = false;
                for (const auto& t : m_tnfMarkers)
                    if (t.id == hitTnf) { isPerm = t.permanent; break; }
                if (isPerm)
                    menu.addAction("Make Temporary", this, [this, hitTnf]{ emit tnfPermanentRequested(hitTnf, false); });
                else
                    menu.addAction("Make Permanent", this, [this, hitTnf]{ emit tnfPermanentRequested(hitTnf, true); });
            }
        }
        // General area context menu
        else {
            // Snap frequency to step size for spot placement
            double snappedMhz = freqMhz;
            if (m_stepHz > 0) {
                const double stepMhz = m_stepHz / 1e6;
                snappedMhz = std::round(freqMhz / stepMhz) * stepMhz;
            }
            const QString freqStr = QString::number(snappedMhz, 'f', 6);
            menu.addAction(QString("Add Spot at %1 MHz...").arg(freqStr), this,
                [this, snappedMhz]{ showAddSpotDialog(snappedMhz); });
            // Absent, not disabled, on a radio with no notch engine — and
            // absent once the radio is full rather than silently doing nothing.
            if (m_maxNotchFilters > 0 && m_tnfMarkers.size() < m_maxNotchFilters) {
                menu.addAction(QString("Add TNF at %1 MHz").arg(freqStr), this,
                    [this, freqMhz]{ emit tnfCreateRequested(freqMhz); });
            }
            menu.addAction(QString("Add Slice at %1 MHz").arg(freqStr), this,
                [this, snappedMhz]{ emit sliceCreateRequested(snappedMhz); });
        }

        if (hitTnf < 0) {
            if (m_capturePlacementAction) {
                menu.addAction(m_capturePlacementAction);
            }
            addCenterLockControls(menu);
            addSliceLinkControls(menu);

            // Close Slice option (only when multiple slices exist)
            if (m_sliceOverlays.size() > 1) {
                menu.addSeparator();
                int closestSlice = -1;
                int closestDist = INT_MAX;
                QString closestLetter;
                for (const auto& so : m_sliceOverlays) {
                    int dist = std::abs(mx - mhzToX(so.freqMhz));
                    if (dist < closestDist) {
                        closestDist = dist;
                        closestSlice = so.sliceId;
                        closestLetter = so.perClientLetter;
                    }
                }
                if (closestSlice >= 0) {
                    const QString letter =
                        SliceLabel::unicodeForm(closestSlice, closestLetter);
                    menu.addAction(QString("Close Slice %1").arg(letter), this,
                        [this, closestSlice]{ emit sliceCloseRequested(closestSlice); });
                }
            }

            menu.addSeparator();
            QMenu* timeMenu = menu.addMenu(tr("Waterfall Time Markers"));
            timeMenu->setObjectName(QStringLiteral("waterfallTimeMarkersMenu"));
            QActionGroup* timeGroup = new QActionGroup(timeMenu);
            timeGroup->setExclusive(true);
            for (const int seconds : kWaterfallMarkerIntervals) {
                const QString label = seconds == 0 ? tr("Off")
                    : seconds < 60 ? tr("%1 seconds").arg(seconds)
                    : seconds == 60 ? tr("1 minute")
                    : tr("%1 minutes").arg(seconds / 60);
                QAction* action = timeMenu->addAction(label);
                action->setObjectName(QStringLiteral("waterfallTimeMarkers%1").arg(seconds));
                action->setCheckable(true);
                action->setChecked(seconds == m_wfTimeMarkerSeconds);
                timeGroup->addAction(action);
                connect(action, &QAction::triggered, this, [this, seconds]() {
                    setWaterfallTimeMarkerSeconds(seconds);
                });
            }
            QAction* tuneGuideAction = menu.addAction("Show Tune Guides");
            tuneGuideAction->setCheckable(true);
            tuneGuideAction->setChecked(m_showTuneGuides);
            connect(tuneGuideAction, &QAction::toggled, this, &SpectrumWidget::setShowTuneGuides);

            // #4526: lives next to Show Tune Guides rather than a Spots-dialog
            // checkbox, but unlike Show Tune Guides this is per-PAN, not
            // global — showing it on the 20 m pan while hiding it on the
            // 40 m pan is the normal case for a two-slice/two-instance WSJT-X
            // setup. See SpectrumWidget::setShowWsjtxFreq().
            QAction* wsjtxFreqAction = menu.addAction("Show WSJT-X Rx/Tx Frequency");
            wsjtxFreqAction->setCheckable(true);
            wsjtxFreqAction->setChecked(m_showWsjtxFreq);
            connect(wsjtxFreqAction, &QAction::toggled, this, &SpectrumWidget::setShowWsjtxFreq);

            // #5711: per-pan spot marker visibility. Sits beside the WSJT-X
            // Rx/Tx overlay — both are per-pan display preferences. NOT
            // propagated to siblings. Gates the entire drawSpotMarkers()
            // overlay (DX cluster, WSJT-X decoded stations, S-History, QRM).
            QAction* spotMarkersAction = menu.addAction(tr("Show Spot Markers"));
            spotMarkersAction->setCheckable(true);
            spotMarkersAction->setChecked(m_spotMarkersOnPan);
            connect(spotMarkersAction, &QAction::toggled,
                    this, &SpectrumWidget::setSpotMarkersOnPan);

            QAction* extendedLineAction = menu.addAction("Extended Frequency Line");
            extendedLineAction->setCheckable(true);
            extendedLineAction->setChecked(m_extendedFrequencyLine);
            connect(extendedLineAction, &QAction::toggled, this, &SpectrumWidget::setExtendedFrequencyLine);

            QAction* extendedPassbandAction = menu.addAction("Extended Passband");
            extendedPassbandAction->setCheckable(true);
            extendedPassbandAction->setChecked(m_extendedPassband);
            connect(extendedPassbandAction, &QAction::toggled, this, &SpectrumWidget::setExtendedPassband);

            // Same toggle the TNF marker's own menu offers, surfaced beside its
            // sibling overlay switches so it is findable without hunting for a
            // notch. Gated on the notch CAPABILITY, not on the current notch
            // list: a radio with an engine and no notches yet should still be
            // able to arm the overlay in advance, and gating on the list would
            // hide the entry in exactly the case this second surface exists to
            // serve. Absent (not disabled) on a radio with no notch engine,
            // which never grows one mid-session.
            if (m_maxNotchFilters > 0) {
                QAction* extendedTnfAction = menu.addAction("Extended TNF");
                extendedTnfAction->setCheckable(true);
                extendedTnfAction->setChecked(m_extendedTnf);
                connect(extendedTnfAction, &QAction::toggled, this, &SpectrumWidget::setExtendedTnf);
            }

            if (m_spectrumRenderMode == SpectrumRenderMode::Mode3D) {
                QAction* depthAction = menu.addAction("3D Slice Shadow");
                depthAction->setCheckable(true);
                depthAction->setChecked(m_threeDSliceDepth);
                connect(depthAction, &QAction::toggled,
                        this, &SpectrumWidget::setThreeDSliceDepth);
            }

            menu.addSeparator();
            bool floating = m_isFloating;
            QAction* popOutAction = menu.addAction(floating ? "\u21a9 Dock" : "\u2197 Pop out");
            connect(popOutAction, &QAction::triggered, this, [this, floating]() {
                emit popOutRequested(!floating);
            });
        }

        ev->accept();
        menu.exec(ev->globalPosition().toPoint());
        return;
    }

    // Check for click on TNF marker in FFT area → start drag
    if (ev->button() == Qt::LeftButton && y < specH) {
        const int mx = static_cast<int>(ev->position().x());
        const int hitTnf = tnfAtPixel(mx);
        if (hitTnf >= 0) {
            m_draggingTnfId = hitTnf;
            m_tnfDragStartPos = ev->position().toPoint();
            for (const auto& t : m_tnfMarkers) {
                if (t.id == hitTnf) {
                    m_dragTnfOrigWidthHz = t.widthHz;
                    m_dragTnfLastFreq = t.freqMhz;
                    m_dragTnfLastWidthHz = t.widthHz;
                    break;
                }
            }
            setSpectrumCursor(Qt::SizeAllCursor);
            ev->accept();
            return;
        }
    }

    // Check for click on an inactive slice overlay — switch active so the next
    // interaction targets the clicked slice's passband/marker.
    if (y < specH) {
        const int mx = static_cast<int>(ev->position().x());
        const SliceOverlay* ao = activeOverlay();
        for (const auto& so : m_sliceOverlays) {
            if (so.isActive) {
                continue;
            }
            if (overlaysAreAttachedDiversityPair(ao, so)) {
                continue;
            }
            const int sliceX = mhzToX(so.freqMhz);
            const int loX = mhzToX(so.freqMhz + so.filterLowHz / 1.0e6);
            const int hiX = mhzToX(so.freqMhz + so.filterHighHz / 1.0e6);
            const int left = std::min(loX, hiX);
            const int right = std::max(loX, hiX);
            const int edgeHit = filterEdgeHitAtPixel(mx, loX, hiX, kFilterEdgeGrabPx);
            if (edgeHit != 0) {
                const int edgeHz = edgeHit < 0 ? so.filterLowHz : so.filterHighHz;
                emit sliceClicked(so.sliceId);
                m_draggingFilter = edgeHit < 0 ? FilterEdge::Low : FilterEdge::High;
                m_filterDragStartX = mx;
                m_filterDragStartHz = edgeHz;
                setSpectrumCursor(Qt::SizeHorCursor);
                ev->accept();
                return;
            }
            // Slice badge area in top 25px
            if (mx >= sliceX - 8 && mx <= sliceX + 35 && y <= flagTopPad() + 25) {
                emit sliceClicked(so.sliceId);
                ev->accept();
                return;
            }
            // Center line anywhere vertically
            if (std::abs(mx - sliceX) <= 8) {
                emit sliceClicked(so.sliceId);
                ev->accept();
                return;
            }
            // Filter passband body anywhere in the FFT area: activate and
            // immediately enter VFO drag so the first click-drag retunes.
            if (mx >= left && mx <= right) {
                emit sliceClicked(so.sliceId);
                m_draggingVfo = true;
                m_vfoDragPanEchoHoldUntilMs = 0;
                emit sliceDragActiveChanged(true);
                m_vfoDragLastX = mx;
                m_vfoDragOffsetHz = static_cast<int>(
                    std::round((xToMhz(mx) - so.freqMhz) * 1.0e6));
                setSpectrumCursor(Qt::ClosedHandCursor);
                ev->accept();
                return;
            }
        }
    }

    // Check for click on filter edges in FFT area (8px grab zone — bumped
    // from 5px, the 5px target was too easy to miss especially when the
    // edge sits near the VFO line. #2259)
    if (y < specH) {
        const auto* ao = activeOverlay();
        if (!ao) { ev->accept(); return; }
        const int mx = static_cast<int>(ev->position().x());
        const int loX = mhzToX(ao->freqMhz + ao->filterLowHz / 1.0e6);
        const int hiX = mhzToX(ao->freqMhz + ao->filterHighHz / 1.0e6);

        const int edgeHit = filterEdgeHitAtPixel(mx, loX, hiX, kFilterEdgeGrabPx);
        if (edgeHit != 0) {
            m_draggingFilter = edgeHit < 0 ? FilterEdge::Low : FilterEdge::High;
            // Store anchor offset so the edge doesn't snap to cursor (#764)
            const int edgeHz = (m_draggingFilter == FilterEdge::Low) ? ao->filterLowHz : ao->filterHighHz;
            m_filterDragStartX = mx;
            m_filterDragStartHz = edgeHz;

            setSpectrumCursor(Qt::SizeHorCursor);
            ev->accept();
            return;
        }

        // Click inside the filter passband → start VFO drag (#404)
        if (filterPassbandBodyHitAtPixel(mx, loX, hiX, kFilterEdgeGrabPx)) {
            m_draggingVfo = true;
            m_vfoDragPanEchoHoldUntilMs = 0;
            emit sliceDragActiveChanged(true);
            m_vfoDragLastX = mx;
            m_vfoDragOffsetHz = static_cast<int>(std::round((xToMhz(mx) - ao->freqMhz) * 1.0e6));
            setSpectrumCursor(Qt::ClosedHandCursor);
            ev->accept();
            return;
        }
    }

    // Click in FFT area → start pan drag (tune on double-click only)
    beginPanDrag(*ev);
    setSpectrumCursor(Qt::ClosedHandCursor);
    ev->accept();
}

static QString spotMarkerTooltip(const SpectrumWidget::SpotMarker& sm);

// Tune for the in-window drag path. Routed through edgePanTuneRequested with
// the center unchanged so the drag bypasses pan-follow/reveal, whose
// flag-extended trigger (#2761) would fight the edge-pan velocity zone; that
// zone owns all panning. MainWindow skips the pan command when center is equal.
void SpectrumWidget::driveVfoDragTune(int mx, const char* phase)
{
    const double rawMhz = xToMhz(mx) - m_vfoDragOffsetHz / 1.0e6;
    // A locked view never edge-pans, so the slice stops at the hold window's edge.
    const double mhz = m_viewLocked
        ? PanViewLockPolicy::clampToViewOnStep(rawMhz, m_centerMhz,
                                               viewLockHoldBandwidthMhz(), m_stepHz)
        : snapToStep(rawMhz, m_stepHz);
    qCDebug(lcPerf).nospace()
        << "SliceDrag phase=" << phase
        << " mx=" << mx << " w=" << width()
        << " center=" << m_centerMhz << " bw=" << m_bandwidthMhz
        << " tuneMhz=" << mhz;
    emit edgePanTuneRequested(m_centerMhz, mhz);
}

// Start the edge-pan velocity timer while the cursor sits in the edge zone
// (within kVfoDragEdgeZoneFrac of either border), stop it otherwise.  Returns
// whether the cursor is currently in the edge zone, so the caller can skip the
// normal in-window tune and let the timer own panning.  Restarts the hold ramp
// each time the zone is (re-)entered.  (user-reported)
bool SpectrumWidget::updateVfoDragEdgePan(int mx)
{
    // contentWidth(): the right zone must end at the tape, not the widget edge
    // — otherwise its first DBM_STRIP_W px sit under the opaque strip and the
    // drag-to-edge feel is asymmetric vs the left (#3482).
    const int zonePx = std::max(1, static_cast<int>(contentWidth() * kVfoDragEdgeZoneFrac));
    const bool inEdgeZone = !m_vfoDragEdgePanDisabled && !m_viewLocked
        && ((mx <= zonePx) || (mx >= contentWidth() - zonePx));
    if (!m_vfoDragEdgePanTimer) {
        return inEdgeZone;
    }
    if (inEdgeZone) {
        if (!m_vfoDragEdgePanTimer->isActive()) {
            m_vfoDragEdgeHoldTicks = 0;     // fresh ramp on (re-)entry
            m_vfoDragEdgePanTimer->start();
        }
    } else if (m_vfoDragEdgePanTimer->isActive()) {
        m_vfoDragEdgePanTimer->stop();
    }
    return inEdgeZone;
}

// One edge-pan velocity tick: pan the view at a speed that scales with how deep
// the cursor is in the edge zone (depth) and ramps up the longer it is held,
// keeping the dragged slice parked just inside the leading edge.  Unlike the
// reveal-follow
// (a position controller whose nudge is bounded by the cursor's bounded
// overshoot — the old "rubber band" creep), this is a velocity controller, so
// the band sweeps continuously and reaches across the whole range.  Pans the
// waterfall/overlay locally for an immediate response, then hands the
// pan+tune to MainWindow via edgePanTuneRequested (no reveal).  (user-reported)
void SpectrumWidget::edgePanVelocityStep()
{
    const int w = contentWidth();  // zones frame the frequency canvas (#3482)
    const int zonePx = std::max(1, static_cast<int>(w * kVfoDragEdgeZoneFrac));
    int borderDist;
    double dir;
    if (m_vfoDragLastX <= zonePx) {
        borderDist = m_vfoDragLastX;
        dir = -1.0;                          // pan toward lower frequencies
    } else if (m_vfoDragLastX >= w - zonePx) {
        borderDist = w - m_vfoDragLastX;
        dir = 1.0;                           // pan toward higher frequencies
    } else {
        m_vfoDragEdgePanTimer->stop();         // cursor left the zone
        return;
    }

    const double depth = std::clamp(
        static_cast<double>(zonePx - borderDist) / static_cast<double>(zonePx), 0.0, 1.0);
    ++m_vfoDragEdgeHoldTicks;
    const double rampFactor = std::min(1.0,
        static_cast<double>(m_vfoDragEdgeHoldTicks * m_edgePanIntervalMs)
            / static_cast<double>(std::max(1, m_edgePanRampMs)));
    const double vmaxBwPerSec = m_edgePanVmaxPctBw / 100.0;
    const double deltaMhz = depth * rampFactor * vmaxBwPerSec * effectiveBandwidthMhz()
                          * (m_edgePanIntervalMs / 1000.0);
    if (deltaMhz <= 0.0) {
        return;
    }

    const double newCenter = std::max(m_centerMhz + dir * deltaMhz, m_bandwidthMhz / 2.0);
    if (qFuzzyCompare(newCenter, m_centerMhz)) {
        return;
    }

    const double requestedCenterOffset = newCenter - m_centerMhz;
    if (!panGeometryConfirmationRequired()) {
        reprojectWaterfall(m_centerMhz, m_bandwidthMhz, newCenter, m_bandwidthMhz);
        m_centerMhz = newCenter;
        noteTraceGeometryChange();
        markOverlayDirty("edgePan");
    }

    // Park the slice a comfortable margin inside the leading edge rather than
    // exactly under the cursor: the cursor is jammed against the window border,
    // so following it literally pushes the slice (and its flag) off-screen.
    // Clamping the reference X to the zone boundary keeps the slice visibly
    // parked at the edge while the band scrolls under it, and stays continuous
    // with the in-window path at the boundary.  (user-reported)
    const int sliceX = std::clamp(m_vfoDragLastX, zonePx, w - zonePx);
    const double sliceFreq = snapToStep(xToMhz(sliceX) - m_vfoDragOffsetHz / 1.0e6
        + (panGeometryConfirmationRequired() ? requestedCenterOffset : 0.0), m_stepHz);
    qCDebug(lcPerf).nospace()
        << "SliceDrag phase=edgepan dir=" << dir
        << " depth=" << depth << " ramp=" << rampFactor
        << " dMhz=" << deltaMhz << " center=" << m_centerMhz
        << " sliceX=" << sliceX << " sliceMhz=" << sliceFreq;
    emit edgePanTuneRequested(newCenter, sliceFreq);
}

void SpectrumWidget::schedulePanDragDeferredUpdate()
{
    if (m_panDragDeferredUpdateScheduled) {
        return;
    }

    m_panDragDeferredUpdateScheduled = true;
    QTimer::singleShot(kPanDragFrameMs, this, [this]() {
        m_panDragDeferredUpdateScheduled = false;
        if (!m_draggingPan || !m_panDragPendingCenterValid) {
            return;
        }
        applyPanDragCenter(m_panDragPendingCenterMhz, false);
    });
}

void SpectrumWidget::schedulePanDragSettleUpdate()
{
    if (m_panDragSettleTimer) {
        m_panDragSettleTimer->start(kPanDragSettleMs);
    }
}

void SpectrumWidget::scheduleFrequencyRangeSettleUpdate(double centerMhz,
                                                        double bandwidthMhz)
{
    // Every current caller is a bandwidth-zoom path (button, scale drag,
    // native gesture, or wheel). Coalesce them so only the final settled
    // bandwidth can arm a fresh-frame 3D floor resynchronization.
    m_dssZoomFloorSync.noteBandwidthChange();
    if (m_dssZoomFloorSyncTimer) {
        m_dssZoomFloorSyncTimer->stop();
    }
    m_frequencyRangeSettlePending = true;
    if (std::isfinite(centerMhz) && std::isfinite(bandwidthMhz)
        && centerMhz > 0.0 && bandwidthMhz > 0.0) {
        m_frequencyRangePendingValid = true;
        m_frequencyRangePendingCenterMhz = centerMhz;
        m_frequencyRangePendingBandwidthMhz = bandwidthMhz;
    }
    if (m_frequencyRangeSettleTimer) {
        m_frequencyRangeSettleTimer->start(kFrequencyRangeSettleMs);
    }
}

void SpectrumWidget::finishFrequencyRangeSettleUpdate()
{
    if (m_frequencyRangeSettleTimer) {
        m_frequencyRangeSettleTimer->stop();
    }
    if (!m_frequencyRangeSettlePending && !m_frequencyPreviewActive
        && !m_frequencyRangeCommandThrottle.hasPending()) {
        return;
    }

    commitFrequencyPreview();
    // Land the radio on the exact final center/bandwidth pair even when the
    // last high-rate gesture event fell inside the command throttle window.
    const bool confirmedRequest = panGeometryConfirmationRequired()
        && m_frequencyRangePendingValid;
    requestFrequencyRangeChange(
        confirmedRequest ? m_frequencyRangePendingCenterMhz : m_centerMhz,
        confirmedRequest ? m_frequencyRangePendingBandwidthMhz : m_bandwidthMhz, true);
    m_frequencyRangeSettlePending = false;
    m_frequencyRangePendingValid = false;
    if (m_dssZoomFloorSyncTimer) {
        m_dssZoomFloorSyncTimer->stop();
    }
    armDssZoomFloorSyncAfterSettle();
    emit frequencyRangeSettled(m_centerMhz, m_bandwidthMhz);
}

void SpectrumWidget::endBandwidthDrag()
{
    m_draggingBandwidth = false;
    setSpectrumCursor(Qt::CrossCursor);
    if (!panGeometryConfirmationRequired()) {
        scheduleFrequencyRangeSettleUpdate(m_centerMhz, m_bandwidthMhz);
    }
    finishFrequencyRangeSettleUpdate();
}

// The range can no longer change (the span became fixed or the view locked),
// so the span gesture in flight requests nothing more. The owner re-pushes the
// radio's geometry instead of the preview landing. Pan and VFO drags own the
// view until their release, so the re-sync waits for them.
void SpectrumWidget::discardSpanGesture()
{
    if (!frequencyRangeGestureActive() && !m_frequencyRangeCommandThrottle.hasPending()) {
        return;
    }
    if (m_draggingBandwidth) {
        m_draggingBandwidth = false;
        m_spotClickConsumed = true;  // the press began a drag, not a click
        setSpectrumCursor(Qt::CrossCursor);
    }
    m_frequencyRangeSettlePending = false;
    m_frequencyRangePendingValid = false;
    m_frequencyRangeCommandThrottle.clear();
    for (QTimer* timer : {m_frequencyRangeSettleTimer, m_frequencyRangeCommandTimer}) {
        if (timer) { timer->stop(); }
    }
    // A pane still showing KiwiSDR owns its range, and on leaving KiwiSDR
    // MainWindow's reconcile brings the radio to this view: no re-sync.
    const bool resync = !m_kiwiSdrDisplaySourceKiwi;
    if (m_draggingPan || m_draggingVfo) {
        // A pan drag shares the zoom's preview and commits it on release; a
        // VFO drag does not, so the dropped zoom's preview lands here.
        if (!m_draggingPan) {
            commitFrequencyPreview();
        }
        if (resync) {
            deferIncomingRange(m_centerMhz, m_bandwidthMhz);
        }
        return;
    }
    commitFrequencyPreview();
    if (resync) {
        emit panGeometryResyncNeeded();
    }
    if (m_dssZoomFloorSyncTimer) {
        m_dssZoomFloorSyncTimer->stop();
    }
    armDssZoomFloorSyncAfterSettle();
    emit frequencyRangeSettled(m_centerMhz, m_bandwidthMhz);
}

void SpectrumWidget::beginPanDrag(const QMouseEvent& press)
{
    m_draggingPan = true;
    m_panDragFromTouch = press.source() == Qt::MouseEventSynthesizedByQt
        || press.source() == Qt::MouseEventSynthesizedBySystem;
    m_panDragStartX = static_cast<int>(press.position().x());
    m_panDragStartCenter = m_centerMhz;
    m_panDragWaterfallFrameCenterMhz = m_centerMhz;
    m_panDragLastCommandCenterMhz = m_centerMhz;
    m_panDragPendingCenterMhz = m_centerMhz;
    m_panDragPendingCenterValid = false;
    m_panDragDeferredUpdateScheduled = false;
    m_panDragWaterfallClock.invalidate();
    m_panDragCommandClock.invalidate();
    if (m_panDragSettleTimer) {
        m_panDragSettleTimer->stop();
    }
}

void SpectrumWidget::endPanDrag()
{
    m_draggingPan = false;
    if (m_panDragSettleTimer) {
        m_panDragSettleTimer->stop();
    }
    applyPanDragCenter(panGeometryConfirmationRequired()
                           ? m_panDragPendingCenterMhz : m_centerMhz, true);
    commitFrequencyPreview();
    m_panDragWaterfallFrameCenterMhz = m_centerMhz;
    emit panDragSettled(m_centerMhz, m_bandwidthMhz);
    m_panDragPendingCenterValid = false;
    m_panDragDeferredUpdateScheduled = false;
    m_panDragWaterfallClock.invalidate();
    m_panDragCommandClock.invalidate();
    setSpectrumCursor(Qt::CrossCursor);
    if (s_starstruckSound) { s_starstruckSound->stop(); }
}

void SpectrumWidget::applyPanDragCenter(double newCenterMhz, bool force)
{
    if (!std::isfinite(newCenterMhz) || m_viewLocked) {
        return;
    }

    bool needsDeferredFlush = false;
    if (!panGeometryConfirmationRequired()) {
        const bool waterfallChanged =
            !mhzNearlyEqual(newCenterMhz, m_panDragWaterfallFrameCenterMhz);
        const bool previewed = waterfallChanged && updateFrequencyPreview(
            m_panDragWaterfallFrameCenterMhz, m_bandwidthMhz,
            newCenterMhz, m_bandwidthMhz);
        if (!previewed) {
            const bool waterfallDue = force || !m_panDragWaterfallClock.isValid()
                || m_panDragWaterfallClock.elapsed() >= kPanDragFrameMs;
            if (waterfallChanged && waterfallDue) {
                handleWaterfallFrequencyFrameChange(m_panDragWaterfallFrameCenterMhz,
                                                    m_bandwidthMhz,
                                                    newCenterMhz,
                                                    m_bandwidthMhz);
                m_panDragWaterfallFrameCenterMhz = newCenterMhz;
                m_panDragWaterfallClock.restart();
            } else if (waterfallChanged) {
                needsDeferredFlush = true;
            }
        }
        if (waterfallChanged) {
            reprojectSpectrum(m_centerMhz, m_bandwidthMhz,
                              newCenterMhz, m_bandwidthMhz);
        }

        m_centerMhz = newCenterMhz;
        noteTraceGeometryChange();
        if (previewed) {
            scheduleFrequencyPreviewFrame();
        } else {
            markOverlayDirty("panDrag");
        }
    }

    const bool commandChanged =
        !mhzNearlyEqual(newCenterMhz, m_panDragLastCommandCenterMhz);
    const bool commandDue = force || !m_panDragCommandClock.isValid()
        || m_panDragCommandClock.elapsed() >= kPanDragCommandMs;
    if (commandChanged && commandDue) {
        emit centerChangeRequested(newCenterMhz);
        m_panDragLastCommandCenterMhz = newCenterMhz;
        m_panDragCommandClock.restart();
    } else if (commandChanged) {
        needsDeferredFlush = true;
    }

    if (force || !needsDeferredFlush) {
        m_panDragPendingCenterValid = false;
        return;
    }

    schedulePanDragDeferredUpdate();
}

void SpectrumWidget::mouseMoveEvent(QMouseEvent* ev)
{
    PerfInputScope perfScope("mouseMove");
    if (PerfTelemetry::instance().enabled()) {
        const qint64 nowNs = PerfTelemetry::nowNs();
        if (m_lastMouseMoveNs > 0) {
            PerfTelemetry::instance().recordMouseMoveGap(
                static_cast<double>(nowNs - m_lastMouseMoveNs) / 1000000.0);
        }
        m_lastMouseMoveNs = nowNs;
    }
    const auto dragStatePublisher = makeScopeExit([this] { publishPerfDragState(); });
    (void)dragStatePublisher;

    const int chromeH  = freqScaleH() + DIVIDER_H;
    const int contentH = height() - chromeH;
    const int specH = static_cast<int>(contentH * m_spectrumFrac);
    const int y = static_cast<int>(ev->position().y());
    const int mx = static_cast<int>(ev->position().x());
    const QPoint mousePos = ev->position().toPoint();
    Qt::CursorShape sliceCursorShape = Qt::ArrowCursor;
    const bool overSliceCursorTarget = sliceCursorShapeAt(mousePos, sliceCursorShape);
    if (!anyDragActive()) {
        if (overSliceCursorTarget) {
            setVfoCursorOverride(sliceCursorShape);
        } else {
            clearVfoCursorOverride();
        }
    }

    // Let child widgets (overlay menu buttons) own the pointer while hovered so
    // their tooltips are not killed by SpectrumWidget's QToolTip::hideText() calls.
    // Slice passband/edge zones are still owned by the spectrum because their
    // cursor advertises the drag action before click. (#2355)
    if (!anyDragActive() && childAt(mousePos) && !overSliceCursorTarget) {
        ev->ignore();
        return;
    }

    // TNF drag
    if (m_draggingTnfId >= 0) {
        const double newFreq = xToMhz(mx);
        const int dy = static_cast<int>(ev->position().y()) - m_tnfDragStartPos.y();
        const double widthScale = std::pow(2.0, static_cast<double>(-dy) / 48.0);
        // Clamped to what the radio can actually produce, not to a fixed 10 Hz.
        // A host-DSP notch has a real floor set by its filter length and it
        // WIDENS a narrower request silently, so letting the drag go below it
        // would draw a notch narrower than the one being heard — the overlay
        // and the audio would disagree, with nothing on screen to say why.
        const int newWidthHz = std::clamp(
            static_cast<int>(std::lround(static_cast<double>(m_dragTnfOrigWidthHz) * widthScale)),
            m_notchMinWidthHz, m_notchMaxWidthHz);
        const bool frequencyChanged = !qFuzzyCompare(newFreq + 1.0, m_dragTnfLastFreq + 1.0);
        const bool widthChanged = newWidthHz != m_dragTnfLastWidthHz;
        // Every preview mutation must dispatch an intent so a confirmed-state
        // binding can restore the accepted marker, including repeated motion.
        if (frequencyChanged || widthChanged) {
            for (auto& t : m_tnfMarkers) {
                if (t.id == m_draggingTnfId) {
                    t.freqMhz = newFreq;
                    t.widthHz = newWidthHz;
                    break;
                }
            }
        }
        if (frequencyChanged) {
            m_dragTnfLastFreq = newFreq;
            emit tnfMoveRequested(m_draggingTnfId, newFreq);
        }
        if (widthChanged) {
            m_dragTnfLastWidthHz = newWidthHz;
            emit tnfWidthRequested(m_draggingTnfId, newWidthHz);
        }
        m_hoveredTnfId = m_draggingTnfId;
        m_tuneGuideVisible = false;
        m_tuneGuideTimer->stop();
        m_cursorPos = ev->position().toPoint();
        updateTnfHoverPopup();
        markFrequencyOverlayDirty("tnfDrag");
        ev->accept();
        return;
    }

    if (m_draggingDivider) {
        // Clamp the divider position: 10%–90% of content area
        float frac = static_cast<float>(y) / contentH;
        m_spectrumFrac = std::clamp(frac, 0.10f, 0.90f);
        // Rebuild waterfall image for new size. Uses the shared helper (which
        // reads the m_spectrumFrac just assigned above) so the row count matches
        // paintEvent's destination rect exactly — truncating
        // contentH * (1 - frac) here instead would reintroduce the 1px
        // mismatch/static band on every divider drag.
        const int wfHeight = waterfallPixelHeight();
        // contentWidth(): rows rasterize at the displayed column count so the
        // blit into wfContentRect / the wf viewport is 1:1 — a full-width image
        // squeezed by DBM_STRIP_W nearest-drops ~36 columns per frame and a
        // narrow carrier on a dropped column vanishes from the waterfall while
        // still visible in the FFT (#3482).
        if (wfHeight > 0 && contentWidth() > 0) {
            QImage newWf(contentWidth(), wfHeight, QImage::Format_RGB32);
            newWf.fill(waterfallFloorRgb());
            QImage newSupplemental(
                contentWidth(), wfHeight, QImage::Format_RGB32);
            newSupplemental.fill(waterfallFloorRgb());
            if (!m_waterfall.isNull()) {
                QImage scaled = m_waterfall.scaled(contentWidth(), wfHeight, Qt::IgnoreAspectRatio, Qt::FastTransformation);
                if (!scaled.isNull())
                    newWf = std::move(scaled);
            }
            if (!m_waterfallSupplemental.isNull()) {
                QImage scaledSupplemental = m_waterfallSupplemental.scaled(
                    contentWidth(), wfHeight,
                    Qt::IgnoreAspectRatio, Qt::FastTransformation);
                if (!scaledSupplemental.isNull()) {
                    newSupplemental = std::move(scaledSupplemental);
                }
            }
            m_waterfall = std::move(newWf);
            m_waterfallSupplemental = std::move(newSupplemental);
            m_wfWriteRow = 0;
            ensureWaterfallHistory();
            if (m_wfHistoryRowCount > 0) {
                rebuildWaterfallViewport();
            } else {
                resetVisibleWaterfallFrequencyFrames(m_centerMhz,
                                                     m_bandwidthMhz);
            }
        }
        positionFpsMeterLabels();
        markOverlayDirty("dividerDrag");
        ev->accept();
        return;
    }

    if (m_draggingDbmRange) {
        const int dragHeight = std::max(1, specH);
        const int dy = m_dbmDragStartY - y;
        const float deltaDb = (static_cast<float>(dy) / dragHeight) * m_dbmDragStartRange;
        m_dynamicRange =
            clampDbmRangeForBottom(m_dbmDragStartBottom,
                                   m_dbmDragStartRange + deltaDb);
        m_refLevel = m_dbmDragStartBottom + m_dynamicRange;
        markDbmScaleDirty("dbmDrag");
        ev->accept();
        return;
    }

    if (m_draggingDssFloor) {
        const int dragHeight = std::max(1, specH);
        const float previewDepth = DbmRangeTransition::floorDepthForDrag(
            m_dssFloorDragStartDepth, m_dbmDragStartY, y, dragHeight);
        // Keep the pointer path continuous and defer the AppSettings write
        // until release; the menu's integer slider still resolves to the
        // nearest dB while the rendered surface follows the exact preview.
        setDssFloorDepthForSource(
            m_kiwiSdrWaterfallActive, previewDepth, false);
        setSpectrumCursor(Qt::SizeVerCursor);
        ev->accept();
        return;
    }

    if (m_draggingDbm) {
        const int dragHeight = std::max(1, specH);
        const int dy = y - m_dbmDragStartY;
        // Convert pixel drag to dB: full FFT height = full dynamic range
        const float deltaDb = (static_cast<float>(dy) / dragHeight) * m_dynamicRange;
        m_refLevel = m_dbmDragStartRef + deltaDb;
        m_refLevel = clampDbmRefForRange(m_refLevel, m_dynamicRange);
        markDbmScaleDirty("dbmDrag");
        ev->accept();
        return;
    }

    if (m_draggingTimeScaleRate) {
        const int wfY = specH + DIVIDER_H + freqScaleH();
        const QRect wfRect(0, wfY, width(), height() - wfY);
        const QRect timeScaleRect = waterfallTimeScaleRect(wfRect);
        const int dragHeight = std::max(1, timeScaleRect.height());
        const int dy = m_timeScaleDragStartY - y;
        const int rangePct = kWaterfallRateMax - kWaterfallRateMin;
        const int deltaPct = static_cast<int>(
            std::round((static_cast<double>(dy) / dragHeight) * rangePct));
        // Screen Y decreases while dragging up. On the time scale, dragging up
        // should slow the waterfall, so reduce the rate percent.
        const int newRatePct = std::clamp(m_timeScaleDragStartRatePercent - deltaPct,
                                          kWaterfallRateMin,
                                          kWaterfallRateMax);
        const int newRate = clampWaterfallRate(newRatePct);

        if (newRate != m_wfLineDuration) {
            emit waterfallLineDurationChangeRequested(newRate);
        }

        setSpectrumCursor(Qt::SizeVerCursor);
        ev->accept();
        return;
    }

    if (m_draggingTimeScale) {
        const int wfY = specH + DIVIDER_H + freqScaleH();
        const QRect wfRect(0, wfY, width(), height() - wfY);
        const QRect timeScaleRect = waterfallTimeScaleRect(wfRect);
        const int dragHeight = std::max(1, timeScaleRect.height());
        const int maxOffset = maxWaterfallHistoryOffsetRows();
        const int dy = m_timeScaleDragStartY - y;  // pull up = scroll back in time
        const int deltaRows = (maxOffset > 0)
            ? static_cast<int>(std::round((static_cast<double>(dy) / dragHeight) * maxOffset))
            : 0;
        const int newOffset = std::clamp(m_timeScaleDragStartOffsetRows + deltaRows, 0, maxOffset);

        if (newOffset != m_wfHistoryOffsetRows) {
            m_wfHistoryOffsetRows = newOffset;
            if (newOffset > 0) {
                stopWaterfallScrollAnimation();
                m_wfLive = false;
            }
            rebuildWaterfallViewport();
            markStaticOverlayDirty("timeScaleDrag");
        }

        setSpectrumCursor(Qt::SizeVerCursor);
        ev->accept();
        return;
    }

    if (m_draggingBandwidth) {
        const QPointF localPosition = mapFromGlobal(ev->globalPosition());
        const int dx = static_cast<int>(std::lround(localPosition.x()))
            - m_bwDragStartX;
        // 4x multiplier: dragging 1/4 of widget width doubles/halves bandwidth
        const double scale = std::pow(2.0, static_cast<double>(-dx) / (width() / 4.0));
        const double newBw = std::clamp(m_bwDragStartBw * scale, m_minBwMhz, m_maxBwMhz);
        const double zoomCenter = std::max(
            centerForAnchoredPanBandwidth(
                m_bwDragAnchorMhz, m_bwDragAnchorFraction, newBw,
                panEdgeCropActive()),
            newBw / 2.0);
        if (panGeometryConfirmationRequired()) {
            scheduleFrequencyRangeSettleUpdate(zoomCenter, newBw);
            requestFrequencyRangeChange(zoomCenter, newBw);
            ev->accept();
            return;
        }
        const bool previewed = updateFrequencyPreview(
            m_centerMhz, m_bandwidthMhz, zoomCenter, newBw);
        if (!previewed) {
            handleWaterfallFrequencyFrameChange(m_centerMhz, m_bandwidthMhz,
                                                zoomCenter, newBw);
        }
        if (!reprojectSpectrum(m_centerMhz, m_bandwidthMhz, zoomCenter, newBw)) {
            m_bins.clear();
            m_smoothed.clear();
            m_resetFftSmoothingOnNextFrame = true;
        }
        m_bandwidthMhz = newBw;
        m_centerMhz = zoomCenter;
        noteTraceGeometryChange();
        resetNoiseFloorBaseline();
        if (previewed) {
            scheduleFrequencyPreviewFrame();
        } else {
            markOverlayDirty("bwDrag");
        }
        // Keep center and bandwidth coupled while dragging. Sending only the
        // bandwidth and waiting to send center on release caused the radio and
        // client waterfall to diverge under trackpad-heavy zoom workflows.
        scheduleFrequencyRangeSettleUpdate(zoomCenter, newBw);
        requestFrequencyRangeChange(zoomCenter, newBw);
        ev->accept();
        return;
    }

    if (m_draggingFilter != FilterEdge::None) {
        auto* ao = const_cast<SliceOverlay*>(activeOverlay());
        if (!ao) { m_draggingFilter = FilterEdge::None; return; }
        const int mx = static_cast<int>(ev->position().x());
        // Compute Hz delta from pixel delta — immune to freq/overlay changes (#764)
        const double hzPerPx = (effectiveBandwidthMhz() * 1.0e6) / contentWidth();
        int hz = m_filterDragStartHz + static_cast<int>(std::round((mx - m_filterDragStartX) * hzPerPx));

        if (m_draggingFilter == FilterEdge::Low) {
            ao->filterLowHz = hz;
        } else {
            ao->filterHighHz = hz;
        }
        scheduleAdaptiveAccessibilityUpdate();
        markFrequencyOverlayDirty("filterDrag");
        emit filterChangeRequested(ao->filterLowHz, ao->filterHighHz);
        ev->accept();
        return;
    }

    if (m_draggingVfo) {
        const int mx = static_cast<int>(ev->position().x());
        m_vfoDragLastX = mx;
        // In the edge zone the velocity timer owns panning (keeps the slice
        // pinned under the cursor); only tune directly when in-window so a
        // normal drag still tunes live.
        if (!updateVfoDragEdgePan(mx)) {
            driveVfoDragTune(mx, "move");
        }
        ev->accept();
        return;
    }

    if (m_draggingPan) {
        // A locked view's range is frozen: the press still counts for
        // click-to-tune, but dragging pans nothing.
        if (m_viewLocked) {
            ev->accept();
            return;
        }
        const int dx = static_cast<int>(ev->position().x()) - m_panDragStartX;
        // Dragging right moves the view right → center shifts left
        const double deltaMhz = -(static_cast<double>(dx) / contentWidth()) * effectiveBandwidthMhz();
        const double newCenter = std::max(m_panDragStartCenter + deltaMhz,
                                          m_bandwidthMhz / 2.0);
        m_panDragPendingCenterMhz = newCenter;
        m_panDragPendingCenterValid = true;
        applyPanDragCenter(newCenter, false);
        schedulePanDragSettleUpdate();
        if (s_starstruckMode && s_starstruckSound
            && s_starstruckSound->isLoaded() && !s_starstruckSound->isPlaying()) {
            s_starstruckSound->play();
        }
        ev->accept();
        return;
    }

    // Update cursor based on hover position
    const int wfY = specH + DIVIDER_H + freqScaleH();

    if (y >= specH && y < specH + DIVIDER_H) {
        setSpectrumCursor(Qt::SplitVCursor);
    } else if (y >= specH + DIVIDER_H && y < wfY) {
        const QRect wfRect(0, wfY, width(), height() - wfY);
        if (waterfallLiveButtonRect(wfRect).contains(ev->position().toPoint())) {
            setSpectrumCursor(Qt::PointingHandCursor);
        } else if (m_viewLocked || m_spanControlFixed) {
            setSpectrumCursor(Qt::CrossCursor);  // the span drag is refused here
        } else {
            setSpectrumCursor(Qt::SizeHorCursor);
        }
    } else if (y >= wfY) {
        const QRect wfRect(0, wfY, width(), height() - wfY);
        const QRect timeScaleRect = waterfallTimeScaleRect(wfRect);
        const QPoint pos = ev->position().toPoint();
        if (timeScaleRect.contains(pos)) {
            setSpectrumCursor(Qt::SizeVerCursor);
        } else {
            setSpectrumCursor(Qt::CrossCursor);
        }
    } else if (y < specH) {
        const QPoint pos(mx, y);
        updateTrackedCursorState(pos, rect().contains(pos));
        const bool hoveringTnf = m_hoveredTnfId >= 0;

        // Check off-screen slice indicator hover
        int oldHover = m_hoveringOffScreenIdx;
        m_hoveringOffScreenIdx = -1;
        for (int oi = 0; oi < m_offScreenRects.size(); ++oi) {
            if (!m_offScreenRects[oi].isNull() && m_offScreenRects[oi].contains(pos)) {
                m_hoveringOffScreenIdx = oi; break;
            }
        }
        if (m_hoveringOffScreenIdx != oldHover) {
            markFrequencyOverlayDirty("offScreenHover");
        }

        if (m_hoveringOffScreenIdx >= 0) {
            setSpectrumCursor(Qt::PointingHandCursor);
        } else {
            const int stripX = width() - DBM_STRIP_W;

            // Hovering over dBm scale strip
            if (mx >= stripX) {
                const int arrowRowTop = dbmArrowRowTop(m_topInset, specH, DBM_ARROW_H);
                if (y >= arrowRowTop && y < arrowRowTop + DBM_ARROW_H)
                    setSpectrumCursor(Qt::PointingHandCursor);
                else
                    setSpectrumCursor(Qt::SizeVerCursor);
                // Surface the Ctrl-drag span-zoom affordance (#2724).
                // Use a plain string literal (not QStringLiteral) so the
                // platform-conditional #ifdef block sits at the preprocessor
                // level rather than inside a macro call — MSVC strictly
                // rejects preprocessor directives inside macro arguments.
                const QRect stripRect(stripX, 0, DBM_STRIP_W, specH);
                const bool is3D = (m_spectrumRenderMode == SpectrumRenderMode::Mode3D);
#ifdef Q_OS_MACOS
                const QString rangeDragTip =
                    "Ctrl-drag or &#8984;-drag &mdash; zoom span (anchor at bottom)<br>";
#else
                const QString rangeDragTip =
                    "Ctrl-drag &mdash; zoom span (anchor at bottom)<br>";
#endif
                const QString tip =
                    QString(is3D
                        ? "<b>3D dBm scale</b><br>"
                          "Drag &mdash; adjust 3D Floor<br>%1"
                          "&#9650; / &#9660; &mdash; &plusmn;10 dB steps"
                        : "<b>dBm scale</b><br>"
                          "Drag &mdash; pan reference level<br>%1"
                          "&#9650; / &#9660; &mdash; &plusmn;10 dB steps")
                    .arg(rangeDragTip);
                QToolTip::showText(ev->globalPosition().toPoint() + QPoint(0, 20),
                                   tip, this, stripRect);
            } else {
                // Check if hovering over a filter edge or inactive slice marker
                bool foundCursor = false;
                if (hoveringTnf) {
                    if (const TnfMarker* tnf = tnfMarkerById(m_hoveredTnfId)) {
                        setSpectrumCursor(Qt::SizeAllCursor);
                        m_hoveredTnfId = tnf->id;
                        foundCursor = true;
                    }
                }
                if (!foundCursor && m_showSpots && m_spotMarkersOnPan) {
                    bool spotHover = false;
                    for (const auto& hr : m_spotClickRects) {
                        if (hr.rect.contains(pos)) {
                            setSpectrumCursor(Qt::PointingHandCursor);
                            foundCursor = true;
                            if (hr.markerIndex >= 0 && hr.markerIndex < m_spotMarkers.size()) {
                                m_hoveredSpotKey = hr.callsign + QChar('@')
                                    + QString::number(qRound(hr.freqMhz * 1000.0));
                                QToolTip::showText(ev->globalPosition().toPoint() + QPoint(0, 20),
                                                   spotMarkerTooltip(m_spotMarkers[hr.markerIndex]),
                                                   this, hr.rect);
                            }
                            spotHover = true;
                            break;
                        }
                    }
                    if (!spotHover)
                        m_hoveredSpotKey.clear();
                    if (!foundCursor) {
                        for (const auto& cluster : m_spotClusters) {
                            if (cluster.rect.contains(pos)) {
                                setSpectrumCursor(Qt::PointingHandCursor);
                                foundCursor = true;
                                break;
                            }
                        }
                    }
                }
                if (!foundCursor) {
                    Qt::CursorShape cursorShape = Qt::ArrowCursor;
                    if (sliceCursorShapeAt(pos, cursorShape)) {
                        setSpectrumCursor(cursorShape);
                        foundCursor = true;
                    }
                }
                // Prop forecast overlay click target
                if (!foundCursor && !m_propClickRect.isNull()
                    && m_propClickRect.contains(QPoint(mx, y))) {
                    setSpectrumCursor(Qt::PointingHandCursor);
                    foundCursor = true;
                }
                if (!foundCursor) {
                    setSpectrumCursor(Qt::CrossCursor);
                }
            }
        }
    } else {
        updateTrackedCursorState(ev->position().toPoint(), false);
    }

    // Band plan spot tooltip on hover
    const int specH2 = static_cast<int>((height() - freqScaleH() - DIVIDER_H) * m_spectrumFrac);
    const int bandBarTop = specH2 - 8;
    if (m_hoveredTnfId >= 0) {
        QToolTip::hideText();
        return;
    }
    if (y >= bandBarTop && y <= specH2) {
        const int mx2 = static_cast<int>(ev->position().x());
        // Check standard band plan spots first (DX Cluster / Memories)
        const auto& spots = m_bandPlanMgr ? m_bandPlanMgr->spots() : QVector<BandPlanManager::Spot>{};
        for (const auto& spot : spots) {
            const int sx = mhzToX(spot.freqMhz);
            if (std::abs(mx2 - sx) <= 5) {
                QToolTip::showText(ev->globalPosition().toPoint() + QPoint(0, 20),
                    QString("%1 MHz — %2")
                        .arg(spot.freqMhz, 0, 'f', 3)
                        .arg(spot.label),
                    this,
                    QRect(sx - 5, bandBarTop, 11, specH2 - bandBarTop));
                return;
            }
        }
        // Fall back to KiwiSDR DX spots if no standard spot matched
        if (m_showKiwiDxSpots && m_bandPlanFontSize > 0 && m_bandPlanMgr) {
            for (const auto& spot : m_bandPlanMgr->kiwiDxSpots()) {
                const int sx = mhzToX(spot.freqMhz);
                if (std::abs(mx2 - sx) <= 5) {
                    QString tip = QString("<b>%1 kHz — %2</b>")
                        .arg(spot.freqMhz * 1000.0, 0, 'f', 2)
                        .arg(spot.name.toHtmlEscaped());
                    if (!spot.mode.isEmpty()) {
                        tip += QString("<br><b>Mode:</b> %1").arg(spot.mode.toHtmlEscaped());
                    }
                    if (spot.loOffsetHz != 0 || spot.hiOffsetHz != 0) {
                        const int bw = std::abs(spot.hiOffsetHz - spot.loOffsetHz);
                        tip += QString("<br><b>Passband:</b> %1 .. %2 Hz (BW: %3 Hz)")
                            .arg(spot.loOffsetHz).arg(spot.hiOffsetHz).arg(bw);
                    }
                    if (!spot.notes.isEmpty()) {
                        QString notesHtml = spot.notes.toHtmlEscaped();
                        notesHtml.replace("\n", "<br>");
                        tip += QString("<br><b>Notes:</b> %1").arg(notesHtml);
                    }
                    QToolTip::showText(ev->globalPosition().toPoint() + QPoint(0, 20),
                        tip, this, QRect(sx - 5, bandBarTop, 11, specH2 - bandBarTop));
                    return;
                }
            }
        }
        // Fall back to the segment's usage note, when the plan carries one.
        // Segments without `usage` keep the previous behaviour (no tooltip). (#4667)
        if (m_bandPlanFontSize > 0 && m_bandPlanMgr) {
            const double cursorMhz = xToMhz(mx2);
            for (const auto& seg : m_bandPlanMgr->segments()) {
                if (seg.usage.isEmpty() || cursorMhz < seg.lowMhz || cursorMhz >= seg.highMhz) {
                    continue;
                }
                const int x1 = mhzToX(seg.lowMhz);
                const int x2 = mhzToX(seg.highMhz);
                const QString tip = QString("<b>%1–%2 MHz — %3</b><br>%4")
                    .arg(seg.lowMhz, 0, 'f', 3)
                    .arg(seg.highMhz, 0, 'f', 3)
                    .arg(seg.label.toHtmlEscaped(), seg.usage.toHtmlEscaped());
                QToolTip::showText(ev->globalPosition().toPoint() + QPoint(0, 20),
                    tip, this, QRect(x1, bandBarTop, std::max(1, x2 - x1), specH2 - bandBarTop));
                return;
            }
        }
        QToolTip::hideText();
    }
}

void SpectrumWidget::mouseReleaseEvent(QMouseEvent* ev)
{
    PerfInputScope perfScope("mouseRelease");
    const auto dragStatePublisher = makeScopeExit([this] { publishPerfDragState(); });
    (void)dragStatePublisher;
    clearVfoCursorOverride();

    if (m_draggingTnfId >= 0) {
        m_draggingTnfId = -1;
        setSpectrumCursor(Qt::CrossCursor);
        ev->accept();
        return;
    }
    if (m_draggingDivider) {
        m_draggingDivider = false;
        m_bgDragSource = {};
        setSpectrumCursor(Qt::CrossCursor);
        auto& s = AppSettings::instance();
        s.setValue(settingsKey("SpectrumSplitRatio"), QString::number(m_spectrumFrac, 'f', 3));
        s.save();
        if (width() >= 100 && spectrumPixelHeight() >= 20) {
            emit dimensionsChanged(width(), spectrumPixelHeight());
        }
        ev->accept();
        return;
    }
    if (m_draggingDssFloor) {
        m_draggingDssFloor = false;
        setDssFloorDepthForSource(
            m_kiwiSdrWaterfallActive, -m_dssFloorOffsetDb, true);
        setSpectrumCursor(Qt::CrossCursor);

        if (!m_kiwiSdrWaterfallActive
            && std::abs((-m_dssFloorOffsetDb) - m_dssFloorDragStartDepth)
                > kDbmReleasePreviewChangeThresholdDb) {
            const DbmRangeTransition::Range oldRange{
                m_refLevel - m_dynamicRange, m_refLevel};
            float requestedMinDbm = peekDssFloorDbm();
            float requestedMaxDbm = requestedMinDbm + dssSpanDb();
            if (clampDbmRange(requestedMinDbm, requestedMaxDbm)) {
                const DbmRangeTransition::Range requestedRange{
                    requestedMinDbm, requestedMaxDbm};
                if (DbmRangeTransition::materiallyDifferent(
                        oldRange, requestedRange,
                        kDbmReleasePreviewChangeThresholdDb)) {
                    beginDbmRangeTransition(
                        oldRange.minDbm, oldRange.maxDbm,
                        requestedRange.minDbm, requestedRange.maxDbm);
                    m_refLevel = requestedRange.maxDbm;
                    m_dynamicRange =
                        requestedRange.maxDbm - requestedRange.minDbm;
                    markDbmScaleDirty("dssFloorRelease");
                    refreshNoiseFloorTarget(true, true);
                    emit dbmRangeDragFinished(
                        requestedRange.minDbm, requestedRange.maxDbm);
                }
            }
        }
        ev->accept();
        return;
    }
    if (m_draggingDbm || m_draggingDbmRange) {
        const float oldMinDbm = m_draggingDbmRange
            ? m_dbmDragStartBottom
            : clampDbmBottom(m_dbmDragStartRef - m_dynamicRange);
        const float oldMaxDbm = m_dbmDragStartRef;
        float pendingMinDbm = m_refLevel - m_dynamicRange;
        float pendingMaxDbm = m_refLevel;
        if (!clampDbmRange(pendingMinDbm, pendingMaxDbm)) {
            m_draggingDbm = false;
            m_draggingDbmRange = false;
            setSpectrumCursor(Qt::CrossCursor);
            ev->accept();
            return;
        }
        const bool flex3dActive =
            m_spectrumRenderMode == SpectrumRenderMode::Mode3D
            && !m_kiwiSdrWaterfallActive;
        const DbmRangeTransition::Range oldRequestRange =
            DbmRangeTransition::manualRequestRange(
                oldMinDbm, oldMaxDbm, flex3dActive,
                peekDssFloorDbm(),
                oldMaxDbm - oldMinDbm);
        const DbmRangeTransition::Range requestRange =
            DbmRangeTransition::manualRequestRange(
                pendingMinDbm, pendingMaxDbm, flex3dActive,
                peekDssFloorDbm(),
                pendingMaxDbm - pendingMinDbm);
        m_refLevel = pendingMaxDbm;
        m_dynamicRange = pendingMaxDbm - pendingMinDbm;
        beginDbmRangeTransition(
            oldRequestRange.minDbm, oldRequestRange.maxDbm,
            requestRange.minDbm, requestRange.maxDbm);
        m_draggingDbm = false;
        m_draggingDbmRange = false;
        setSpectrumCursor(Qt::CrossCursor);
        refreshNoiseFloorTarget(true, true);
        emit dbmRangeDragFinished(requestRange.minDbm, requestRange.maxDbm);
        ev->accept();
        return;
    }
    if (m_draggingTimeScale) {
        m_draggingTimeScale = false;
        setSpectrumCursor(Qt::CrossCursor);
        ev->accept();
        return;
    }
    if (m_draggingTimeScaleRate) {
        m_draggingTimeScaleRate = false;
        setSpectrumCursor(Qt::CrossCursor);
        ev->accept();
        return;
    }
    if (m_draggingBandwidth) {
        endBandwidthDrag();
        ev->accept();
        return;
    }
    if (m_draggingVfo) {
        m_draggingVfo = false;
        m_vfoDragPanEchoHoldUntilMs = QDateTime::currentMSecsSinceEpoch() + 350;
        emit sliceDragActiveChanged(false);
        if (m_vfoDragEdgePanTimer)
            m_vfoDragEdgePanTimer->stop();
        m_vfoDragEdgeHoldTicks = 0;
        setSpectrumCursor(Qt::CrossCursor);
        ev->accept();
        return;
    }
    if (m_draggingFilter != FilterEdge::None) {
        m_draggingFilter = FilterEdge::None;
        setSpectrumCursor(Qt::CrossCursor);
        ev->accept();
        return;
    }
    if (m_draggingPan) {
        endPanDrag();

        // Single-click-to-tune: if the mouse didn't move during the
        // "pan drag", treat it as a click-to-tune instead
        if (m_singleClickTune && ev->button() == Qt::LeftButton && !m_spotClickConsumed) {
            QPoint delta = ev->position().toPoint() - m_clickPressPos;
            if (delta.manhattanLength() <= 4
                && !m_indicatorStripRect.contains(ev->position().toPoint())) {
                const int mx = static_cast<int>(ev->position().x());
                if (mx < width() - DBM_STRIP_W) {
                    double rawMhz = xToMhz(mx);
                    emit frequencyClicked(snapClickTarget(rawMhz));
                }
            }
        }
        m_spotClickConsumed = false;
        ev->accept();
        return;
    }

    // Single-click-to-tune in FFT area (not consumed by pan drag)
    if (m_singleClickTune && ev->button() == Qt::LeftButton && !m_spotClickConsumed) {
        QPoint delta = ev->position().toPoint() - m_clickPressPos;
        if (delta.manhattanLength() <= 4
            && !m_indicatorStripRect.contains(ev->position().toPoint())) {
            const int mx = static_cast<int>(ev->position().x());
            if (mx < width() - DBM_STRIP_W) {
                double rawMhz = xToMhz(mx);
                emit frequencyClicked(snapClickTarget(rawMhz));
                ev->accept();
                m_spotClickConsumed = false;
                return;
            }
        }
    }
    m_spotClickConsumed = false;
}

void SpectrumWidget::showAddSpotDialog(double freqMhz)
{
    // Snap to step size
    if (m_stepHz > 0) {
        const double stepMhz = m_stepHz / 1e6;
        freqMhz = std::round(freqMhz / stepMhz) * stepMhz;
    }
    auto& as = AppSettings::instance();
    const QPointer<SpectrumWidget> self(this);
    ScopedChildWidget<QDialog> dialogOwner(this);
    QDialog& dlg = *dialogOwner.get();
    dlg.setWindowTitle("Add Spot");
    AetherSDR::ThemeManager::instance().applyStyleSheet(&dlg, "QDialog { background: {{color.background.0}}; color: {{color.text.primary}}; }"
                      "QLineEdit { background: {{color.background.0}}; color: {{color.text.primary}}; border: 1px solid {{color.background.2}}; padding: 4px; }"
                      "QDoubleSpinBox { background: {{color.background.0}}; color: {{color.text.primary}}; border: 1px solid {{color.background.2}}; padding: 4px; }"
                      "QDoubleSpinBox::up-button { background: {{color.background.2}}; width: 16px; }"
                      "QDoubleSpinBox::down-button { background: {{color.background.2}}; width: 16px; }"
                      "QComboBox { background: {{color.background.0}}; color: {{color.text.primary}}; border: 1px solid {{color.background.2}}; padding: 4px; }"
                      "QLabel { color: {{color.text.primary}}; }"
                      "QCheckBox { color: {{color.text.primary}}; }");

    auto* layout = new QFormLayout(&dlg);

    auto* freqSpin = new QDoubleSpinBox;
    freqSpin->setRange(0.030, 50000.000);  // 50 GHz cap matches VfoWidget convention
    freqSpin->setDecimals(6);
    freqSpin->setSingleStep(m_stepHz > 0 ? m_stepHz / 1e6 : 0.001);
    freqSpin->setSuffix(" MHz");
    freqSpin->setValue(freqMhz);
    freqSpin->setAlignment(Qt::AlignRight);
    layout->addRow("Frequency (MHz):", freqSpin);

    auto* callEdit = new QLineEdit;
    callEdit->setPlaceholderText("Callsign (required)");
    layout->addRow("Callsign:", callEdit);

    auto* commentEdit = new QLineEdit;
    commentEdit->setPlaceholderText("Optional comment");
    layout->addRow("Comment:", commentEdit);

    auto* lifetimeCombo = new QComboBox;
    lifetimeCombo->addItem("5 minutes", 300);
    lifetimeCombo->addItem("15 minutes", 900);
    lifetimeCombo->addItem("30 minutes", 1800);
    lifetimeCombo->addItem("1 hour", 3600);
    lifetimeCombo->addItem("2 hours", 7200);
    int defaultLifetime = as.value("ManualSpotLifetime", 1800).toInt();
    for (int i = 0; i < lifetimeCombo->count(); ++i) {
        if (lifetimeCombo->itemData(i).toInt() == defaultLifetime) {
            lifetimeCombo->setCurrentIndex(i);
            break;
        }
    }
    layout->addRow("Lifetime:", lifetimeCombo);

    auto* forwardCheck = new QCheckBox("Forward to DX Cluster");
    forwardCheck->setChecked(as.value("SpotForwardToCluster", "False").toString() == "True");
    layout->addRow("", forwardCheck);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    freqSpin->setFocus();
    freqSpin->selectAll();

    const int result = dlg.exec();
    if (!self || !dialogOwner || result != QDialog::Accepted) {
        return;
    }

    const double finalFreqMhz = freqSpin->value();
    const QString callsign = callEdit->text().trimmed().toUpper();
    if (callsign.isEmpty()) return;

    const QString comment = commentEdit->text().trimmed();
    const int lifetimeSec = lifetimeCombo->currentData().toInt();
    const bool forward = forwardCheck->isChecked();

    // Remember preferences
    as.setValue("ManualSpotLifetime", QString::number(lifetimeSec));
    as.setValue("SpotForwardToCluster", forward ? "True" : "False");

    emit spotAddRequested(finalFreqMhz, callsign, comment, lifetimeSec, forward);
}

void SpectrumWidget::mouseDoubleClickEvent(QMouseEvent* ev)
{
    const int chromeH  = freqScaleH() + DIVIDER_H;
    const int contentH = height() - chromeH;
    const int specH = static_cast<int>(contentH * m_spectrumFrac);
    const int wfY = specH + DIVIDER_H + freqScaleH();
    const int y = static_cast<int>(ev->position().y());
    const int mx = static_cast<int>(ev->position().x());
    const int rightStripW = (y >= wfY) ? waterfallStripWidth() : DBM_STRIP_W;

    // The first press may have recentered the pan and removed its indicator
    // before Qt delivers this double-click event. Consume the matching event
    // so its trailing release cannot fall through to click-to-tune.
    if (ev->button() == Qt::LeftButton
        && m_offScreenSliceCenterPressPending) {
        m_offScreenSliceCenterPressPending = false;
        m_spotClickConsumed = true;
        ev->accept();
        return;
    }

    // Consume double-clicks on the dBm and time strips
    if (mx >= width() - rightStripW) {
        ev->accept();
        return;
    }

    // Preserve direct/synthetic double-click support through the same owner
    // path as a normal off-screen indicator press.
    for (int oi = 0; oi < m_offScreenRects.size(); ++oi) {
        if (!m_offScreenRects[oi].isNull() && m_offScreenRects[oi].contains(QPoint(mx, y))) {
            emit offScreenSliceCenterRequested(m_sliceOverlays[oi].sliceId);
            // Suppress the second mouseRelease's single-click-to-tune emit
            // (Qt fires Press → Release → DoubleClick → Release; without this
            // flag the trailing release would re-tune against the new
            // center, landing roughly bandwidth/2 away from the slice). #2237
            m_spotClickConsumed = true;
            ev->accept();
            return;
        }
    }

    // Double-click in FFT or waterfall → tune to clicked frequency
    if (y < specH || y >= wfY) {
        const double displayBw = effectiveBandwidthMhz();
        const double startMhz = m_centerMhz - displayBw / 2.0;
        const double clickX = std::clamp(ev->position().x(), 0.0,
                                         static_cast<double>(contentWidth()));
        double rawMhz = startMhz + (clickX / contentWidth()) * displayBw;

        emit frequencyClicked(snapClickTarget(rawMhz));
        ev->accept();
        return;
    }

    QWidget::mouseDoubleClickEvent(ev);
}

void SpectrumWidget::leaveEvent(QEvent* event)
{
    QWidget::leaveEvent(event);
    clearVfoCursorOverride();
    m_hoveredSpotKey.clear();
    m_lastTooltipRect = {};
    updateTrackedCursorState(QPoint(-1, -1), false);
}

bool SpectrumWidget::presentNeededBesideFft() const
{
    return AetherSDR::presentNeededBesideFft(
        m_lastFftFrameClock.isValid() ? m_lastFftFrameClock.elapsed() : -1,
        m_fftFps);
}

bool SpectrumWidget::deferPresentToFft()
{
    const qint64 remainingMs = AetherSDR::fftLivenessRemainingMs(
        m_lastFftFrameClock.isValid() ? m_lastFftFrameClock.elapsed() : -1,
        m_fftFps);
    if (remainingMs <= 0) {
        return false;
    }
    if (m_fftPresentWake) {
        m_fftPresentWake->start(static_cast<int>(remainingMs));
    }
    return true;
}

void SpectrumWidget::coalescedUpdate()
{
    // Data-driven repaints (FFT frames, waterfall rows) coalesce into one
    // present per slot; interactive paths still call update() directly so
    // input latency is unaffected. No frame is dropped — a trailing update
    // presents whatever arrived inside the slot.
    const int slotMs = kPresentCoalesceMs;
    if (m_renderScheduler) {
        // Delegate to the shared cross-pan scheduler, which coalesces update()
        // across all panes into batched flushes instead of each pane pacing its
        // own present. Note the scheduler shares one present clock across panes,
        // so a pane's first frame after idle can trail another pane's present by
        // up to one slot (bounded, no frame lost). (#4139)
        m_renderScheduler->requestDataFrame(this, slotMs);
        return;
    }
    if (!m_presentCoalesceClock.isValid()) {
        m_presentCoalesceClock.start();
        update();
        return;
    }
    const qint64 sinceMs = m_presentCoalesceClock.elapsed();
    if (sinceMs >= slotMs) {
        m_presentCoalesceClock.restart();
        update();
        return;
    }
    if (!m_presentPending) {
        m_presentPending = true;
        QTimer::singleShot(static_cast<int>(slotMs - sinceMs), this, [this]() {
            m_presentPending = false;
            m_presentCoalesceClock.restart();
            update();
        });
    }
}

const QImage& SpectrumWidget::scaledBackground(const QSize& size)
{
    if (m_bgScaledSize != size) {
        if (m_draggingDivider && !m_bgImageData.isEmpty()) {
            // Every drag step is a new size: decode once, rescale per step.
            if (m_bgDragSource.isNull()) {
                m_bgDragSource = decodeBackgroundImage(m_bgImageData);
            }
            m_bgScaled = m_bgDragSource.isNull() ? QImage{} : coverCrop(m_bgDragSource, size);
        } else {
            m_bgScaled = loadScaledBackgroundImage(m_bgImageData, size);
        }
        m_bgScaledSize = size;
    }
    return m_bgScaled;
}

void SpectrumWidget::setBackgroundImage(const QString& path)
{
    // Clear and Reset saved the old default's path, so it is not an operator's pick.
    const QString resolved = path == QLatin1String(":/bg-default.jpg")
        ? QString::fromLatin1(kDefaultBackground)
        : path;
    m_bgImagePath = resolved;
    m_bgImageData.clear();
    m_bgDragSource = {};
    m_bgScaled = {};
    m_bgScaledSize = {};
    if (!resolved.isEmpty()) {
        // Keep the encoded file so a resize still works after it is deleted or
        // its drive is unmounted.
        QFile file(resolved);
        if (file.open(QIODevice::ReadOnly)) {
            m_bgImageData = file.readAll();
        }
        QBuffer buffer(&m_bgImageData);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer);
        const bool readable = reader.canRead();
        qDebug() << "SpectrumWidget: background image" << resolved
                 << "readable:" << readable
                 << "size:" << reader.size();
        if (!readable) {
            qWarning() << "SpectrumWidget: failed to load background image:" << resolved;
        }
    }
    markBackgroundOverlayDirty("background");
}

void SpectrumWidget::setBackgroundFillColor(const QColor& c)
{
    if (!c.isValid() || c == m_bgFillColor) return;
    m_bgFillColor = c;
    auto& s = AppSettings::instance();
    s.setValue(settingsKey("BackgroundFillColor"), m_bgFillColor.name());
    s.save();
    markBackgroundOverlayDirty("background");
}

bool SpectrumWidget::event(QEvent* ev)
{
    // Re-assert mouse tracking after native window changes (reparenting into
    // QSplitter, window recreation). Without this, QRhiWidget's native Metal
    // surface loses mouse tracking and mouseMoveEvent stops firing.
    if (ev->type() == QEvent::WinIdChange || ev->type() == QEvent::ParentChange) {
        setMouseTracking(true);
    }

    if (ev->type() == QEvent::NativeGesture) {
        auto* ge = static_cast<QNativeGestureEvent*>(ev);
        if (ge->gestureType() == Qt::ZoomNativeGesture) {
            // value > 0 = pinch out (zoom in = narrower BW)
            // value < 0 = pinch in  (zoom out = wider BW)
            const double delta = ge->value();
            if (qFuzzyIsNull(delta)) { return true; }
            // invert: pinch-out (delta > 0) narrows the bandwidth.
            return applyAnchoredZoom(1.0 / (1.0 + delta), ge->globalPosition());
        }
    } else if (ev->type() == QEvent::Gesture) {
        // Touch pinch (grabGesture(Qt::PinchGesture) in the ctor). Delivered on
        // the Maestro panel and any Qt touchscreen; it funnels through the same
        // anchored zoom as the macOS trackpad ZoomNativeGesture above.
        auto* gestureEvent = static_cast<QGestureEvent*>(ev);
        if (auto* pinch = static_cast<QPinchGesture*>(
                gestureEvent->gesture(Qt::PinchGesture))) {
            // Qt can keep sending mouse moves for the first finger after
            // the second finger lands. End that drag before the first zoom
            // so neither its next move nor its release can pan or tune.
            if (pinch->state() == Qt::GestureStarted && m_draggingPan && m_panDragFromTouch) {
                m_spotClickConsumed = true;
                endPanDrag();
                // Qt may consume the mouse release once it recognizes the pinch.
                publishPerfDragState();
            }
            // Qt repeats the last incremental scale on finish/cancel.
            const qreal scale = pinch->scaleFactor();
            if ((pinch->state() == Qt::GestureStarted
                 || pinch->state() == Qt::GestureUpdated)
                && pinch->changeFlags().testFlag(QPinchGesture::ScaleFactorChanged)
                && scale > 0.0 && !qFuzzyCompare(scale, qreal(1.0))) {
#ifdef Q_OS_MACOS
                // Qt's Mac recognizer stores the center in widget coordinates
                // and the current cursor position in the global hot spot.
                const QPointF anchor = pinch->hasHotSpot() ? pinch->hotSpot()
                                                           : mapToGlobal(pinch->centerPoint());
#else
                // Touchscreens report the global midpoint. The hot spot is one finger.
                const QPointF anchor = pinch->centerPoint();
#endif
                applyAnchoredZoom(1.0 / static_cast<double>(scale), anchor);
            }
            gestureEvent->accept(pinch);
            return true;
        }
    }
    return SPECTRUM_BASE_CLASS::event(ev);
}

bool SpectrumWidget::applyAnchoredZoom(double bandwidthFactor,
                                       const QPointF& globalPosition)
{
    // An anchored center is meaningful only if the span can change too.
    if (m_viewLocked || m_spanControlFixed) {
        return true;
    }
    // No-op (and NaN/non-positive) factors are consumed but change nothing.
    if (!(bandwidthFactor > 0.0) || qFuzzyCompare(bandwidthFactor, 1.0)) {
        return true;
    }
    const double newBw = m_bandwidthMhz * bandwidthFactor;
    if (newBw < m_minBwMhz || newBw > m_maxBwMhz) { return true; }  // at limit
    // Anchor: keep the frequency under the cursor/pinch-center at the same pixel.
    const double mouseXFrac = frequencyCanvasFractionAtGlobal(globalPosition);
    // Effective (cropped) bandwidth for the anchor -- see the matching comment
    // at the bandwidth-drag-start anchor. newBw itself stays on the raw bandwidth.
    const double anchorMhz = frequencyAtFraction(
        FrequencyFrame{m_centerMhz, effectiveBandwidthMhz()}, mouseXFrac);
    const double newCenter = std::max(
        centerForAnchoredPanBandwidth(
            anchorMhz, mouseXFrac, newBw, panEdgeCropActive()),
        newBw / 2.0);
    if (panGeometryConfirmationRequired()) {
        scheduleFrequencyRangeSettleUpdate(newCenter, newBw);
        requestFrequencyRangeChange(newCenter, newBw);
        return true;
    }
    const bool previewed = updateFrequencyPreview(
        m_centerMhz, m_bandwidthMhz, newCenter, newBw);
    if (!previewed) {
        handleWaterfallFrequencyFrameChange(m_centerMhz, m_bandwidthMhz,
                                            newCenter, newBw);
    }
    if (!reprojectSpectrum(m_centerMhz, m_bandwidthMhz, newCenter, newBw)) {
        m_bins.clear();
        m_smoothed.clear();
        m_resetFftSmoothingOnNextFrame = true;
    }
    m_bandwidthMhz = newBw;
    m_centerMhz = newCenter;
    noteTraceGeometryChange();
    resetNoiseFloorBaseline();
    if (previewed) {
        scheduleFrequencyPreviewFrame();
    } else {
        markOverlayDirty("anchoredZoom");
    }
    scheduleFrequencyRangeSettleUpdate(newCenter, newBw);
    requestFrequencyRangeChange(newCenter, newBw);
    return true;
}

bool SpectrumWidget::eventFilter(QObject* watched, QEvent* event)
{
    QWidget* widget = qobject_cast<QWidget*>(watched);
    if (!widget || anyDragActive()) {
        return SPECTRUM_BASE_CLASS::eventFilter(watched, event);
    }

    // See the installEventFilter() call sites in the constructor: only the
    // S/B pair, the -/+ span pair and the Lock view button are ever
    // disabled-with-an-explanatory-tooltip, so only these five need the
    // disabled-widget tooltip workaround.
    const bool explainsWhenDisabled = widget == m_viewLockBtn
        || (widget == m_zoomSegBtn || widget == m_zoomBandBtn
            || widget == m_zoomOutBtn || widget == m_zoomInBtn);
    if (explainsWhenDisabled
        && event->type() == QEvent::ToolTip && !widget->isEnabled()
        && !widget->toolTip().isEmpty()) {
        auto* helpEvent = static_cast<QHelpEvent*>(event);
        QToolTip::showText(helpEvent->globalPos(), widget->toolTip(), widget);
        return true;
    }

    // The passband is left out under each flag, so a flag that changes size or
    // visibility needs a frame that redraws it.
    if ((event->type() == QEvent::Resize || event->type() == QEvent::Show
         || event->type() == QEvent::Hide)
        && qobject_cast<VfoWidget*>(widget)) {
        update();
    }

    bool vfoDescendant = false;
    for (QWidget* current = widget; current && current != this;
         current = current->parentWidget()) {
        if (qobject_cast<VfoWidget*>(current)) {
            vfoDescendant = true;
            break;
        }
    }

    if (!vfoDescendant) {
        return SPECTRUM_BASE_CLASS::eventFilter(watched, event);
    }

    QPoint localPos;
    bool hasPosition = false;
    if (event->type() == QEvent::MouseMove) {
        auto* mouseEvent = static_cast<QMouseEvent*>(event);
        localPos = mapFromGlobal(mouseEvent->globalPosition().toPoint());
        hasPosition = true;
    } else if (event->type() == QEvent::Enter) {
        auto* enterEvent = static_cast<QEnterEvent*>(event);
        localPos = mapFromGlobal(enterEvent->globalPosition().toPoint());
        hasPosition = true;
    }

    if (hasPosition) {
        Qt::CursorShape cursorShape = Qt::ArrowCursor;
        if (sliceCursorShapeAt(localPos, cursorShape)) {
            setSpectrumCursor(cursorShape);
            setVfoCursorOverride(cursorShape);
        } else {
            clearVfoCursorOverride();
            setSpectrumCursor(Qt::CrossCursor);
        }
    }

    return SPECTRUM_BASE_CLASS::eventFilter(watched, event);
}

// ─── Starstruck easter egg ────────────────────────────────────────────────────

void SpectrumWidget::ensureStarstruckSoundLoaded()
{
    if (s_starstruckSound) return;
    s_starstruckSound = new QSoundEffect(qApp);
    s_starstruckSound->setSource(QUrl("qrc:/sounds/aetherial.wav"));
    s_starstruckSound->setVolume(0.03f);
    // The WAV is a forward+reverse palindrome, so infinite looping while
    // the drag is held produces a seamless back-and-forth effect.
    s_starstruckSound->setLoopCount(QSoundEffect::Infinite);
}

void SpectrumWidget::toggleStarstruckMode()
{
    s_starstruckMode = !s_starstruckMode;
    if (s_starstruckMode) {
        // Preload so the first drag plays immediately (loading is async).
        ensureStarstruckSoundLoaded();
    } else if (s_starstruckSound) {
        s_starstruckSound->stop();
    }
}

// ─── Wheel ────────────────────────────────────────────────────────────────────

void SpectrumWidget::wheelEvent(QWheelEvent* ev)
{
    PerfInputScope perfScope("wheel");

    // Skip scroll on the divider + freq scale bar.
    const int chromeH  = freqScaleH() + DIVIDER_H;
    const int contentH2 = height() - chromeH;
    const int specH2 = static_cast<int>(contentH2 * m_spectrumFrac);
    const int wfY = specH2 + DIVIDER_H + freqScaleH();
    const int chromeTop = specH2;
    const int chromeBot = specH2 + chromeH;
    if (ev->position().y() >= chromeTop && ev->position().y() < chromeBot) {
        ev->ignore();
        return;
    }
    // Consume wheel events on the dBm / time scale strips
    const int mx = static_cast<int>(ev->position().x());
    const int rightStripW = (ev->position().y() >= wfY) ? waterfallStripWidth() : DBM_STRIP_W;
    if (mx >= width() - rightStripW) {
        ev->accept();
        return;
    }

    if ((ev->modifiers() & Qt::ControlModifier) && m_spanControlFixed) {
        ev->accept();
        return;
    }

    // Handle both trackpad (pixelDelta) and mouse wheel (angleDelta)
    int steps = 0;
    if (!ev->pixelDelta().isNull()) {
        // Trackpad: accumulate pixel delta; 1 step per ~15px
        // Ignore momentum (inertial) scrolling
        if (ev->phase() == Qt::ScrollMomentum) { ev->accept(); return; }
        // Ignore horizontal-dominant swipes
        if (qAbs(ev->pixelDelta().x()) > qAbs(ev->pixelDelta().y())) {
            ev->ignore(); return;
        }
        m_scrollAccum += ev->pixelDelta().y();
        steps = m_scrollAccum / 15;
        m_scrollAccum -= steps * 15;
        // Clamp to ±1: on Linux/libinput regular mice often report pixelDelta
        // (e.g. 120px per notch) which would produce 8 steps and an 8× jump.
        steps = qBound(-1, steps, 1);
        // Debounce: same 50ms window as the angleDelta path below (#2150)
        if (steps != 0) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (now - m_lastWheelMs < 50) {
                steps = 0;
            } else {
                m_lastWheelMs = now;
            }
        }
    } else {
        // Standard mouse wheel: angleDelta is in 1/8° units, one notch = 120.
        // Some desktops (KDE Plasma, Cinnamon) send inflated deltas
        // (e.g. 960 per notch) or multiple rapid events per physical notch.
        // Clamp to ±1 per event AND debounce within 80ms window. (#504, #556)
        m_angleAccum += ev->angleDelta().y();
        steps = m_angleAccum / 120;
        m_angleAccum -= steps * 120;
        steps = qBound(-1, steps, 1);
        if (steps != 0) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (now - m_lastWheelMs < 50) {
                steps = 0;  // debounce: too soon after last step
            } else {
                m_lastWheelMs = now;
            }
        }
    }
    if (steps == 0) { ev->ignore(); return; }

    // Ctrl+wheel → zoom bandwidth anchored on the frequency under the cursor.
    // Mirrors the pinch-to-zoom gesture and the Ctrl-drag convention used on
    // the dBm scale strip (PR #2717) and waterfall time scale (PR #2783).
    if (ev->modifiers() & Qt::ControlModifier) {
        if (m_viewLocked) {
            ev->accept();  // frozen range: no Ctrl+wheel zoom
            return;
        }
        const double factor  = (steps > 0) ? (1.0 / 1.5) : 1.5;
        const double newBw   = std::clamp(m_bandwidthMhz * factor, m_minBwMhz, m_maxBwMhz);
        if (qFuzzyCompare(newBw, m_bandwidthMhz)) { ev->accept(); return; }
        const double mouseXFrac = frequencyCanvasFractionAtGlobal(
            ev->globalPosition());
        // Effective (cropped) bandwidth for the anchor -- see the matching
        // comment at the bandwidth-drag-start anchor above. newBw itself
        // stays on the raw bandwidth.
        const double anchorMhz = frequencyAtFraction(
            FrequencyFrame{m_centerMhz, effectiveBandwidthMhz()}, mouseXFrac);
        const double newCenter = std::max(
            centerForAnchoredPanBandwidth(
                anchorMhz, mouseXFrac, newBw, panEdgeCropActive()),
            newBw / 2.0);
        if (panGeometryConfirmationRequired()) {
            scheduleFrequencyRangeSettleUpdate(newCenter, newBw);
            requestFrequencyRangeChange(newCenter, newBw);
            ev->accept();
            return;
        }
        const bool previewed = updateFrequencyPreview(
            m_centerMhz, m_bandwidthMhz, newCenter, newBw);
        if (!previewed) {
            handleWaterfallFrequencyFrameChange(m_centerMhz, m_bandwidthMhz,
                                                newCenter, newBw);
        }
        if (!reprojectSpectrum(m_centerMhz, m_bandwidthMhz, newCenter, newBw)) {
            m_bins.clear();
            m_smoothed.clear();
            m_resetFftSmoothingOnNextFrame = true;
        }
        m_centerMhz    = newCenter;
        m_bandwidthMhz = newBw;
        noteTraceGeometryChange();
        resetNoiseFloorBaseline();
        if (previewed) {
            scheduleFrequencyPreviewFrame();
        } else {
            markOverlayDirty("wheelZoom");
        }
        scheduleFrequencyRangeSettleUpdate(newCenter, newBw);
        requestFrequencyRangeChange(newCenter, newBw);
        ev->accept();
        return;
    }

    // Reverse-wheel option (#3302) — applied AFTER the Ctrl+wheel zoom branch
    // above so zoom direction stays natural; only frequency tuning is flipped.
    if (reverseMouseWheel()) steps = -steps;

    const auto* ao = activeOverlay();
    const double vfoMhz = ao ? ao->freqMhz : m_centerMhz;
    // Snap the base frequency to the step grid first, then add the delta.
    // This ensures every scroll moves by exactly m_stepHz rather than snapping
    // the destination, which would cause an alignment artifact on the first
    // scroll (e.g. step=500 Hz at .100 MHz → effective 400 Hz jump).
    const double baseMhz = snapToStep(vfoMhz, m_stepHz);
    const double newMhz  = baseMhz + steps * m_stepHz / 1e6;
    emit incrementalTuneRequested(newMhz);
    ev->accept();
}

// ─── Resize ───────────────────────────────────────────────────────────────────

#ifdef AETHER_GPU_SPECTRUM
QSize SpectrumWidget::fullFrameTextureSize() const
{
    QSize devicePx = renderTarget() ? renderTarget()->pixelSize() : QSize();
    if (devicePx.isEmpty()) {
        const qreal dpr = devicePixelRatioF();
        devicePx = QSize(static_cast<int>(std::ceil(width() * dpr)),
                         static_cast<int>(std::ceil(height() * dpr)));
    }
    return evenAlignedRhiSize(devicePx.expandedTo(QSize(64, 64)));
}
#endif

void SpectrumWidget::applySettledResizeBuffers()
{
    QElapsedTimer commitTimer;
    commitTimer.start();
    bool buffersChanged = false;

    // This logical size owns the overlay images, FFT columns, and waterfall
    // until the next settled commit. During a live resize, QRhiWidget owns the
    // automatically sized render target while render() presents the last
    // complete logical frame at the widget's intermediate geometry.
    if (width() > 0 && height() > 0) {
        buffersChanged = m_resizePresentationSize != size();
        m_resizePresentationSize = size();
    }

    // Match the remainder-based split used by painting and GPU presentation,
    // so the stored row count cannot differ from its destination by one pixel.
    const int wfHeight = waterfallPixelHeight();
    const QSize waterfallSize(contentWidth(), wfHeight);
    if (waterfallSize.isEmpty()) {
        if (buffersChanged) {
            m_resizeBufferCommitLastNs = commitTimer.nsecsElapsed();
            m_resizeBufferCommitMaxNs = std::max(
                m_resizeBufferCommitMaxNs, m_resizeBufferCommitLastNs);
            ++m_resizeBufferCommitCount;
            update();
        }
        return;
    }

    const bool waterfallChanged = m_waterfall.size() != waterfallSize;
    if (!waterfallChanged && !buffersChanged) {
        return;
    }

    if (waterfallChanged) {
        QImage newWf(waterfallSize, QImage::Format_RGB32);
        newWf.fill(waterfallFloorRgb());
        QImage newSupplemental(waterfallSize, QImage::Format_RGB32);
        newSupplemental.fill(waterfallFloorRgb());
        if (!m_waterfall.isNull()) {
            QImage scaled = m_waterfall.scaled(
                waterfallSize, Qt::IgnoreAspectRatio, Qt::FastTransformation);
            if (!scaled.isNull()) {
                newWf = std::move(scaled);
            }
        }
        if (!m_waterfallSupplemental.isNull()) {
            QImage scaledSupplemental = m_waterfallSupplemental.scaled(
                waterfallSize,
                Qt::IgnoreAspectRatio, Qt::FastTransformation);
            if (!scaledSupplemental.isNull()) {
                newSupplemental = std::move(scaledSupplemental);
            }
        }
        m_waterfall = std::move(newWf);
        m_waterfallSupplemental = std::move(newSupplemental);
        m_wfWriteRow = 0;
        ensureWaterfallHistory();
        if (m_wfHistoryRowCount > 0) {
            rebuildWaterfallViewport();
        } else {
            resetVisibleWaterfallFrequencyFrames(m_centerMhz,
                                                 m_bandwidthMhz);
#ifdef AETHER_GPU_SPECTRUM
            m_wfTexFullUpload = true;
#endif
        }
    }

    m_resizeBufferCommitLastNs = commitTimer.nsecsElapsed();
    m_resizeBufferCommitMaxNs = std::max(
        m_resizeBufferCommitMaxNs, m_resizeBufferCommitLastNs);
    ++m_resizeBufferCommitCount;
    update();
}

void SpectrumWidget::resizeEvent(QResizeEvent* ev)
{
    SPECTRUM_BASE_CLASS::resizeEvent(ev);
    ++m_resizeEventCount;
    if (m_frequencyPreviewActive) {
        commitFrequencyPreview();
    }

    // Keep every size-dependent buffer at the last completed size while the
    // window is moving. QRhiWidget resizes its automatic render target while
    // render() presents new FFT and waterfall data from the last complete
    // logical frame. Overlays, FFT columns, waterfall, and its 24,000-row
    // compact history still coalesce to one commit.
    if (m_waterfall.isNull()) {
        applySettledResizeBuffers();
    } else if (m_resizeBufferSettleTimer) {
        m_resizeBufferSettleTimer->start();
    }

    // Re-assert mouse tracking — on macOS with WA_NativeWindow, reparenting
    // into a QSplitter can reset native window properties.
    setMouseTracking(true);

    // Position GPU renderer to cover FFT + waterfall area


    positionZoomButtons();
    positionFpsMeterLabels();
    positionPanadapterMessageOverlay();

    // Notify MainWindow so it can re-push xpixels/ypixels to the radio (#1511)
    if (width() >= 100 && spectrumPixelHeight() >= 20) {
        emit dimensionsChanged(width(), spectrumPixelHeight());
    }
}

void SpectrumWidget::positionZoomButtons()
{
    constexpr int pad = 4;
    constexpr int sz = 22;
    const int botY = height() - pad;

    // Row 1 (bottom): − | + (bandwidth zoom)
    m_zoomOutBtn->move(pad, botY - sz);
    m_zoomInBtn->move(pad + sz + 2, botY - sz);
    if (m_viewLockBtn) {
        m_viewLockBtn->move(pad + 2 * (sz + 2), botY - sz);
    }
    // Row 0 (above): S | B (segment/band zoom)
    m_zoomSegBtn->move(pad, botY - sz - sz - 2);
    m_zoomBandBtn->move(pad + sz + 2, botY - sz - sz - 2);
    if (m_kiwiSdrDisplaySourceBtn) {
        const int sourceY = botY - (sz * 2)
            - m_kiwiSdrDisplaySourceBtn->height() - 4;
        m_kiwiSdrDisplaySourceBtn->move(pad, sourceY);
    }
}

void SpectrumWidget::positionPanadapterMessageOverlay()
{
    if (!m_panadapterMessageOverlay) {
        return;
    }

    const QRect contentRect(0, 0, qMax(0, width() - DBM_STRIP_W), height());
    m_panadapterMessageOverlay->setGeometry(contentRect);
    raisePanadapterMessageOverlay();
}

void SpectrumWidget::raisePanadapterMessageOverlay()
{
    if (m_panadapterMessageOverlay && m_panadapterMessageOverlay->hasMessages()) {
        m_panadapterMessageOverlay->raise();
    }
}

// ─── Colour map ───────────────────────────────────────────────────────────────

QRgb SpectrumWidget::dbmToRgb(float dbm) const
{
    return waterfallLevelToRgb(dbmToWaterfallLevel(dbm));
}

float SpectrumWidget::dbmToWaterfallLevel(float dbm) const
{
    const WaterfallLevelMap::Window window = WaterfallLevelMap::fftDbmWindow(
        m_wfMinDbm, m_wfBlackLevel, m_wfColorGain);
    return qBound(0.0f, (dbm - window.low) / window.range, 1.0f);
}

QRgb SpectrumWidget::dssStrengthToRgb(float s) const
{
    // gamma in [0.25 .. 4]: gain=100 -> 0.25 (colour lifted to the noise floor),
    // gain=50 -> 1.0 (linear), gain=0 -> 4 (colour only on the strongest peaks).
    const float gamma = std::pow(4.0f, (50.0f - m_dssGain) / 50.0f);
    int n = 0;
    const auto* stops = wfSchemeStops(m_wfColorScheme, n);
    return interpolateGradient(std::pow(std::clamp(s, 0.0f, 1.0f), gamma),
                               stops, n);
}

quint64 SpectrumWidget::dssPaletteToken() const
{
    // Fold the inputs that define the 3DSS surface colour so the cached image
    // recolours when any change. The surface now maps strength through the
    // scheme + "3D Gain" (dssStrengthToRgb); the waterfall gain/black/min are
    // kept here too since they still affect the 2D/waterfall colour path.
    quint64 t = static_cast<quint64>(m_wfColorScheme);
    t = t * 131 + static_cast<quint64>(m_dssGain);
    t = t * 131 + static_cast<quint64>(m_wfColorGain);
    t = t * 131 + static_cast<quint64>(m_wfBlackLevel);
    t = t * 131 + static_cast<quint64>(qRound(m_wfMinDbm));
    return t;
}

float SpectrumWidget::dssFloorDbm()
{
    // 3D uses the FFT trace floor, not the waterfall colour aperture. Some
    // KiwiSDRs publish a manual display range whose floor is well above the
    // actual trace floor; using that colour floor collapses the 3D ridge to the
    // baseline. The Kiwi trace floor is stabilized by stabilizeKiwiSdrFftTrace().
    // Flex FFT floor estimates vary slightly frame-to-frame, so Flex follows a
    // smoothed anchor instead of re-anchoring the surface to every raw frame.
    float floor;
    if (m_kiwiSdrWaterfallActive) {
        if (m_kiwiSdrFftTraceFloorValid && m_kiwiSdrFftTraceFloorDbm > -500.0f) {
            floor = m_kiwiSdrFftTraceFloorDbm;
        } else if (!m_kiwiSdrFftTrace.isEmpty()) {
            const float frameFloor = estimateKiwiSdrTraceFloorDbm(m_kiwiSdrFftTrace);
            floor = frameFloor > -500.0f
                ? frameFloor
                : (m_kiwiSdrDisplayRangeValid
                    ? m_kiwiSdrDisplayFloorDbm
                    : m_refLevel - m_dynamicRange);
        } else {
            floor = m_kiwiSdrDisplayRangeValid
                ? m_kiwiSdrDisplayFloorDbm
                : m_refLevel - m_dynamicRange;
        }
    } else {
        auto updateAnchor = [this](float targetFloor) {
            if (!std::isfinite(targetFloor) || targetFloor <= -500.0f) {
                return;
            }
            if (!m_dssFloorAnchorValid || m_dssFloorAnchorDbm <= -500.0f
                || std::abs(targetFloor - m_dssFloorAnchorDbm) > 18.0f) {
                m_dssFloorAnchorDbm = targetFloor;
                m_dssFloorAnchorValid = true;
                return;
            }
            constexpr float kAnchorAlpha = 0.04f;
            m_dssFloorAnchorDbm =
                (1.0f - kAnchorAlpha) * m_dssFloorAnchorDbm
                + kAnchorAlpha * targetFloor;
        };

        if (m_noiseFloorEnable && m_noiseFloorBaselineValid) {
            updateAnchor(m_noiseFloorBaselineDbm);
        } else if (m_measuredNoiseFloorDbm > -500.0f) {
            updateAnchor(m_measuredNoiseFloorDbm);
        } else if (m_noiseFloorBaselineValid) {
            updateAnchor(m_noiseFloorBaselineDbm);
        }

        if (!m_dssFloorAnchorValid) {
            const QVector<float>& bins = noiseFloorAutoLevelBins();
            if (!bins.isEmpty()) {
                const float frameFloor = estimateNoiseFloorDbm(bins);
                if (frameFloor > -500.0f) {
                    m_dssFloorAnchorDbm = frameFloor;
                    m_dssFloorAnchorValid = true;
                }
            }
            if (!m_dssFloorAnchorValid && m_noiseFloorBaselineValid) {
                m_dssFloorAnchorDbm = m_noiseFloorBaselineDbm;
                m_dssFloorAnchorValid = true;
            }
            if (!m_dssFloorAnchorValid && m_measuredNoiseFloorDbm > -500.0f) {
                m_dssFloorAnchorDbm = m_measuredNoiseFloorDbm;
                m_dssFloorAnchorValid = true;
            }
        }
        floor = m_dssFloorAnchorValid
            ? m_dssFloorAnchorDbm
            : m_refLevel - m_dynamicRange;
    }
    if (m_kiwiSdrWaterfallActive) {
        floor = kiwiDssPresentationFloorDbm(floor);
    }
    return std::round(floor * 2.0f) / 2.0f + m_dssFloorOffsetDb;
}

float SpectrumWidget::peekDssFloorDbm() const
{
    float floor;
    if (m_kiwiSdrWaterfallActive) {
        if (m_kiwiSdrFftTraceFloorValid
            && m_kiwiSdrFftTraceFloorDbm > -500.0f) {
            floor = m_kiwiSdrFftTraceFloorDbm;
        } else if (!m_kiwiSdrFftTrace.isEmpty()) {
            const float frameFloor =
                estimateKiwiSdrTraceFloorDbm(m_kiwiSdrFftTrace);
            floor = frameFloor > -500.0f
                ? frameFloor
                : (m_kiwiSdrDisplayRangeValid
                    ? m_kiwiSdrDisplayFloorDbm
                    : m_refLevel - m_dynamicRange);
        } else {
            floor = m_kiwiSdrDisplayRangeValid
                ? m_kiwiSdrDisplayFloorDbm
                : m_refLevel - m_dynamicRange;
        }
    } else {
        if (m_dssFloorAnchorValid && m_dssFloorAnchorDbm > -500.0f) {
            floor = m_dssFloorAnchorDbm;
        } else if (m_noiseFloorEnable && m_noiseFloorBaselineValid
                   && m_noiseFloorBaselineDbm > -500.0f) {
            floor = m_noiseFloorBaselineDbm;
        } else if (m_measuredNoiseFloorDbm > -500.0f) {
            floor = m_measuredNoiseFloorDbm;
        } else if (m_noiseFloorBaselineValid
                   && m_noiseFloorBaselineDbm > -500.0f) {
            floor = m_noiseFloorBaselineDbm;
        } else {
            floor = m_refLevel - m_dynamicRange;
            const QVector<float>& bins = noiseFloorAutoLevelBins();
            if (!bins.isEmpty()) {
                const float frameFloor = estimateNoiseFloorDbm(bins);
                if (frameFloor > -500.0f) {
                    floor = frameFloor;
                }
            }
        }
    }
    if (m_kiwiSdrWaterfallActive) {
        floor = kiwiDssPresentationFloorDbm(floor);
    }
    return std::round(floor * 2.0f) / 2.0f + m_dssFloorOffsetDb;
}

float SpectrumWidget::kiwiDssPresentationFloorDbm(
    float fallbackFloorDbm) const
{
    const auto anchor =
        m_kiwiDssFloorAnchorsByProfile.constFind(m_kiwiSdrWaterfallProfileId);
    if (anchor == m_kiwiDssFloorAnchorsByProfile.constEnd()) {
        return fallbackFloorDbm;
    }
    return stablePresentationValue(anchor.value(), fallbackFloorDbm);
}

float SpectrumWidget::dssSpanDb() const
{
    // The dB-per-height scale follows the normal panadapter dBm range, not the
    // 3D Floor depth. The floor control shifts the surface reference; Ctrl-drag
    // on the dBm strip remains the gesture that changes the scale/span. Keep the
    // normal 10 dB lower bound so arrows and drags remain responsive at narrow
    // ranges; the radio-range handoff keeps FFT bins correctly encoded there.
    return DbmRangeTransition::displaySpanDb(m_dynamicRange);
}

const QImage& SpectrumWidget::buildDssImage(const QSize& px,
                                            int scaleStripPx,
                                            float floorDbm)
{
    const float rangeDb  = std::round(dssSpanDb() * 2.0f) / 2.0f;

    // Same mapping as the GPU mesh: a stable colour aperture independent of the
    // Ref-level height span, gamma-shaped by "3D Gain".
    const float colorRangeDb =
        std::min(rangeDb, DssRenderer::kColorSpanDb);
    auto palette = [this, floorDbm, colorRangeDb](float dbm) {
        const float r = (colorRangeDb > 0.0f) ? colorRangeDb : 1.0f;
        return dssStrengthToRgb((dbm - floorDbm) / r);
    };
    applyDssStyle(m_dss);
    m_dss.setDepthSpan(DssRenderer::depthSpanForTilt(m_dssTiltPct));
    return m_dss.image(px, scaleStripPx, floorDbm, rangeDb, m_dssZCurve,
                       palette, dssPaletteToken(), m_bgFillColor);
}

void SpectrumWidget::pushDssRowForWaterfallStream(bool kiwiStream,
                                                  const QVector<float>& binsDbm,
                                                  double frameCenterMhz,
                                                  double frameBandwidthMhz,
                                                  bool updateLiveSurface)
{
    if (m_spectrumRenderMode != SpectrumRenderMode::Mode3D) {
        return;
    }
    if (!kiwiStream && flexDssFftScaleSettling()) {
        return;
    }

    if (m_kiwiSdrWaterfallActive == kiwiStream) {
        appendDssWaterfallRow(binsDbm, frameCenterMhz, frameBandwidthMhz,
                              updateLiveSurface);
        return;
    }

    DssRenderer& dss = kiwiStream
        ? *activeKiwiWaterfallState().dss
        : *m_nativeWaterfallState.dss;
    const bool live = kiwiStream
        ? activeKiwiWaterfallState().live
        : m_nativeWaterfallState.live;
    QVector<float> repairedBins;
    const QVector<float>& dssBins = dcRepairedDssBins(
        repairedBins, binsDbm, !kiwiStream,
        frameCenterMhz, frameBandwidthMhz, m_centerMhz, m_bandwidthMhz);
    const FrequencyFrame requestedFrame{frameCenterMhz, frameBandwidthMhz};
    const FrequencyFrame previewBase{
        m_frequencyPreviewBaseCenterMhz,
        m_frequencyPreviewBaseBandwidthMhz,
    };
    const FrequencyFrame previewTarget{
        m_frequencyPreviewTargetCenterMhz,
        m_frequencyPreviewTargetBandwidthMhz,
    };
    const FrequencyFrame stampFrame = resolvedUntaggedDssFrame(
        requestedFrame,
        FrequencyFrame{m_centerMhz, m_bandwidthMhz},
        previewBase,
        dssUntaggedRowUsesPreviewBase(
            previewBase, previewTarget, false));
    if (live && updateLiveSurface) {
        pushDssLiveRow(
            dss, dssBins, true,
            stampFrame.centerMhz, stampFrame.bandwidthMhz);
    }
    const float fallbackDbm = kiwiStream
        ? kKiwiSdrWaterfallMinDbm
        : m_refLevel - m_dynamicRange;
    retainDssHistoryRow(dss, dssBins,
                        stampFrame.centerMhz, stampFrame.bandwidthMhz,
                        fallbackDbm);
}

void SpectrumWidget::applyDssStyle(DssRenderer& dss) const
{
    int columns = DssRenderer::kCols;
    int visibleRows = DssRenderer::kVisibleRows;
#ifdef AETHER_GPU_SPECTRUM
    // The software fallback keeps the smaller counts: it paints every column
    // of every row.
    if (m_dssMeshReady || !m_dssMeshInitAttempted) {
        visibleRows = DssRenderer::visibleRowsForHistory(m_dssHistoryPct);
        if (m_dssSmoothSurface) {
            columns = DssRenderer::kDetailCols;
        }
    }
#endif
    dss.setSmoothSurface(m_dssSmoothSurface);
    dss.setColumns(columns);
    dss.setVisibleRows(visibleRows);
}

void SpectrumWidget::refreshDssSurfaceStyle()
{
    const ThemeManager& theme = ThemeManager::instance();
    m_dssSmoothSurface = theme.value(this, QStringLiteral("style.chrome"))
        == QLatin1String("2027");
    applyDssStyle(m_dss);
    m_dssSheenColor = theme.color(
        this, QStringLiteral("color.vfoFlag.lightHot"));
    // Softened and exact rows share the height texture, so a style change has
    // to send every row again.
    resetDssUploadState();
}

void SpectrumWidget::resetDssUploadState()
{
    m_dss.invalidate();
#ifdef AETHER_GPU_SPECTRUM
    m_dssTexNeedsUpload = true;
    m_dssLastUploadedGen = ~0ull;
    m_dssMeshHeadUploaded = -1;
    m_dssMeshRowGenUploaded = ~0ull;
#endif
}

QRgb SpectrumWidget::kiwiSdrLevelToRgb(float level) const
{
    return waterfallLevelToRgb(kiwiSdrWaterfallLevel(level));
}

WaterfallLevelMap::Window SpectrumWidget::kiwiSdrWaterfallRange() const
{
    // Kiwi direct W/F bytes are decoded to the server's wrapped negative dB
    // scale; color aperture is still Kiwi-only and independent of Flex.
    const KiwiSdrProtocol::WaterfallDisplayRange defaultRange =
        KiwiSdrProtocol::defaultWaterfallDisplayRange(
            0,
            0,
            0);
    const float floorDbm = m_kiwiSdrDisplayRangeValid
        ? m_kiwiSdrDisplayFloorDbm
        : defaultRange.minDbm;
    const float ceilDbm = m_kiwiSdrDisplayRangeValid
        ? m_kiwiSdrDisplayCeilDbm
        : defaultRange.maxDbm;
    return {floorDbm, qMax(floorDbm + 1.0f, ceilDbm) - floorDbm};
}

float SpectrumWidget::kiwiSdrWaterfallLevel(float level) const
{
    const WaterfallLevelMap::Window range = kiwiSdrWaterfallRange();
    return KiwiSdrProtocol::waterfallColorIndex(
        level, range.low, range.low + range.range);
}

// Map native waterfall tile intensity to RGB.
// Intensity is int16(raw)/128.0f — observed range ~96-120 on HF.
// m_wfBlackLevel and m_wfColorGain control the mapping independently from FFT.
QRgb SpectrumWidget::intensityToRgb(float intensity) const
{
    return waterfallLevelToRgb(intensityToWaterfallLevel(intensity, m_radioAutoBlackRaw));
}

float SpectrumWidget::intensityToWaterfallLevel(float intensity, float radioBlackRaw) const
{
    // The law is WaterfallLevelMap::level, so a test can reach it; this only
    // gathers state. With absolute bins the row is the pan frame, dBFS under
    // a dBm label, so the manual black point is a threshold on that axis.
    WaterfallLevelMap::Params params;
    params.autoBlack = m_wfAutoBlack;
    params.radioSideAutoBlack = effectiveWfAutoBlackRadioSide();
    params.radioAutoBlackRaw = radioBlackRaw;
    params.autoBlackThresh = m_autoBlackThresh;
    params.autoBlackOffset = m_wfAutoBlackOffset;
    params.blackLevel = m_wfBlackLevel;
    params.colorGain = m_wfColorGain;
    params.rowsAreAbsoluteDb = m_panBinsAbsolute;
    return WaterfallLevelMap::level(intensity, params);
}

QRgb SpectrumWidget::waterfallLevelToRgb(float level) const
{
    int n = 0;
    const auto* stops = wfSchemeStops(m_wfColorScheme, n);
    return interpolateGradient(std::clamp(level, 0.0f, 1.0f), stops, n);
}

// The colour a cleared / not-yet-painted waterfall pixel takes.  Every preset
// through Purple is #000000 at t=0, so this is a no-op for them; Glacier is the
// first palette with a non-black floor, and clearing to Qt::black there leaves
// a pure-black band against the #05183c noise floor (worst on the
// recolorWaterfallViewport() path, which setWfColorScheme() calls directly —
// picking Glacier would otherwise repaint black everywhere retained history
// doesn't cover).
QRgb SpectrumWidget::waterfallFloorRgb() const
{
    return waterfallLevelToRgb(0.0f);
}

quint8 SpectrumWidget::encodeWaterfallLevel(float level)
{
    return static_cast<quint8>(std::lround(
        std::clamp(level, 0.0f, 1.0f) * 255.0f));
}

std::array<QRgb, 256> SpectrumWidget::waterfallHistoryColorLut() const
{
    std::array<QRgb, 256> lut{};
    for (int level = 0; level < static_cast<int>(lut.size()); ++level) {
        lut[static_cast<size_t>(level)] = waterfallLevelToRgb(
            static_cast<float>(level) / 255.0f);
    }
    return lut;
}

// ─── Waterfall update ─────────────────────────────────────────────────────────

void SpectrumWidget::pushWaterfallRow(const QVector<float>& bins, int destWidth,
                                      double tileLowMhz, double tileHighMhz)
{
    // Callers own cadence: TX and RX stale-native fallback pace FFT-derived
    // rows from the requested waterfall interval before appending here.
    // Time-axis labelling uses the source-specific presentation cadence: Flex
    // keeps its line_duration calibration, while Kiwi follows observed rows.

    if (m_waterfall.isNull() || destWidth <= 0) return;

    const int h = m_waterfall.height();
    if (h <= 1) return;

    if (bins.isEmpty()) return;

    Q_UNUSED(tileLowMhz);
    Q_UNUSED(tileHighMhz);

    bool useTxFilterMask = false;
    double txMaskLowMhz = 0.0;
    double txMaskHighMhz = 0.0;
    if (m_transmitting && txWaterfallAffectsThisPan())
        useTxFilterMask = txWaterfallMaskRange(txMaskLowMhz, txMaskHighMhz);

    // Crop to the central (1 - 2*kEdgeTaperFraction) fraction of bins first
    // -- same principle as the trace's croppedBinsForDisplay() call, so the
    // interpolation below stretches just the cropped range across destWidth.
    const QVector<float> croppedBins = croppedBinsForDisplay(bins);
    const int srcSize = croppedBins.size();
    // One frame for this whole row: on-screen, narrowed by the crop. `bins`
    // is m_bins, which reprojectSpectrum()/updateSpectrum() keep resampled to
    // the CURRENT on-screen m_centerMhz/m_bandwidthMhz, not the last-confirmed
    // span, so the pixels below are laid out in that frame. The TX mask and
    // the history/DSS stamps must use the same one, or during a zoom's
    // divergence window the mask blanks the wrong columns and the stamp
    // labels the row with a span it was not drawn in. effectiveBandwidthMhz()
    // is m_bandwidthMhz less the cropped margin -- exactly the span the
    // cropped bins cover.
    const double effectiveBw = effectiveBandwidthMhz();
    const double panStartMhz = m_centerMhz - effectiveBw / 2.0;

    const std::array<QRgb, 256> colorLut = waterfallHistoryColorLut();
    // One is filled: levels with scrollback on, values with it off.
    const bool valueRows = !m_wfScrollback.enabled;
    QVector<quint8> levels(valueRows ? 0 : destWidth, 0);
    QVector<quint16> values(valueRows ? destWidth : 0, WaterfallValue::kNoData);
    QVector<QRgb> scanline(destWidth, qRgb(0, 0, 0));
    for (int x = 0; x < destWidth; ++x) {
        if (useTxFilterMask) {
            const double freqMhz = panStartMhz
                + (static_cast<double>(x) / static_cast<double>(destWidth))
                    * effectiveBw;
            if (freqMhz < txMaskLowMhz || freqMhz > txMaskHighMhz) {
                // Outside the TX passband reads as "no signal here", so it
                // takes the palette floor like every other cleared pixel --
                // not a hard-black notch beside a non-black floor (#5670).
                scanline[x] = colorLut[0];
                continue;
            }
        }

        float dbm = m_wfMinDbm;
        if (srcSize == 1) {
            dbm = std::max(croppedBins[0], kMinDisplayDbm);
        } else if (srcSize > 1) {
            const float binF = (destWidth > 1)
                ? static_cast<float>(x) * static_cast<float>(srcSize - 1)
                      / static_cast<float>(destWidth - 1)
                : 0.0f;
            const int binIdx = std::clamp(static_cast<int>(binF), 0, srcSize - 1);
            const int nextIdx = std::min(binIdx + 1, srcSize - 1);
            const float frac = binF - static_cast<float>(binIdx);
            const float b0 = std::max(croppedBins[binIdx], kMinDisplayDbm);
            const float b1 = std::max(croppedBins[nextIdx], kMinDisplayDbm);
            dbm = b0 + frac * (b1 - b0);
        }
        if (valueRows) {
            values[x] = WaterfallValue::encode(dbm);
        } else {
            levels[x] = encodeWaterfallLevel(dbmToWaterfallLevel(dbm));
            scanline[x] = colorLut[levels[x]];
        }
    }
    WaterfallValue::RowSamples valueRow;
    if (valueRows) {
        valueRow = {values.constData(), nullptr,
                    {WaterfallValue::RowKind::FftDbm, false, m_wfMinDbm, 0.0f}};
        WaterfallValue::colorizeRow(scanline.data(), values.constData(),
                                    destWidth,
                                    waterfallValueWindow(valueRow.scale),
                                    waterfallValuePalette());
    }
    const quint8* levelRow = valueRows ? nullptr : levels.constData();

    const std::optional<FrequencyFrame> croppedFrame = edgeCroppedWaterfallFrame(
        FrequencyFrame{m_centerMhz, m_bandwidthMhz}, panEdgeCropActive());
    if (croppedFrame) {
        // The retained pixels, live pixels and DSS bins all cover this span.
        appendHistoryRow(levelRow, QDateTime::currentMSecsSinceEpoch(),
                         croppedFrame->centerMhz, croppedFrame->bandwidthMhz,
                         nullptr, -1.0, -1.0, valueRow);
        appendDssWaterfallRow(croppedBins,
                             croppedFrame->centerMhz, croppedFrame->bandwidthMhz);
    } else {
        // Preserve the pre-crop fallback behavior for every other capability
        // profile, including DSS's untagged preview-base selection.
        appendHistoryRow(levelRow, QDateTime::currentMSecsSinceEpoch(),
                         -1.0, -1.0, nullptr, -1.0, -1.0, valueRow);
        appendDssWaterfallRow(bins);
    }
    if (m_wfLive) {
        if (croppedFrame) {
            appendVisibleRow(scanline.constData(),
                             croppedFrame->centerMhz, croppedFrame->bandwidthMhz,
                             true, nullptr, -1.0, -1.0, valueRow);
        } else {
            appendVisibleRow(scanline.constData(), -1.0, -1.0,
                             true, nullptr, -1.0, -1.0, valueRow);
        }
    } else {
        rebuildWaterfallViewport();
    }
    recordWaterfallFrame();
    if (PerfTelemetry::instance().enabled())
        PerfTelemetry::instance().recordWaterfallFallbackRows(1);
}

void SpectrumWidget::pushKiwiSdrWaterfallRow(const QVector<float>& bins,
                                             int destWidth,
                                             double rowCenterMhz,
                                             double rowBandwidthMhz)
{
    if (m_waterfall.isNull() || destWidth <= 0 || bins.isEmpty()) {
        return;
    }

    const int h = m_waterfall.height();
    if (h <= 1) {
        return;
    }

    const int srcSize = bins.size();
    if (rowCenterMhz <= 0.0 || rowBandwidthMhz <= 0.0) {
        rowCenterMhz = m_centerMhz;
        rowBandwidthMhz = m_bandwidthMhz;
    }

    const std::array<QRgb, 256> colorLut = waterfallHistoryColorLut();
    // One is filled: levels with scrollback on, values with it off.
    const bool valueRows = !m_wfScrollback.enabled;
    QVector<quint8> levels(valueRows ? 0 : destWidth, 0);
    QVector<quint16> values(valueRows ? destWidth : 0, WaterfallValue::kNoData);
    for (int x = 0; x < destWidth; ++x) {
        const double srcLeft = static_cast<double>(x)
            * static_cast<double>(srcSize) / static_cast<double>(destWidth);
        const double srcRight = static_cast<double>(x + 1)
            * static_cast<double>(srcSize) / static_cast<double>(destWidth);
        const double srcCenter = (static_cast<double>(x) + 0.5)
            * static_cast<double>(srcSize) / static_cast<double>(destWidth) - 0.5;
        const float level = peakPreservedBinSample(
            bins, srcLeft, srcRight, srcCenter, kKiwiSdrWaterfallMinDbm);
        if (valueRows) {
            values[x] = WaterfallValue::encode(level);
        } else {
            levels[x] = encodeWaterfallLevel(kiwiSdrWaterfallLevel(level));
        }
    }
    WaterfallValue::RowSamples valueRow;
    if (valueRows) {
        const WaterfallLevelMap::Window range = kiwiSdrWaterfallRange();
        valueRow = {values.constData(), nullptr,
                    {WaterfallValue::RowKind::Kiwi, true, range.low,
                     range.low + range.range}};
    }

    const qint64 rowTimestampMs = QDateTime::currentMSecsSinceEpoch();
    observeKiwiSdrWaterfallCadence(rowTimestampMs);
    appendHistoryRow(valueRows ? nullptr : levels.constData(), rowTimestampMs,
                     rowCenterMhz, rowBandwidthMhz,
                     nullptr, -1.0, -1.0, valueRow);
    if (m_wfLive) {
        QVector<QRgb> visibleLine(destWidth, qRgb(0, 0, 0));
        if (valueRows) {
            QVector<quint16> visibleValues(destWidth, WaterfallValue::kNoData);
            remapHistoryRowInto(visibleValues.data(), values.constData(),
                                destWidth, std::identity{},
                                rowCenterMhz, rowBandwidthMhz,
                                m_centerMhz, m_bandwidthMhz,
                                true);
            WaterfallValue::colorizeRow(visibleLine.data(),
                                        visibleValues.constData(), destWidth,
                                        waterfallValueWindow(valueRow.scale),
                                        waterfallValuePalette());
            appendVisibleRow(visibleLine.constData(), -1.0, -1.0, true, nullptr,
                             -1.0, -1.0,
                             {visibleValues.constData(), nullptr, valueRow.scale});
        } else {
            remapHistoryRowInto(visibleLine.data(), levels.constData(), destWidth,
                                [&colorLut](quint8 level) {
                                    return colorLut[level];
                                },
                                rowCenterMhz, rowBandwidthMhz,
                                m_centerMhz, m_bandwidthMhz,
                                true);
            appendVisibleRow(visibleLine.constData());
        }
    } else {
        rebuildWaterfallViewport();
    }
    recordKiwiSdrWaterfallFrame();
    if (PerfTelemetry::instance().enabled()) {
        PerfTelemetry::instance().recordWaterfallFallbackRows(1);
    }
}

#ifdef AETHER_GPU_SPECTRUM

// Fullscreen quad: position (x,y) + texcoord (u,v)
static const float kQuadData[] = {
    -1, -1,  0, 1,   // bottom-left
     1, -1,  1, 1,   // bottom-right
    -1,  1,  0, 0,   // top-left
     1,  1,  1, 0,   // top-right
};

static QShader loadShader(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        qWarning() << "SpectrumWidget: failed to load shader" << path;
        return {};
    }
    QShader s = QShader::fromSerialized(f.readAll());
    if (!s.isValid())
        qWarning() << "SpectrumWidget: invalid shader" << path;
    return s;
}

void SpectrumWidget::releaseWaterfallFramePipelineResources()
{
    // A resize fallback can run after uploads were queued for these resources.
    // QRhi defers deletion during a frame and deletes immediately outside one.
    const auto releaseAfterFrame = [](QRhiResource* resource) {
        if (resource) {
            resource->deleteLater();
        }
    };
    releaseWaterfallValueResources();
    releaseAfterFrame(std::exchange(m_wfFramePipeline, nullptr));
    releaseAfterFrame(std::exchange(m_wfFrameSrb, nullptr));
    releaseAfterFrame(std::exchange(m_wfFrameTex, nullptr));
    releaseAfterFrame(std::exchange(m_wfSupplementalGpuTex, nullptr));
    releaseAfterFrame(std::exchange(m_wfFrameSampler, nullptr));
    m_wfFrameTexReady = false;
    m_wfFrameTexDirty = true;
    m_wfPipelineMode = WaterfallPipelineMode::Legacy;
    m_wfFrameUpload.clear();
}

void SpectrumWidget::releaseWaterfallValueResources()
{
    // deleteLater() for the same reason as the frame resources above.
    const auto releaseAfterFrame = [](QRhiResource* resource) {
        if (resource) {
            resource->deleteLater();
        }
    };
    releaseAfterFrame(std::exchange(m_wfValuePipeline, nullptr));
    releaseAfterFrame(std::exchange(m_wfValueSrb, nullptr));
    releaseAfterFrame(std::exchange(m_wfValueTex, nullptr));
    releaseAfterFrame(std::exchange(m_wfSupplementalValueTex, nullptr));
    releaseAfterFrame(std::exchange(m_wfValueWindowTex, nullptr));
    releaseAfterFrame(std::exchange(m_wfValuePaletteTex, nullptr));
    releaseAfterFrame(std::exchange(m_wfValuePaletteSampler, nullptr));
    m_wfValueSrbFrameTex = nullptr;
    m_wfValueWindowUpload.clear();
}

bool SpectrumWidget::createWaterfallValueResources()
{
    releaseWaterfallValueResources();
    const auto fail = [this](const QString& reason) {
        // Not retried until the QRhi is rebuilt; the CPU maps the rows instead.
        m_wfValuePathFailed = true;
        m_wfValueFallbackReason = reason;
        qCWarning(lcGui)
            << "SpectrumWidget: mapping 16-bit waterfall rows on the CPU:"
            << reason;
        return false;
    };
    QRhi* r = rhi();
    if (!r->isTextureFormatSupported(QRhiTexture::R16, {})) {
        return fail(QStringLiteral("R16 texture unsupported"));
    }

    const QSize rowsSize(m_wfGpuTexW, m_wfGpuTexH);
    std::unique_ptr<QRhiTexture> values(
        r->newTexture(QRhiTexture::R16, rowsSize));
    std::unique_ptr<QRhiTexture> supplementalValues(
        r->newTexture(QRhiTexture::R16, rowsSize));
    std::unique_ptr<QRhiTexture> windows(r->newTexture(
        QRhiTexture::RGBA32F, QSize(1, m_wfGpuTexH)));
    std::unique_ptr<QRhiTexture> palette(r->newTexture(
        QRhiTexture::RGBA8, QSize(WaterfallValue::kPaletteSize, 1)));
    std::unique_ptr<QRhiSampler> paletteSampler(r->newSampler(
        QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
        QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
    if (!values->create() || !supplementalValues->create()
        || !windows->create() || !palette->create()
        || !paletteSampler->create()) {
        return fail(QStringLiteral("16-bit row texture creation failed"));
    }

    using Binding = QRhiShaderResourceBinding;
    std::unique_ptr<QRhiShaderResourceBindings> bindings(
        r->newShaderResourceBindings());
    bindings->setBindings({
        Binding::uniformBuffer(0, Binding::FragmentStage, m_wfUbo),
        Binding::sampledTexture(1, Binding::FragmentStage,
                                values.get(), m_wfFrameSampler),
        Binding::sampledTexture(2, Binding::FragmentStage,
                                m_wfFrameTex, m_wfFrameSampler),
        Binding::sampledTexture(3, Binding::FragmentStage,
                                supplementalValues.get(), m_wfFrameSampler),
        Binding::sampledTexture(4, Binding::FragmentStage,
                                windows.get(), m_wfFrameSampler),
        Binding::sampledTexture(5, Binding::FragmentStage,
                                palette.get(), paletteSampler.get()),
    });
    if (!bindings->create()) {
        return fail(QStringLiteral("16-bit row bindings creation failed"));
    }

    const QShader vertexShader = loadShader(
        ":/shaders/resources/shaders/texturedquad.vert.qsb");
    const QShader fragmentShader = loadShader(
        ":/shaders/resources/shaders/texturedquad_rowvalues.frag.qsb");
    if (!vertexShader.isValid() || !fragmentShader.isValid()) {
        return fail(QStringLiteral("16-bit row shader load failed"));
    }
    QRhiVertexInputLayout layout;
    layout.setBindings({{4 * sizeof(float)}});
    layout.setAttributes({
        {0, 0, QRhiVertexInputAttribute::Float2, 0},
        {0, 1, QRhiVertexInputAttribute::Float2, 2 * sizeof(float)},
    });
    std::unique_ptr<QRhiGraphicsPipeline> pipeline(r->newGraphicsPipeline());
    pipeline->setShaderStages({
        {QRhiShaderStage::Vertex, vertexShader},
        {QRhiShaderStage::Fragment, fragmentShader},
    });
    pipeline->setVertexInputLayout(layout);
    pipeline->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    pipeline->setShaderResourceBindings(bindings.get());
    pipeline->setRenderPassDescriptor(renderTarget()->renderPassDescriptor());
    if (!pipeline->create()) {
        return fail(QStringLiteral("16-bit row pipeline creation failed"));
    }

    m_wfValueTex = values.release();
    m_wfSupplementalValueTex = supplementalValues.release();
    m_wfValueWindowTex = windows.release();
    m_wfValuePaletteTex = palette.release();
    m_wfValuePaletteSampler = paletteSampler.release();
    m_wfValueSrb = bindings.release();
    m_wfValuePipeline = pipeline.release();
    m_wfValueSrbFrameTex = m_wfFrameTex;
    m_wfValuePaletteTexToken = ~0ull;
    m_wfValueWindowDirty = true;
    m_wfTexFullUpload = true;
    m_wfValueFallbackReason.clear();
    return true;
}

bool SpectrumWidget::updateWaterfallValuePath()
{
    // Decides, once per frame, whether the shader or the CPU colors the rows.
    bool active = false;
    if (m_wfScrollback.enabled) {
        releaseWaterfallValueResources();
    } else if (m_wfPipelineMode == WaterfallPipelineMode::RowFrequencyFrames
               && m_wfFrameTexReady && !m_wfValuePathFailed) {
        const bool current = m_wfValuePipeline
            && m_wfValueTex->pixelSize() == QSize(m_wfGpuTexW, m_wfGpuTexH)
            && m_wfValueSrbFrameTex == m_wfFrameTex;
        active = current || createWaterfallValueResources();
    }
    if (active != m_wfValuePathActive) {
        m_wfValuePathActive = active;
        m_wfTexFullUpload = true;
        if (!active && !m_wfScrollback.enabled) {
            // The shader applied the controls, so m_waterfall can be behind.
            recolorWaterfallViewport();
        }
    }
    return active;
}

void SpectrumWidget::uploadWaterfallValueRows(QRhiResourceUpdateBatch* batch)
{
    const int width = m_wfGpuTexW;
    const int height = m_wfGpuTexH;
    m_wfVisibleValues.ensure(width, height);
    const quint32 rowBytes = static_cast<quint32>(width) * sizeof(quint16);
    const auto describe = [&](const quint16* samples, int firstRow, int rows) {
        QRhiTextureSubresourceUploadDescription desc(
            samples, rowBytes * static_cast<quint32>(rows));
        desc.setDataStride(rowBytes);
        desc.setSourceSize(QSize(width, rows));
        desc.setDestinationTopLeft(QPoint(0, firstRow));
        return QRhiTextureUploadEntry(0, 0, desc);
    };

    const bool perfEnabled = PerfTelemetry::instance().enabled();
    if (m_wfTexFullUpload) {
        batch->uploadTexture(
            m_wfValueTex, describe(m_wfVisibleValues.primaryRow(0), 0, height));
        batch->uploadTexture(
            m_wfSupplementalValueTex,
            describe(m_wfVisibleValues.supplementalRow(0), 0, height));
        m_panStats.wfUploadBytes += 2ull * rowBytes * height;
        if (perfEnabled) {
            PerfTelemetry::instance().recordGpuUpload(
                PerfTelemetry::GpuUploadKind::WaterfallFull);
        }
        m_wfTexFullUpload = false;
    } else if (m_wfWriteRow != m_wfLastUploadedRow) {
        QVector<QRhiTextureUploadEntry> entries;
        QVector<QRhiTextureUploadEntry> supplementalEntries;
        int row = m_wfLastUploadedRow;
        for (int i = 0; i < height && row != m_wfWriteRow; ++i) {
            row = (row - 1 + height) % height;
            entries.append(
                describe(m_wfVisibleValues.primaryRow(row), row, 1));
            supplementalEntries.append(
                describe(m_wfVisibleValues.supplementalRow(row), row, 1));
        }
        QRhiTextureUploadDescription uploadDesc;
        uploadDesc.setEntries(entries.cbegin(), entries.cend());
        batch->uploadTexture(m_wfValueTex, uploadDesc);
        QRhiTextureUploadDescription supplementalUploadDesc;
        supplementalUploadDesc.setEntries(supplementalEntries.cbegin(),
                                          supplementalEntries.cend());
        batch->uploadTexture(m_wfSupplementalValueTex, supplementalUploadDesc);
        m_panStats.wfUploadBytes += 2ull * rowBytes * entries.size();
        if (perfEnabled) {
            PerfTelemetry::instance().recordGpuUpload(
                PerfTelemetry::GpuUploadKind::WaterfallIncremental);
        }
    }
    m_wfLastUploadedRow = m_wfWriteRow;
}

void SpectrumWidget::uploadWaterfallValueMapping(QRhiResourceUpdateBatch* batch)
{
    const quint64 token = waterfallPaletteToken();
    if (m_wfValuePaletteTexToken != token) {
        const QVector<QRgb>& palette = waterfallValuePalette();
        const QImage image =
            QImage(reinterpret_cast<const uchar*>(palette.constData()),
                   WaterfallValue::kPaletteSize, 1,
                   WaterfallValue::kPaletteSize * static_cast<int>(sizeof(QRgb)),
                   QImage::Format_RGB32)
                .convertToFormat(QImage::Format_RGBA8888);
        batch->uploadTexture(
            m_wfValuePaletteTex,
            QRhiTextureUploadEntry(
                0, 0, QRhiTextureSubresourceUploadDescription(image)));
        m_wfValuePaletteTexToken = token;
    }

    if (!m_wfValueWindowDirty) {
        return;
    }
    const int height = m_wfGpuTexH;
    const WaterfallValue::Controls controls = waterfallValueControls();
    m_wfValueWindowUpload.resize(height * 4);
    for (int row = 0; row < height; ++row) {
        const WaterfallValue::CodeWindow window = WaterfallValue::codeWindow(
            m_wfVisibleValues.scales.value(row), controls);
        // The sampler returns code / kMaxCode.
        m_wfValueWindowUpload[row * 4] =
            window.lowCode / WaterfallValue::kMaxCode;
        m_wfValueWindowUpload[row * 4 + 1] =
            window.levelPerCode * WaterfallValue::kMaxCode;
        m_wfValueWindowUpload[row * 4 + 2] = static_cast<float>(m_wfGpuTexW);
        m_wfValueWindowUpload[row * 4 + 3] = 0.0f;
    }
    const quint32 bytes = static_cast<quint32>(
        m_wfValueWindowUpload.size() * static_cast<qsizetype>(sizeof(float)));
    QRhiTextureSubresourceUploadDescription desc(
        m_wfValueWindowUpload.constData(), bytes);
    desc.setSourceSize(QSize(1, height));
    batch->uploadTexture(m_wfValueWindowTex, QRhiTextureUploadEntry(0, 0, desc));
    m_panStats.wfUploadBytes += bytes;
    m_wfValueWindowDirty = false;
}

bool SpectrumWidget::ensureColorOnlyRenderTarget()
{
    QRhi* r = rhi();
    QRhiTexture* colorTex = colorTexture();
    if (!r || !colorTex) {
        return false;
    }
    const QSize texSize = colorTex->pixelSize();
    if (m_colorOnlyRt && m_colorOnlyRpDesc
        && m_colorOnlyRtTex == colorTex
        && m_colorOnlyRtSize == texSize) {
        return true;
    }
    if (m_colorOnlyRt) {
        m_colorOnlyRt->deleteLater();
        m_colorOnlyRt = nullptr;
    }
    QRhiTextureRenderTargetDescription rtDesc;
    rtDesc.setColorAttachments({QRhiColorAttachment(colorTex)});
    m_colorOnlyRt = r->newTextureRenderTarget(rtDesc);
    if (!m_colorOnlyRpDesc) {
        m_colorOnlyRpDesc = m_colorOnlyRt->newCompatibleRenderPassDescriptor();
    }
    m_colorOnlyRt->setRenderPassDescriptor(m_colorOnlyRpDesc);
    if (!m_colorOnlyRt->create()) {
        delete m_colorOnlyRt;
        m_colorOnlyRt = nullptr;
        delete m_colorOnlyRpDesc;
        m_colorOnlyRpDesc = nullptr;
        m_colorOnlyRtTex = nullptr;
        m_colorOnlyRtSize = {};
        return false;
    }
    m_colorOnlyRtTex = colorTex;
    m_colorOnlyRtSize = texSize;
    return true;
}

bool SpectrumWidget::initWaterfallPipeline()
{
    QRhi* r = rhi();
    if (!r) {
        return false;
    }

    // A top-level reparent preserves the CPU waterfall until the new window's
    // resize settles. Size the replacement texture for that retained image,
    // not the new (still provisional) content width — uploading the old wide
    // image into a smaller floating-window texture is rejected by QRhi and can
    // crash the D3D11 backend (#4319). The normal render path resizes both once
    // the new geometry is authoritative.
    const QSize waterfallSize = m_waterfall.isNull()
        ? QSize(qMax(contentWidth(), 64), 64)
        : m_waterfall.size().expandedTo(QSize(64, 64));
    const int textureWidth = waterfallSize.width();
    const int textureHeight = waterfallSize.height();
    std::unique_ptr<QRhiBuffer> vbo(r->newBuffer(
        QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer,
        sizeof(kQuadData)));
    std::unique_ptr<QRhiBuffer> ubo(r->newBuffer(
        QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, kWaterfallUboFloats * sizeof(float)));
    std::unique_ptr<QRhiTexture> colorTexture(r->newTexture(
        QRhiTexture::RGBA8, QSize(textureWidth, textureHeight)));
    std::unique_ptr<QRhiSampler> colorSampler(r->newSampler(
        QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
        QRhiSampler::ClampToEdge, QRhiSampler::Repeat));
    if (!vbo->create() || !ubo->create() || !colorTexture->create()
        || !colorSampler->create()) {
        qCWarning(lcGui)
            << "SpectrumWidget: legacy waterfall resource creation failed";
        return false;
    }

    std::unique_ptr<QRhiShaderResourceBindings> legacySrb(
        r->newShaderResourceBindings());
    legacySrb->setBindings({
        QRhiShaderResourceBinding::uniformBuffer(
            0, QRhiShaderResourceBinding::FragmentStage, ubo.get()),
        QRhiShaderResourceBinding::sampledTexture(
            1, QRhiShaderResourceBinding::FragmentStage,
            colorTexture.get(), colorSampler.get()),
    });
    if (!legacySrb->create()) {
        qCWarning(lcGui)
            << "SpectrumWidget: legacy waterfall bindings creation failed";
        return false;
    }

    const QShader vertexShader = loadShader(
        ":/shaders/resources/shaders/texturedquad.vert.qsb");
    const QShader legacyFragmentShader = loadShader(
        ":/shaders/resources/shaders/texturedquad.frag.qsb");
    if (!vertexShader.isValid() || !legacyFragmentShader.isValid()) {
        qCWarning(lcGui) << "SpectrumWidget: legacy waterfall shader load failed";
        return false;
    }

    QRhiVertexInputLayout layout;
    layout.setBindings({{4 * sizeof(float)}});
    layout.setAttributes({
        {0, 0, QRhiVertexInputAttribute::Float2, 0},
        {0, 1, QRhiVertexInputAttribute::Float2, 2 * sizeof(float)},
    });

    std::unique_ptr<QRhiGraphicsPipeline> legacyPipeline(
        r->newGraphicsPipeline());
    legacyPipeline->setShaderStages({
        {QRhiShaderStage::Vertex, vertexShader},
        {QRhiShaderStage::Fragment, legacyFragmentShader},
    });
    legacyPipeline->setVertexInputLayout(layout);
    legacyPipeline->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    legacyPipeline->setShaderResourceBindings(legacySrb.get());
    legacyPipeline->setRenderPassDescriptor(
        renderTarget()->renderPassDescriptor());
    if (!legacyPipeline->create()) {
        qCWarning(lcGui) << "SpectrumWidget: legacy waterfall pipeline failed";
        return false;
    }

    m_wfVbo = vbo.release();
    m_wfUbo = ubo.release();
    m_wfGpuTex = colorTexture.release();
    m_wfSampler = colorSampler.release();
    m_wfSrb = legacySrb.release();
    m_wfPipeline = legacyPipeline.release();
    m_wfGpuTexW = textureWidth;
    m_wfGpuTexH = textureHeight;
    m_wfPipelineMode = WaterfallPipelineMode::Legacy;
    m_wfPipelineFallbackReason.clear();

    // The legacy texture/pipeline above is committed first and never depends
    // on binding 2. The row-frequency path below is an optional transaction:
    // every resource must succeed before the renderer switches to it.
    WaterfallRowFrameReadiness readiness;
    readiness.requested = waterfallGpuFrequencyPreviewRequested();
    const auto useLegacyPipeline = [this, &readiness](
        const QString& reason, bool warning) {
        m_wfPipelineMode = chooseWaterfallPipeline(readiness);
        m_wfPipelineFallbackReason = reason;
        if (warning) {
            qCWarning(lcGui)
                << "SpectrumWidget: using legacy waterfall pipeline:" << reason;
        } else {
            qDebug() << "SpectrumWidget: using legacy waterfall pipeline:"
                     << reason;
        }
        return true;
    };
    if (!readiness.requested) {
        return useLegacyPipeline(
            QStringLiteral("disabled by AETHER_WF_GPU_PREVIEW"), false);
    }

    readiness.formatSupported = r->isTextureFormatSupported(
        QRhiTexture::RGBA32F, {});
    if (!readiness.formatSupported) {
        return useLegacyPipeline(
            QStringLiteral("RGBA32F row texture unsupported"), true);
    }

    std::unique_ptr<QRhiTexture> frameTexture(r->newTexture(
        QRhiTexture::RGBA32F, QSize(1, textureHeight)));
    std::unique_ptr<QRhiTexture> supplementalTexture(r->newTexture(
        QRhiTexture::RGBA8, QSize(textureWidth, textureHeight)));
    readiness.textureCreated = !waterfallFrameTextureFailureForced()
        && frameTexture->create()
        && supplementalTexture->create();
    if (!readiness.textureCreated) {
        const QString reason = waterfallFrameTextureFailureForced()
            ? QStringLiteral("row texture failure forced by automation")
            : QStringLiteral("RGBA32F row texture creation failed");
        return useLegacyPipeline(reason, true);
    }

    std::unique_ptr<QRhiSampler> frameSampler(r->newSampler(
        QRhiSampler::Nearest, QRhiSampler::Nearest, QRhiSampler::None,
        QRhiSampler::ClampToEdge, QRhiSampler::Repeat));
    readiness.samplerCreated = frameSampler->create();
    if (!readiness.samplerCreated) {
        return useLegacyPipeline(
            QStringLiteral("row texture sampler creation failed"), true);
    }

    std::unique_ptr<QRhiShaderResourceBindings> frameSrb(
        r->newShaderResourceBindings());
    frameSrb->setBindings({
        QRhiShaderResourceBinding::uniformBuffer(
            0, QRhiShaderResourceBinding::FragmentStage, m_wfUbo),
        QRhiShaderResourceBinding::sampledTexture(
            1, QRhiShaderResourceBinding::FragmentStage,
            m_wfGpuTex, m_wfSampler),
        QRhiShaderResourceBinding::sampledTexture(
            2, QRhiShaderResourceBinding::FragmentStage,
            frameTexture.get(), frameSampler.get()),
        QRhiShaderResourceBinding::sampledTexture(
            3, QRhiShaderResourceBinding::FragmentStage,
            supplementalTexture.get(), m_wfSampler),
    });
    readiness.bindingsCreated = frameSrb->create();
    if (!readiness.bindingsCreated) {
        return useLegacyPipeline(
            QStringLiteral("row texture bindings creation failed"), true);
    }

    const QShader frameFragmentShader = loadShader(
        ":/shaders/resources/shaders/texturedquad_rowframes.frag.qsb");
    if (!frameFragmentShader.isValid()) {
        return useLegacyPipeline(
            QStringLiteral("row-frequency shader load failed"), true);
    }

    std::unique_ptr<QRhiGraphicsPipeline> framePipeline(
        r->newGraphicsPipeline());
    framePipeline->setShaderStages({
        {QRhiShaderStage::Vertex, vertexShader},
        {QRhiShaderStage::Fragment, frameFragmentShader},
    });
    framePipeline->setVertexInputLayout(layout);
    framePipeline->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    framePipeline->setShaderResourceBindings(frameSrb.get());
    framePipeline->setRenderPassDescriptor(
        renderTarget()->renderPassDescriptor());
    readiness.pipelineCreated = framePipeline->create();
    m_wfPipelineMode = chooseWaterfallPipeline(readiness);
    if (m_wfPipelineMode != WaterfallPipelineMode::RowFrequencyFrames) {
        return useLegacyPipeline(
            QStringLiteral("row-frequency pipeline creation failed"), true);
    }

    m_wfFrameTex = frameTexture.release();
    m_wfSupplementalGpuTex = supplementalTexture.release();
    m_wfFrameSampler = frameSampler.release();
    m_wfFrameSrb = frameSrb.release();
    m_wfFramePipeline = framePipeline.release();
    m_wfFrameTexReady = true;
    m_wfFrameTexDirty = true;
    qDebug() << "SpectrumWidget: waterfall row-frequency pipeline created"
             << m_wfGpuTexW << "x" << m_wfGpuTexH;
    return true;
}

void SpectrumWidget::reportRhiFailure(const QString& reason)
{
    const QString detail = reason.trimmed().isEmpty()
        ? tr("The spectrum renderer failed.")
        : reason.trimmed();
    if (!m_rhiFailure.report(detail)) {
        return;
    }

    qCWarning(lcGui) << "SpectrumWidget: QRhi failure:" << detail;

#ifdef Q_OS_MACOS
    const QString messageDetail =
        tr("%1 Rebuild with -DAETHER_GPU_SPECTRUM=OFF.").arg(detail);
#else
    const QString messageDetail =
        tr("%1 Try launching with AETHER_NO_GPU=1, or rebuild with "
           "-DAETHER_GPU_SPECTRUM=OFF.")
            .arg(detail);
#endif
    upsertOverlayMessage(m_rhiFailure.warningMessage(
        tr("Spectrum renderer unavailable"), messageDetail));
}

void SpectrumWidget::clearRhiFailure()
{
    if (!m_rhiFailure.clear()) {
        return;
    }
    removeOverlayMessage(QStringLiteral("rhi.render-failed"));
}

void SpectrumWidget::initOverlayPipeline()
{
    QRhi* r = rhi();

    m_ovVbo = r->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, sizeof(kQuadData));
    m_ovVbo->create();

    const qreal dpr = devicePixelRatioF();
    const QSize fullFramePx = fullFrameTextureSize();
    const int pw = fullFramePx.width();
    const int ph = fullFramePx.height();
    m_ovGpuTex = r->newTexture(QRhiTexture::RGBA8, QSize(pw, ph));
    m_ovGpuTex->create();

    m_ovSampler = r->newSampler(QRhiSampler::Linear, QRhiSampler::Linear,
                                 QRhiSampler::None,
                                 QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge);
    m_ovSampler->create();

    m_ovSrb = r->newShaderResourceBindings();
    m_ovSrb->setBindings({
        QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, m_ovGpuTex, m_ovSampler),
    });
    m_ovSrb->create();

    m_ovFrequencyGpuTex = r->newTexture(QRhiTexture::RGBA8, QSize(pw, ph));
    m_ovFrequencyGpuTex->create();
    m_ovFrequencySrb = r->newShaderResourceBindings();
    m_ovFrequencySrb->setBindings({
        QRhiShaderResourceBinding::sampledTexture(
            1, QRhiShaderResourceBinding::FragmentStage,
            m_ovFrequencyGpuTex, m_ovSampler),
    });
    m_ovFrequencySrb->create();

    QShader vs = loadShader(":/shaders/resources/shaders/overlay.vert.qsb");
    QShader fs = loadShader(":/shaders/resources/shaders/overlay.frag.qsb");
    if (!vs.isValid() || !fs.isValid()) {
        qWarning() << "SpectrumWidget: overlay shader load failed";
        return;
    }

    m_ovPipeline = r->newGraphicsPipeline();
    m_ovPipeline->setShaderStages({
        {QRhiShaderStage::Vertex, vs},
        {QRhiShaderStage::Fragment, fs},
    });

    QRhiVertexInputLayout layout;
    layout.setBindings({{4 * sizeof(float)}});
    layout.setAttributes({
        {0, 0, QRhiVertexInputAttribute::Float2, 0},
        {0, 1, QRhiVertexInputAttribute::Float2, 2 * sizeof(float)},
    });
    m_ovPipeline->setVertexInputLayout(layout);
    m_ovPipeline->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    m_ovPipeline->setShaderResourceBindings(m_ovSrb);
    m_ovPipeline->setRenderPassDescriptor(renderTarget()->renderPassDescriptor());

    // Overlay textures are Format_RGBA8888_Premultiplied and overlay.frag emits
    // texels as-is, so srcColor must be One; SrcAlpha would apply alpha twice and
    // crush faint fills (#3294). The FFT fill/line pipelines keep SrcAlpha: their
    // baked vertex colours are not premultiplied.
    QRhiGraphicsPipeline::TargetBlend blend;
    blend.enable = true;
    blend.srcColor = QRhiGraphicsPipeline::One;   // premultiplied source
    blend.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
    blend.srcAlpha = QRhiGraphicsPipeline::One;
    blend.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;
    m_ovPipeline->setTargetBlends({blend});

    m_ovPipeline->create();

    // Frequency-preview overlay path. Unlike m_ovPipeline (also reused by the
    // screen-space, background, and cached 3D layers), this pipeline has a small
    // uniform block that remaps the frequency-overlay texture. It stays at the
    // drag-start frame while band/spot/slice geometry follows the live GPU data.
    m_ovPreviewUbo = r->newBuffer(
        QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, kWaterfallUboFloats * sizeof(float));
    const bool previewUboReady = m_ovPreviewUbo->create();
    m_ovPreviewSrb = r->newShaderResourceBindings();
    m_ovPreviewSrb->setBindings({
        QRhiShaderResourceBinding::uniformBuffer(
            0, QRhiShaderResourceBinding::FragmentStage, m_ovPreviewUbo),
        QRhiShaderResourceBinding::sampledTexture(
            1, QRhiShaderResourceBinding::FragmentStage,
            m_ovFrequencyGpuTex, m_ovSampler),
    });
    const bool previewSrbReady = m_ovPreviewSrb->create();
    const QShader previewFs = loadShader(
        ":/shaders/resources/shaders/overlay_frequency_preview.frag.qsb");
    if (previewUboReady && previewSrbReady && previewFs.isValid()) {
        m_ovPreviewPipeline = r->newGraphicsPipeline();
        m_ovPreviewPipeline->setShaderStages({
            {QRhiShaderStage::Vertex, vs},
            {QRhiShaderStage::Fragment, previewFs},
        });
        m_ovPreviewPipeline->setVertexInputLayout(layout);
        m_ovPreviewPipeline->setTopology(QRhiGraphicsPipeline::TriangleStrip);
        m_ovPreviewPipeline->setShaderResourceBindings(m_ovPreviewSrb);
        m_ovPreviewPipeline->setRenderPassDescriptor(
            renderTarget()->renderPassDescriptor());
        m_ovPreviewPipeline->setTargetBlends({blend});
        if (!m_ovPreviewPipeline->create()) {
            delete m_ovPreviewPipeline;
            m_ovPreviewPipeline = nullptr;
        }
    }
    if (!m_ovPreviewPipeline) {
        qWarning() << "SpectrumWidget: frequency-preview overlay pipeline unavailable;"
                      " falling back to CPU overlay refreshes";
    }

    m_overlayStatic = QImage(pw, ph, QImage::Format_RGBA8888_Premultiplied);
    m_overlayStatic.setDevicePixelRatio(dpr);
    m_overlayFrequency = QImage(
        pw, ph, QImage::Format_RGBA8888_Premultiplied);
    m_overlayFrequency.setDevicePixelRatio(dpr);

    // Background-image layer — placeholder 2x2 texture until renderGpuFrame()
    // sizes it to specRect (or 2x2 when solid fill only).
    m_bgGpuTexSize = QSize(2, 2);
    m_bgGpuTex = r->newTexture(QRhiTexture::RGBA8, m_bgGpuTexSize);
    m_bgGpuTex->create();
    m_bgSrb = r->newShaderResourceBindings();
    m_bgSrb->setBindings({
        QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, m_bgGpuTex, m_ovSampler),
    });
    m_bgSrb->create();
    m_overlayBg = QImage(m_bgGpuTexSize, QImage::Format_RGBA8888_Premultiplied);
    m_overlayBg.fill(Qt::transparent);

    // 3DSS CPU-fallback texture (m_dssGpuTex/m_dssSrb) is NOT created here;
    // it is lazily allocated only in Mode3D when the GPU mesh path is unavailable.
    m_dssTexW = 0;
    m_dssTexH = 0;
    m_dssTexNeedsUpload = true;
    m_dssLastUploadedGen = ~0ull;

    qDebug() << "SpectrumWidget: overlay pipeline created" << pw << "x" << ph << "dpr:" << dpr;
}

void SpectrumWidget::initSpectrumPipeline()
{
    QRhi* r = rhi();

    // Column texture is (re)created at the spectrum viewport width in
    // renderGpuFrame; only the fixed resources are built here. The column is
    // sampled with LINEAR filtering, so the format must be linearly
    // *filterable*, not merely creatable — isTextureFormatSupported() cannot
    // distinguish the two, and float32 filtering is optional on GLES (and on
    // some older GL drivers). R16F is filterable on every QRhi backend and
    // half precision is ample for the normalized 0..1 amplitude stored here
    // (same conclusion as PR #3968). Use it unconditionally.
    m_fftColFormat = QRhiTexture::R16F;
    m_fftScopeUbo = r->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer,
                                 6 * 4 * sizeof(float));  // 6 vec4 — see panscope.frag U block (#4239)
    m_fftScopeUbo->create();

    // LINEAR column sampling interpolates the trace between device pixel
    // columns exactly like the old per-point polyline did between vertices.
    m_fftColSampler = r->newSampler(QRhiSampler::Linear, QRhiSampler::Linear,
                                    QRhiSampler::None,
                                    QRhiSampler::ClampToEdge,
                                    QRhiSampler::ClampToEdge);
    m_fftColSampler->create();

    QShader vs = loadShader(":/shaders/resources/shaders/overlay.vert.qsb");
    QShader fs = loadShader(":/shaders/resources/shaders/panscope.frag.qsb");
    if (!vs.isValid() || !fs.isValid()) {
        qWarning() << "SpectrumWidget: panscope shader load failed";
        return;
    }

    // Same full-viewport quad layout as the overlay pipeline (reuses m_ovVbo).
    QRhiVertexInputLayout layout;
    layout.setBindings({{4 * sizeof(float)}});
    layout.setAttributes({
        {0, 0, QRhiVertexInputAttribute::Float2, 0},                   // position
        {0, 1, QRhiVertexInputAttribute::Float2, 2 * sizeof(float)},   // texcoord
    });

    // panscope.frag emits premultiplied color.
    QRhiGraphicsPipeline::TargetBlend blend;
    blend.enable = true;
    blend.srcColor = QRhiGraphicsPipeline::One;
    blend.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
    blend.srcAlpha = QRhiGraphicsPipeline::One;
    blend.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;

    m_fftScopePipeline = r->newGraphicsPipeline();
    m_fftScopePipeline->setShaderStages({
        {QRhiShaderStage::Vertex, vs},
        {QRhiShaderStage::Fragment, fs},
    });
    m_fftScopePipeline->setVertexInputLayout(layout);
    m_fftScopePipeline->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    // Placeholder-width column texture so the SRB is valid from the first
    // frame; renderGpuFrame recreates it at the real viewport width.
    m_fftColTexW = 16;
    m_fftColTex = r->newTexture(m_fftColFormat, QSize(m_fftColTexW, 1));
    m_fftColTex->create();
    m_fftScopeSrb = r->newShaderResourceBindings();
    m_fftScopeSrb->setBindings({
        QRhiShaderResourceBinding::uniformBuffer(
            0, QRhiShaderResourceBinding::FragmentStage, m_fftScopeUbo),
        QRhiShaderResourceBinding::sampledTexture(
            1, QRhiShaderResourceBinding::FragmentStage, m_fftColTex, m_fftColSampler),
    });
    m_fftScopeSrb->create();
    m_fftScopePipeline->setShaderResourceBindings(m_fftScopeSrb);
    m_fftScopePipeline->setRenderPassDescriptor(renderTarget()->renderPassDescriptor());
    m_fftScopePipeline->setTargetBlends({blend});
    m_fftScopePipeline->create();

    qDebug() << "SpectrumWidget: spectrum pipeline created (per-pixel columns)";
}

void SpectrumWidget::uploadDssPaletteLut(QRhiResourceUpdateBatch* batch,
                                         float floorDbm, float rangeDb)
{
    if (!m_dssPaletteTex || !batch) {
        return;
    }
    // The 3D surface maps its stable colour aperture across the FULL colormap,
    // independently of the Ref-level height span. This bypasses dbmToRgb()'s
    // waterfall black-level window while preventing a high Ref level from
    // compressing every real signal into blue. "3D Gain" gamma-shapes the LUT.
    // Colour depends only on the scheme + that control (NOT the per-frame floor/
    // range, which jitter every frame), so the LUT re-bakes only on a real change.
    Q_UNUSED(floorDbm);
    Q_UNUSED(rangeDb);
    const quint64 token = static_cast<quint64>(m_wfColorScheme) * 131
                        + static_cast<quint64>(m_dssGain);
    if (token == m_dssLutToken) {
        return;  // unchanged
    }

    QImage lut(256, 1, QImage::Format_RGBA8888);  // owns its data
    for (int i = 0; i < 256; ++i) {
        const QRgb c = dssStrengthToRgb(i / 255.0f);
        lut.setPixelColor(i, 0, QColor(qRed(c), qGreen(c), qBlue(c)));
    }
    QRhiTextureSubresourceUploadDescription desc(lut);
    batch->uploadTexture(m_dssPaletteTex, QRhiTextureUploadEntry(0, 0, desc));
    m_dssLutToken = token;
}

float SpectrumWidget::dssRowSpanTarget(double targetBandwidthMhz) const
{
    // A/B override, read once: this sits in the per-frame render path, and the
    // environment cannot change under a running process. AETHER_DSS_ROW_SPAN=1
    // pins the classic clipped trapezoid, 1.667 forces the widest useful
    // frustum. Negative means "unset or unparseable", so the slider decides.
    //
    // Unlike the slider it can demand more span than the source can fill, which
    // is what exercises the coverage feather in dss_mesh.vert.
    static const float kForcedSpan = [] {
        if (!qEnvironmentVariableIsSet("AETHER_DSS_ROW_SPAN")) {
            return -1.0f;
        }
        bool ok = false;
        const float forced =
            qEnvironmentVariable("AETHER_DSS_ROW_SPAN").toFloat(&ok);
        return ok ? std::clamp(forced, 1.0f, DssRenderer::kMaxRowSpanFactor)
                  : -1.0f;
    }();
    if (kForcedSpan > 0.0f) {
        return kForcedSpan;
    }

    // Use the newest row that carries a supplemental tile, not age 0:
    // pushWaterfallRow() (TX, RX stale-native fallback), Kiwi and retained-history
    // rebuilds append rows with none, which would collapse the surface to the
    // trapezoid on every over. dss_mesh.vert feathers tile-less rows per vertex.
    return DssRenderer::rowSpanFactorFor(
        m_dss.newestSupplementalBandwidthMhz(targetBandwidthMhz),
        targetBandwidthMhz,
        m_dssRowSpanPct);
}

bool SpectrumWidget::checkDssMeshSupported() const
{
    QRhi* r = rhi();
    if (!r || !r->isTextureFormatSupported(QRhiTexture::RGBA16F, {})) {
        return false;
    }
    const QShader vs = loadShader(":/shaders/resources/shaders/dss_mesh.vert.qsb");
    const QShader fs = loadShader(":/shaders/resources/shaders/dss_mesh.frag.qsb");
    return vs.isValid() && fs.isValid();
}

void SpectrumWidget::ensureDssMeshPipeline(QRhiResourceUpdateBatch* batch)
{
    if (m_dssMeshInitAttempted) {
        return;
    }
    m_dssMeshInitAttempted = true;
    initDssMeshPipeline();
    if (m_overlayMenu) {
        m_overlayMenu->setDssRowSpanSupported(
            AetherSDR::dssRowSpanSupported(kGpuSpectrumBuild, m_dssMeshReady));
    }
    if (!m_dssMeshReady) {
        // Release any partially-created buffers/textures on failure, while
        // keeping m_dssMeshInitAttempted = true so we do not retry every frame.
        releaseDssGpuResources();
        m_dssMeshInitAttempted = true;
        return;
    }
    if (!batch) {
        return;
    }
    // 3DSS mesh: build the static perspective grid once on first Mode3D entry.
    // Mesh columns, NOT texture columns: the mesh is wider than the viewport
    // so a widened row keeps texel density on screen.
    const int cols = DssRenderer::meshColumns(m_dssMeshCols);
    const int rows = m_dssMeshRows;
    QVector<float> fill;
    QVector<float> line;
    fill.reserve(dssFillStrips(rows) * dssVerticesPerStrip(m_dssMeshCols) * 3);
    if (m_dssMeshLineVbo) {
        line.reserve(rows * dssVerticesPerLineRow(m_dssMeshCols) * 3);
    }
    for (int rr = rows - 1; rr >= 0; --rr) {
        const float v = static_cast<float>(rr) / rows;   // 0 front .. ~1 back
        const bool boundaryRow = rr == 0 || rr == rows - 1;
        for (int layer = 0; layer < 2; ++layer) {
            const bool storeFill = layer == 1 || boundaryRow;
            const float fillTag = layer == 0 ? 0.0f : 2.0f;
            const float floorTag = layer == 0 ? 1.0f : 3.0f;
            const float ribbonLowerTag = layer == 0 ? -10.0f : -20.0f;
            const float ribbonUpperTag = layer == 0 ? -11.0f : -21.0f;
            for (int cc = 0; cc + 1 < cols; ++cc) {
                const float u0 = static_cast<float>(cc) / (cols - 1);
                const float u1 = static_cast<float>(cc + 1) / (cols - 1);
                if (storeFill) {
                    appendDssVertex(fill, u0, v, fillTag);
                    appendDssVertex(fill, u0, v, floorTag);
                    appendDssVertex(fill, u1, v, fillTag);
                    appendDssVertex(fill, u1, v, fillTag);
                    appendDssVertex(fill, u0, v, floorTag);
                    appendDssVertex(fill, u1, v, floorTag);
                }
                if (!m_dssMeshLineVbo) {
                    continue;
                }
                appendDssVertex(line, u0, v, ribbonLowerTag);
                appendDssVertex(line, u0, v, ribbonUpperTag);
                appendDssVertex(line, u1, v, ribbonLowerTag);
                appendDssVertex(line, u1, v, ribbonLowerTag);
                appendDssVertex(line, u0, v, ribbonUpperTag);
                appendDssVertex(line, u1, v, ribbonUpperTag);
            }
        }
    }
    batch->uploadStaticBuffer(m_dssMeshVbo, fill.constData());
    if (m_dssMeshLineVbo) {
        batch->uploadStaticBuffer(m_dssMeshLineVbo, line.constData());
    }
}

bool SpectrumWidget::ensureDssSmoothTarget(const QSize& contentSize,
                                           bool resizePreview,
                                           QRhiResourceUpdateBatch* batch)
{
    if (m_dssSmoothTargetFailed || contentSize.isEmpty()) {
        return false;
    }
    // While the window is being resized the finished image is stretched, like
    // the other full-size layers.
    if (m_dssSmoothPipeline
        && (resizePreview || m_dssSmoothContentSize == contentSize)) {
        return true;
    }

    QRhi* r = rhi();
    constexpr int kSamples = 4;
    const QSize size = evenAlignedRhiSize(contentSize);
    const auto fail = [this](const char* what) {
        qCWarning(lcGui) << "SpectrumWidget: 3D edge smoothing unavailable:" << what;
        releaseDssSmoothTarget();
        m_dssSmoothTargetFailed = true;
        return false;
    };
    if (m_dssSmoothPipeline) {
        // Only the images depend on the size.
        m_dssSmoothSamples->setPixelSize(size);
        m_dssSmoothTex->setPixelSize(size);
        if (!m_dssSmoothSamples->create() || !m_dssSmoothTex->create()
            || !m_dssSmoothRt->create()) {
            return fail("resize");
        }
        m_dssSmoothContentSize = contentSize;
        return true;
    }

    releaseDssSmoothTarget();
    if (!r->isFeatureSupported(QRhi::MultisampleRenderBuffer)
        || !r->supportedSampleCounts().contains(kSamples)) {
        return fail("no 4x multisampling");
    }

    m_dssSmoothSamples = r->newRenderBuffer(
        QRhiRenderBuffer::Color, size, kSamples, {}, QRhiTexture::RGBA8);
    m_dssSmoothTex = r->newTexture(
        QRhiTexture::RGBA8, size, 1, QRhiTexture::RenderTarget);
    if (!m_dssSmoothSamples->create() || !m_dssSmoothTex->create()) {
        return fail("render buffer");
    }
    QRhiColorAttachment attachment(m_dssSmoothSamples);
    attachment.setResolveTexture(m_dssSmoothTex);
    m_dssSmoothRt = r->newTextureRenderTarget(
        QRhiTextureRenderTargetDescription(attachment));
    m_dssSmoothRpDesc = m_dssSmoothRt->newCompatibleRenderPassDescriptor();
    m_dssSmoothRt->setRenderPassDescriptor(m_dssSmoothRpDesc);
    if (!m_dssSmoothRt->create()) {
        return fail("render target");
    }

    m_dssSmoothSrb = r->newShaderResourceBindings();
    m_dssSmoothSrb->setBindings({
        QRhiShaderResourceBinding::sampledTexture(
            1, QRhiShaderResourceBinding::FragmentStage,
            m_dssSmoothTex, m_ovSampler),
    });

    // Same quad as the overlays, except that OpenGL stores a rendered image
    // bottom row first.
    const float top = r->isYUpInFramebuffer() ? 1.0f : 0.0f;
    const float quad[] = {
        -1.0f, -1.0f, 0.0f, 1.0f - top,
         1.0f, -1.0f, 1.0f, 1.0f - top,
        -1.0f,  1.0f, 0.0f, top,
         1.0f,  1.0f, 1.0f, top,
    };
    m_dssSmoothQuadVbo = r->newBuffer(
        QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, sizeof(quad));
    if (!m_dssSmoothSrb->create() || !m_dssSmoothQuadVbo->create()) {
        return fail("composite quad");
    }
    batch->uploadStaticBuffer(m_dssSmoothQuadVbo, quad);

    // The mesh pipeline again, for the multisampled pass.
    m_dssSmoothPipeline = r->newGraphicsPipeline();
    m_dssSmoothPipeline->setShaderStages(
        m_dssMeshFillPipeline->cbeginShaderStages(),
        m_dssMeshFillPipeline->cendShaderStages());
    m_dssSmoothPipeline->setVertexInputLayout(
        m_dssMeshFillPipeline->vertexInputLayout());
    m_dssSmoothPipeline->setTopology(QRhiGraphicsPipeline::Triangles);
    m_dssSmoothPipeline->setShaderResourceBindings(m_dssMeshSrb);
    m_dssSmoothPipeline->setRenderPassDescriptor(m_dssSmoothRpDesc);
    m_dssSmoothPipeline->setSampleCount(kSamples);
    m_dssSmoothPipeline->setTargetBlends(
        m_dssMeshFillPipeline->cbeginTargetBlends(),
        m_dssMeshFillPipeline->cendTargetBlends());
    if (!m_dssSmoothPipeline->create()) {
        return fail("pipeline");
    }
    m_dssSmoothContentSize = contentSize;
    return true;
}

void SpectrumWidget::releaseDssSmoothTarget()
{
    const auto release = [](QRhiResource* resource) {
        if (resource) {
            resource->deleteLater();
        }
    };
    release(std::exchange(m_dssSmoothPipeline, nullptr));
    release(std::exchange(m_dssSmoothSrb, nullptr));
    release(std::exchange(m_dssSmoothQuadVbo, nullptr));
    release(std::exchange(m_dssSmoothRt, nullptr));
    release(std::exchange(m_dssSmoothRpDesc, nullptr));
    release(std::exchange(m_dssSmoothTex, nullptr));
    release(std::exchange(m_dssSmoothSamples, nullptr));
    m_dssSmoothTargetFailed = false;
}

void SpectrumWidget::releaseDssGpuResources()
{
    const auto releaseAfterFrame = [](QRhiResource* resource) {
        if (resource) {
            resource->deleteLater();
        }
    };
    releaseAfterFrame(std::exchange(m_dssSrb, nullptr));
    releaseAfterFrame(std::exchange(m_dssGpuTex, nullptr));
    m_dssTexW = 0;
    m_dssTexH = 0;
    m_dssTexNeedsUpload = true;
    m_dssLastUploadedGen = ~0ull;

    releaseDssSmoothTarget();
    releaseAfterFrame(std::exchange(m_dssMeshFillPipeline, nullptr));
    releaseAfterFrame(std::exchange(m_dssMeshLinePipeline, nullptr));
    releaseAfterFrame(std::exchange(m_dssMeshSrb, nullptr));
    releaseAfterFrame(std::exchange(m_dssMeshVbo, nullptr));
    releaseAfterFrame(std::exchange(m_dssMeshLineVbo, nullptr));
    releaseAfterFrame(std::exchange(m_dssMeshUbo, nullptr));
    releaseAfterFrame(std::exchange(m_dssHeightTex, nullptr));
    releaseAfterFrame(std::exchange(m_dssPaletteTex, nullptr));
    releaseAfterFrame(std::exchange(m_dssHeightSampler, nullptr));
    releaseAfterFrame(std::exchange(m_dssPaletteSampler, nullptr));
    m_dssMeshReady = false;
    m_dssMeshInitAttempted = false;
    m_dssFallbackFailed = false;
    m_dssMeshHeadUploaded = -1;
    m_dssMeshRowGenUploaded = ~0ull;
    m_dssLutToken = ~0ull;
    m_dssRowScratch.clear();
    m_dssRowScratch.squeeze();
    m_dssTextureScratch.clear();
    m_dssTextureScratch.squeeze();

    releaseAfterFrame(std::exchange(m_dssDepthPipeline, nullptr));
    releaseAfterFrame(std::exchange(m_dssDepthSrb, nullptr));
    releaseAfterFrame(std::exchange(m_dssDepthVbo, nullptr));
    m_dssDepthVertices.clear();
    m_dssDepthVertices.squeeze();
    m_dssDepthVertexCount = 0;
    reclaimUnusedLargeHeapPages();
}

void SpectrumWidget::initDssMeshPipeline()
{
    QRhi* r = rhi();
    m_dssMeshReady = false;
    m_dssOutlinePipelineMode = dssOutlinePipelineModeForBackend(
        r->backend() == QRhi::OpenGLES2);

    // R stores dBm and G stores captured-frequency coverage. The second channel
    // keeps zoom-created floor spans colour-stable without hiding their lines.
    if (!r->isTextureFormatSupported(QRhiTexture::RGBA16F, {})) {
        qCWarning(lcGui) << "SpectrumWidget: RGBA16F unsupported — stacked-trace mesh disabled (CPU fallback)";
        return;
    }

    QShader vs = loadShader(":/shaders/resources/shaders/dss_mesh.vert.qsb");
    QShader fs = loadShader(":/shaders/resources/shaders/dss_mesh.frag.qsb");
    if (!vs.isValid() || !fs.isValid()) {
        qCWarning(lcGui) << "SpectrumWidget: dss_mesh shader load failed — stacked-trace mesh disabled";
        return;
    }

    const int cols = m_dss.cols();
    const int textureRows = m_dss.rows();
    const int meshRows = m_dss.visibleRows();
    m_dssMeshRows = meshRows;
    m_dssMeshCols = cols;

    m_dssMeshVbo = r->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer,
                                dssFillStrips(meshRows) * dssVerticesPerStrip(cols)
                                    * 3 * sizeof(float));
    // The smooth style draws no ridge outlines.
    if (!m_dssSmoothSurface) {
        m_dssMeshLineVbo = r->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer,
                                        meshRows * dssVerticesPerLineRow(cols)
                                            * 3 * sizeof(float));
    }
    m_dssMeshUbo = r->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer,
                                kDssMeshUboFloats * sizeof(float));
    if (!m_dssMeshVbo->create()
        || (m_dssMeshLineVbo && !m_dssMeshLineVbo->create())
        || !m_dssMeshUbo->create()) {
        qCWarning(lcGui) << "SpectrumWidget: dss_mesh buffer create failed";
        return;
    }

    m_dssHeightTex =
        r->newTexture(QRhiTexture::RGBA16F, QSize(cols, textureRows));
    m_dssPaletteTex = r->newTexture(QRhiTexture::RGBA8, QSize(256, 1));
    if (!m_dssHeightTex->create() || !m_dssPaletteTex->create()) {
        qCWarning(lcGui) << "SpectrumWidget: dss_mesh texture create failed";
        return;
    }

    // Height sampled in the vertex stage; Nearest is enough because the mesh grid
    // is never sparser than the texture — meshColumns() is sized so that even at the
    // widest rowSpanFactor the on-screen columns still cover every texel, so no
    // bin can fall between two samples. Palette is Linear for a smooth
    // floor->peak gradient.
    m_dssHeightSampler = r->newSampler(QRhiSampler::Nearest, QRhiSampler::Nearest,
        QRhiSampler::None, QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge);
    m_dssPaletteSampler = r->newSampler(QRhiSampler::Linear, QRhiSampler::Linear,
        QRhiSampler::None, QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge);
    if (!m_dssHeightSampler->create() || !m_dssPaletteSampler->create()) {
        qCWarning(lcGui) << "SpectrumWidget: dss_mesh sampler create failed";
        return;
    }

    m_dssMeshSrb = r->newShaderResourceBindings();
    m_dssMeshSrb->setBindings({
        QRhiShaderResourceBinding::uniformBuffer(0,
            QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage,
            m_dssMeshUbo),
        QRhiShaderResourceBinding::sampledTexture(1,
            QRhiShaderResourceBinding::VertexStage, m_dssHeightTex, m_dssHeightSampler),
        QRhiShaderResourceBinding::sampledTexture(2,
            QRhiShaderResourceBinding::FragmentStage, m_dssPaletteTex, m_dssPaletteSampler),
    });
    if (!m_dssMeshSrb->create()) {
        qCWarning(lcGui) << "SpectrumWidget: dss_mesh SRB create failed";
        return;
    }

    QRhiVertexInputLayout layout;
    layout.setBindings({{3 * sizeof(float)}});
    layout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float3, 0}});  // u, v, edge

    // Fill pipeline — exact moving interior rows plus old/new layers for the
    // two fixed boundary rows. Neither layer's height is interpolated.
    QRhiGraphicsPipeline::TargetBlend fillBlend;
    fillBlend.enable = true;
    fillBlend.srcColor = QRhiGraphicsPipeline::SrcAlpha;
    fillBlend.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
    fillBlend.srcAlpha = QRhiGraphicsPipeline::One;
    fillBlend.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;
    m_dssMeshFillPipeline = r->newGraphicsPipeline();
    m_dssMeshFillPipeline->setShaderStages({{QRhiShaderStage::Vertex, vs}, {QRhiShaderStage::Fragment, fs}});
    m_dssMeshFillPipeline->setVertexInputLayout(layout);
    m_dssMeshFillPipeline->setTopology(QRhiGraphicsPipeline::Triangles);
    m_dssMeshFillPipeline->setShaderResourceBindings(m_dssMeshSrb);
    m_dssMeshFillPipeline->setRenderPassDescriptor(renderTarget()->renderPassDescriptor());
    m_dssMeshFillPipeline->setTargetBlends({fillBlend});

    // OpenGL reuses the fill program below for this unchanged ribbon VBO: live
    // probes showed flat/stale outlines only after switching to a separate,
    // identically configured program. Keep the proven Metal/D3D11 path intact.
    if (!m_dssMeshFillPipeline->create()) {
        qCWarning(lcGui) << "SpectrumWidget: dss_mesh fill pipeline create failed";
        return;
    }
    if (m_dssOutlinePipelineMode
        == DssOutlinePipelineMode::DedicatedRibbonPipeline) {
        QRhiGraphicsPipeline::TargetBlend lblend;
        lblend.enable = true;
        lblend.srcColor = QRhiGraphicsPipeline::SrcAlpha;
        lblend.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
        lblend.srcAlpha = QRhiGraphicsPipeline::One;
        lblend.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;
        m_dssMeshLinePipeline = r->newGraphicsPipeline();
        m_dssMeshLinePipeline->setShaderStages({{QRhiShaderStage::Vertex, vs}, {QRhiShaderStage::Fragment, fs}});
        m_dssMeshLinePipeline->setVertexInputLayout(layout);
        m_dssMeshLinePipeline->setTopology(QRhiGraphicsPipeline::Triangles);
        m_dssMeshLinePipeline->setShaderResourceBindings(m_dssMeshSrb);
        m_dssMeshLinePipeline->setRenderPassDescriptor(renderTarget()->renderPassDescriptor());
        m_dssMeshLinePipeline->setTargetBlends({lblend});
        if (!m_dssMeshLinePipeline->create()) {
            qCWarning(lcGui) << "SpectrumWidget: dss_mesh outline pipeline create failed";
            return;
        }
    }

    m_dssMeshHeadUploaded = -1;
    m_dssMeshRowGenUploaded = ~0ull;
    m_dssLutToken = ~0ull;
    m_dssMeshReady = true;
    qDebug() << "SpectrumWidget: stacked-trace mesh pipeline created"
             << cols << "x" << textureRows
             << "outline pipeline" << (m_dssOutlinePipelineMode
                 == DssOutlinePipelineMode::SharedFillPipeline
                     ? "shared-fill-pipeline" : "dedicated-ribbon-pipeline")
             << "outline vertices/row"
             << (m_dssMeshLineVbo ? dssVerticesPerLineRow(cols) : 0);
}

void SpectrumWidget::initDssDepthPipeline()
{
    // Idempotent + lazy: built on first CPU-image-fallback use, not at init.
    // m_dssDepthVbo (created first below) doubles as the "already attempted"
    // sentinel so a create() failure doesn't retry — and rebuild — every frame.
    // releaseResources() nulls it, so a device reset re-arms the lazy build.
    if (m_dssDepthVbo) {
        return;
    }
    QRhi* r = rhi();
    m_dssDepthVertexCount = 0;

    m_dssDepthVbo = r->newBuffer(
        QRhiBuffer::Dynamic,
        QRhiBuffer::VertexBuffer,
        kDssDepthMaxVertices * kDssDepthVertexFloats * sizeof(float));
    m_dssDepthSrb = r->newShaderResourceBindings();
    if (!m_dssDepthVbo->create()) {
        qCWarning(lcGui) << "SpectrumWidget: 3D slice projection buffer create failed";
        return;
    }
    m_dssDepthSrb->setBindings({});
    if (!m_dssDepthSrb->create()) {
        qCWarning(lcGui) << "SpectrumWidget: 3D slice projection bindings create failed";
        return;
    }

    const QShader vs =
        loadShader(":/shaders/resources/shaders/spectrum.vert.qsb");
    const QShader fs =
        loadShader(":/shaders/resources/shaders/spectrum.frag.qsb");
    if (!vs.isValid() || !fs.isValid()) {
        qCWarning(lcGui) << "SpectrumWidget: 3D slice projection shader load failed";
        return;
    }

    QRhiVertexInputLayout layout;
    layout.setBindings({{kDssDepthVertexFloats * sizeof(float)}});
    layout.setAttributes({
        {0, 0, QRhiVertexInputAttribute::Float2, 0},
        {0, 1, QRhiVertexInputAttribute::Float4, 2 * sizeof(float)},
        {0, 2, QRhiVertexInputAttribute::Float, 6 * sizeof(float)},
    });

    QRhiGraphicsPipeline::TargetBlend blend;
    blend.enable = true;
    blend.srcColor = QRhiGraphicsPipeline::SrcAlpha;
    blend.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
    blend.srcAlpha = QRhiGraphicsPipeline::One;
    blend.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;

    m_dssDepthPipeline = r->newGraphicsPipeline();
    m_dssDepthPipeline->setShaderStages({
        {QRhiShaderStage::Vertex, vs},
        {QRhiShaderStage::Fragment, fs},
    });
    m_dssDepthPipeline->setVertexInputLayout(layout);
    m_dssDepthPipeline->setTopology(QRhiGraphicsPipeline::Triangles);
    m_dssDepthPipeline->setShaderResourceBindings(m_dssDepthSrb);
    m_dssDepthPipeline->setRenderPassDescriptor(
        renderTarget()->renderPassDescriptor());
    m_dssDepthPipeline->setTargetBlends({blend});
    if (!m_dssDepthPipeline->create()) {
        qCWarning(lcGui) << "SpectrumWidget: 3D slice projection pipeline create failed";
        return;
    }
    m_dssDepthVertices.reserve(
        kDssDepthMaxVertices * kDssDepthVertexFloats);
}

void SpectrumWidget::updateDssDepthVertices(
    QRhiResourceUpdateBatch* batch,
    const DssDepthGeometry& geometry,
    const QSize& logicalSize)
{
    m_dssDepthVertices.clear();
    m_dssDepthVertexCount = 0;
    if (!batch || !m_dssDepthPipeline || !m_dssDepthVbo
        || logicalSize.width() <= 0 || logicalSize.height() <= 0) {
        return;
    }

    // Each quad/line is 6 vertices (2 triangles). Reserve the whole primitive
    // up front so the cap can never split one mid-triangle — a partial primitive
    // would render as a dangling shard. When the cap is hit we drop the trailing
    // primitives whole and warn once rather than silently truncating geometry.
    bool truncated = false;
    const auto roomFor = [&](int verts) {
        return m_dssDepthVertexCount + verts <= kDssDepthMaxVertices;
    };
    const auto appendVertex = [&](const QPointF& point, const QColor& color,
                                  float edge) {
        const float x = static_cast<float>(
            point.x() * 2.0 / logicalSize.width() - 1.0);
        const float y = static_cast<float>(
            1.0 - point.y() * 2.0 / logicalSize.height());
        m_dssDepthVertices
            << x << y
            << static_cast<float>(color.redF())
            << static_cast<float>(color.greenF())
            << static_cast<float>(color.blueF())
            << static_cast<float>(color.alphaF())
            << edge;
        ++m_dssDepthVertexCount;
    };
    const auto appendQuad = [&](const QPointF& a, const QPointF& b,
                                const QPointF& c, const QPointF& d,
                                const QColor& frontColor,
                                const QColor& backColor) {
        if (!roomFor(6)) {
            return false;
        }
        appendVertex(a, frontColor, 0.0f);
        appendVertex(b, frontColor, 0.0f);
        appendVertex(c, backColor, 0.0f);
        appendVertex(a, frontColor, 0.0f);
        appendVertex(c, backColor, 0.0f);
        appendVertex(d, backColor, 0.0f);
        return true;
    };

    for (const DssDepthBand& band : geometry.bands) {
        if (band.polygon.size() == 4) {
            if (!appendQuad(band.polygon.at(0), band.polygon.at(1),
                            band.polygon.at(2), band.polygon.at(3),
                            band.frontColor, band.backColor)) {
                truncated = true;
                break;
            }
        }
    }
    for (const DssDepthLine& line : geometry.lines) {
        if (truncated) {
            break;
        }
        const QPointF delta = line.line.p2() - line.line.p1();
        const qreal length = std::hypot(delta.x(), delta.y());
        if (length <= 0.001) {
            continue;
        }
        if (!roomFor(6)) {
            truncated = true;
            break;
        }
        const qreal halfWidth = std::max<qreal>(0.45, line.width * 0.5);
        const QPointF normal(-delta.y() / length * halfWidth,
                             delta.x() / length * halfWidth);
        const QPointF aMinus = line.line.p1() - normal;
        const QPointF aPlus = line.line.p1() + normal;
        const QPointF bMinus = line.line.p2() - normal;
        const QPointF bPlus = line.line.p2() + normal;
        appendVertex(aMinus, line.frontColor, -1.0f);
        appendVertex(aPlus, line.frontColor, 1.0f);
        appendVertex(bPlus, line.backColor, 1.0f);
        appendVertex(aMinus, line.frontColor, -1.0f);
        appendVertex(bPlus, line.backColor, 1.0f);
        appendVertex(bMinus, line.backColor, -1.0f);
    }
    if (truncated) {
        static bool warnedOnce = false;
        if (!warnedOnce) {
            warnedOnce = true;
            qCWarning(lcGui)
                << "SpectrumWidget: 3D slice projection vertex cap"
                << kDssDepthMaxVertices
                << "reached; trailing slice shadows dropped this frame";
        }
    }

    if (m_dssDepthVertexCount > 0) {
        batch->updateDynamicBuffer(
            m_dssDepthVbo, 0,
            m_dssDepthVertices.size() * static_cast<int>(sizeof(float)),
            m_dssDepthVertices.constData());
    }
}

void SpectrumWidget::initialize(QRhiCommandBuffer* cb)
{
    QRhi* r = rhi();
    if (!r) {
        reportRhiFailure(tr("No QRhi graphics backend is available."));
        return;
    }

    // With setAutoRenderTarget(false), QRhiWidget calls initialize() whenever
    // colorTexture() is created or resized. Refresh our color-only render
    // target before early-returning for an already-initialized pipeline.
    if (!ensureColorOnlyRenderTarget()) {
        reportRhiFailure(tr("The spectrum render target could not be created."));
        return;
    }

    if (m_rhiInitialized) {
        return;
    }

    qDebug() << "SpectrumWidget: QRhi initialized, backend:" << r->backendName();

    if (!initWaterfallPipeline()) {
        reportRhiFailure(tr("The waterfall rendering pipeline could not be created."));
        return;
    }
    initOverlayPipeline();
    initSpectrumPipeline();
    // Defer 3DSS GPU mesh VBOs (~35 MB GPU + staging) until Mode3D is active.
    // Check format/shader availability cheaply so the menu control stays accurate.
    if (m_overlayMenu) {
        m_overlayMenu->setDssRowSpanSupported(
            AetherSDR::dssRowSpanSupported(kGpuSpectrumBuild, checkDssMeshSupported()));
    }
    // initDssDepthPipeline() is also lazy — built only on Mode3D CPU fallback.

    // Upload quad vertex data for both pipelines
    QRhiResourceUpdateBatch* batch = r->nextResourceUpdateBatch();

    // Upload VBO data
    batch->uploadStaticBuffer(m_wfVbo, kQuadData);
    batch->uploadStaticBuffer(m_ovVbo, kQuadData);

    if (m_spectrumRenderMode == SpectrumRenderMode::Mode3D) {
        ensureDssMeshPipeline(batch);
    }

    // Initial full waterfall texture upload (convert RGB32→RGBA8)
    if (!m_waterfall.isNull()) {
        QImage rgba = m_waterfall.convertToFormat(QImage::Format_RGBA8888);
        QRhiTextureSubresourceUploadDescription desc(rgba);
        batch->uploadTexture(m_wfGpuTex, QRhiTextureUploadEntry(0, 0, desc));
        if (m_wfPipelineMode == WaterfallPipelineMode::RowFrequencyFrames
            && m_wfFrameTexReady
            && m_wfSupplementalGpuTex != nullptr) {
            if (m_waterfallSupplemental.size() != m_waterfall.size()) {
                m_waterfallSupplemental =
                    QImage(m_waterfall.size(), QImage::Format_RGB32);
                m_waterfallSupplemental.fill(waterfallFloorRgb());
            }
            QImage supplementalRgba =
                m_waterfallSupplemental.convertToFormat(
                    QImage::Format_RGBA8888);
            QRhiTextureSubresourceUploadDescription supplementalDesc(
                supplementalRgba);
            batch->uploadTexture(
                m_wfSupplementalGpuTex,
                QRhiTextureUploadEntry(0, 0, supplementalDesc));
            prepareWaterfallFrameUpload();
            QRhiTextureSubresourceUploadDescription frameDesc(
                m_wfFrameUpload.constData(),
                m_wfFrameUpload.size() * static_cast<int>(sizeof(float)));
            frameDesc.setSourceSize(QSize(1, m_wfGpuTexH));
            batch->uploadTexture(m_wfFrameTex,
                                 QRhiTextureUploadEntry(0, 0, frameDesc));
            m_wfFrameTexDirty = false;
        }
        if (PerfTelemetry::instance().enabled())
            PerfTelemetry::instance().recordGpuUpload(PerfTelemetry::GpuUploadKind::WaterfallFull);
    }

    cb->resourceUpdate(batch);
    m_wfTexFullUpload = false;
    m_wfLastUploadedRow = m_wfWriteRow;
    m_rhiInitialized = true;
    if (m_rhiFailureForcedForAutomation) {
        reportRhiFailure(
            tr("A blank QRhi surface was forced for automation verification."));
    } else {
        clearRhiFailure();
    }

    // Force full overlay repaint + upload — the new GPU textures are empty.
    m_overlayStaticDirty = true;
    m_overlayFrequencyDirty = true;
    m_overlayBgDirty = true;
    m_dbmScaleDirty = false;
    m_overlayNeedsUpload = true;
    m_overlayFrequencyNeedsUpload = true;
    m_overlayBgNeedsUpload = true;

    // Re-apply cursor and mouse tracking now that the native surface exists.
    setCursor(cursor());
    setMouseTracking(true);
}

void SpectrumWidget::renderGpuFrame(QRhiCommandBuffer* cb,
                                    const QSize& logicalSize,
                                    bool resizePreview)
{
    // Guard: QRhiWidget surface recreation (add/remove panadapter, reparent)
    // can silently clear mouse tracking on macOS. Re-assert cheaply per frame.
    if (!hasMouseTracking()) {
        setMouseTracking(true);
    }

    // Tune guide recovery: after reparenting (add/remove panadapter), Qt may
    // not deliver mouseMoveEvents even with mouse tracking enabled (missing
    // enterEvent, stale widget state). Poll the actual cursor position to
    // detect when the mouse is inside the widget but events aren't flowing.
    {
        QPoint localPos = mapFromGlobal(QCursor::pos());
        if (rect().contains(localPos)) {
            updateTrackedCursorState(localPos, true);
            if (!anyDragActive()) {
                Qt::CursorShape cursorShape = Qt::ArrowCursor;
                if (sliceCursorShapeAt(localPos, cursorShape)) {
                    setSpectrumCursor(cursorShape);
                    setVfoCursorOverride(cursorShape);
                } else if (spectrumDefaultsToCrosshairAt(localPos)) {
                    clearVfoCursorOverride();
                    setSpectrumCursor(Qt::CrossCursor);
                }
            }
        } else if (m_cursorPos.x() >= 0 || m_hoveredTnfId >= 0 || m_tuneGuideVisible) {
            // Mouse left the widget without a leaveEvent
            updateTrackedCursorState(QPoint(-1, -1), false);
        }
    }

    QRhi* r = rhi();
    const int w = logicalSize.width();
    const int h = logicalSize.height();
    if (w <= 0 || h <= freqScaleH() + DIVIDER_H + 2) return;
    const bool perfEnabled = PerfTelemetry::instance().enabled();
    const qint64 perfStartNs = perfEnabled ? PerfTelemetry::nowNs() : 0;

    // panstats: whole CPU-side frame prep + encode (RAII catches every exit).
    m_panStats.gpuFrames++;
    struct FrameCost {
        quint64& acc;
        QElapsedTimer t;
        explicit FrameCost(quint64& a) : acc(a) { t.start(); }
        ~FrameCost() { acc += static_cast<quint64>(t.nsecsElapsed() / 1000); }
    } panStatsFrameCost(m_panStats.gpuFrameUs);

    const int chromeH = freqScaleH() + DIVIDER_H;
    const int contentH = h - chromeH;
    const int specH = static_cast<int>(contentH * m_spectrumFrac);
    const int wfY = specH + DIVIDER_H + freqScaleH();
    const int wfH = h - wfY;
    const QRect specRect(0, 0, w, specH);
    const QRect wfRect(0, wfY, w, wfH);
    // The FFT trace, 3DSS surface, and waterfall render into the frequency
    // canvas only (width minus the right dBm / time strip) so they end at the
    // tape, matching the contentWidth() mapping used by every marker (#3482).
    const int specContentW = std::max(1, specRect.width() - DBM_STRIP_W);
    const int wfContentW   = std::max(1, wfRect.width() - DBM_STRIP_W);
    int fftTracePointCount = 0;
    float renderedTraceFloorDbm = -1000.0f;

    // 3DSS replaces only the spectrum trace: the surface fills specRect and the
    // waterfall, divider, freq scale, and all overlays keep their normal 2D
    // positions. Everything below is identical to 2D except the FFT trace is
    // swapped for the 3DSS surface quad inside specRect.
    const bool is3D = (m_spectrumRenderMode == SpectrumRenderMode::Mode3D);
    const float dssFrameFloorDbm = is3D
        ? dssFloorDbm()
        : m_lastDetectDssFloor;

    // Detect display state changes that may bypass markOverlayDirty()
    {
        const float dssFloor = dssFrameFloorDbm;
        const bool geometryChanged =
            m_centerMhz != m_lastDetectCenter || m_bandwidthMhz != m_lastDetectBw
            || m_spectrumFrac != m_lastDetectFrac;
        const bool indicatorChanged =
            m_wnbActive != m_lastDetectWnb
            || m_wnbUpdating != m_lastDetectWnbUpdating
            || m_rfGainValue != m_lastDetectRfGain
            || m_wideActive != m_lastDetectWide;
        const bool dbmScaleChanged =
            m_refLevel != m_lastDetectRef || m_dynamicRange != m_lastDetectDyn
            || dssFloor != m_lastDetectDssFloor;
        if (geometryChanged || indicatorChanged || dbmScaleChanged) {
            if (geometryChanged) {
                markOverlayDirty("detect", false);
            } else if (indicatorChanged) {
                markStaticOverlayDirty("detect", false);
                if (dbmScaleChanged && m_showGrid) {
                    markBackgroundOverlayDirty("detect", false);
                }
            } else {
                markDbmScaleDirty("detect");
            }
            m_lastDetectCenter = m_centerMhz; m_lastDetectBw = m_bandwidthMhz;
            m_lastDetectRef = m_refLevel; m_lastDetectDyn = m_dynamicRange;
            m_lastDetectFrac = m_spectrumFrac;
            m_lastDetectWnb = m_wnbActive;
            m_lastDetectWnbUpdating = m_wnbUpdating;
            m_lastDetectRfGain = m_rfGainValue;
            m_lastDetectWide = m_wideActive;
            m_lastDetectDssFloor = dssFloor;
        }
    }

    auto* batch = r->nextResourceUpdateBatch();

    // Upload waterfall texture — full or incremental
    if (!m_waterfall.isNull()) {
        // Resize texture if needed — full re-upload
        if (m_waterfall.width() != m_wfGpuTexW || m_waterfall.height() != m_wfGpuTexH) {
            const int desiredWidth = m_waterfall.width();
            const int desiredHeight = m_waterfall.height();
            std::unique_ptr<QRhiTexture> colorTexture(r->newTexture(
                QRhiTexture::RGBA8, QSize(desiredWidth, desiredHeight)));
            std::unique_ptr<QRhiShaderResourceBindings> legacySrb(
                r->newShaderResourceBindings());
            bool legacyResizeReady = colorTexture->create();
            if (legacyResizeReady) {
                legacySrb->setBindings({
                    QRhiShaderResourceBinding::uniformBuffer(
                        0, QRhiShaderResourceBinding::FragmentStage, m_wfUbo),
                    QRhiShaderResourceBinding::sampledTexture(
                        1, QRhiShaderResourceBinding::FragmentStage,
                        colorTexture.get(), m_wfSampler),
                });
                legacyResizeReady = legacySrb->create();
            }

            const bool rowPipelineWasActive =
                m_wfPipelineMode == WaterfallPipelineMode::RowFrequencyFrames
                && m_wfFrameTexReady
                && m_wfSupplementalGpuTex != nullptr;
            std::unique_ptr<QRhiTexture> frameTexture;
            std::unique_ptr<QRhiTexture> supplementalTexture;
            std::unique_ptr<QRhiShaderResourceBindings> frameSrb;
            bool frameResizeReady = !rowPipelineWasActive;
            if (legacyResizeReady && rowPipelineWasActive) {
                frameTexture.reset(r->newTexture(
                    QRhiTexture::RGBA32F, QSize(1, desiredHeight)));
                supplementalTexture.reset(r->newTexture(
                    QRhiTexture::RGBA8,
                    QSize(desiredWidth, desiredHeight)));
                frameResizeReady = !waterfallFrameResizeFailureForced()
                    && frameTexture->create()
                    && supplementalTexture->create();
                if (frameResizeReady) {
                    frameSrb.reset(r->newShaderResourceBindings());
                    frameSrb->setBindings({
                        QRhiShaderResourceBinding::uniformBuffer(
                            0, QRhiShaderResourceBinding::FragmentStage,
                            m_wfUbo),
                        QRhiShaderResourceBinding::sampledTexture(
                            1, QRhiShaderResourceBinding::FragmentStage,
                            colorTexture.get(), m_wfSampler),
                        QRhiShaderResourceBinding::sampledTexture(
                            2, QRhiShaderResourceBinding::FragmentStage,
                            frameTexture.get(), m_wfFrameSampler),
                        QRhiShaderResourceBinding::sampledTexture(
                            3, QRhiShaderResourceBinding::FragmentStage,
                            supplementalTexture.get(), m_wfSampler),
                    });
                    frameResizeReady = frameSrb->create();
                }
            }

            if (!legacyResizeReady) {
                qCWarning(lcGui)
                    << "SpectrumWidget: waterfall resize transaction failed;"
                       " retaining the previous legacy texture";
            } else {
                QRhiTexture* oldColorTexture = m_wfGpuTex;
                QRhiShaderResourceBindings* oldLegacySrb = m_wfSrb;
                QRhiTexture* oldFrameTexture = m_wfFrameTex;
                QRhiTexture* oldSupplementalTexture =
                    m_wfSupplementalGpuTex;
                QRhiShaderResourceBindings* oldFrameSrb = m_wfFrameSrb;
                // The replaced resources may be the target of uploads already
                // queued on this frame's command buffer: initialize() runs in
                // the same render() call and uploads into them. The D3D11
                // backend keeps raw pointers in its command list and releases
                // on destroy, so they must outlive the frame (#6078).
                const auto releaseAfterFrame = [](QRhiResource* resource) {
                    if (resource) {
                        resource->deleteLater();
                    }
                };
                qDebug() << "SpectrumWidget: waterfall texture resized"
                         << m_wfGpuTexW << "x" << m_wfGpuTexH << "->"
                         << desiredWidth << "x" << desiredHeight
                         << "(old resources released after the frame)";
                m_wfGpuTex = colorTexture.release();
                m_wfSrb = legacySrb.release();
                m_wfGpuTexW = desiredWidth;
                m_wfGpuTexH = desiredHeight;
                m_wfTexFullUpload = true;

                if (rowPipelineWasActive && frameResizeReady) {
                    m_wfFrameTex = frameTexture.release();
                    m_wfSupplementalGpuTex =
                        supplementalTexture.release();
                    m_wfFrameSrb = frameSrb.release();
                    releaseAfterFrame(oldFrameSrb);
                    releaseAfterFrame(oldFrameTexture);
                    releaseAfterFrame(oldSupplementalTexture);
                    m_wfFrameTexDirty = true;
                } else if (rowPipelineWasActive) {
                    releaseWaterfallFramePipelineResources();
                    m_wfPipelineFallbackReason =
                        QStringLiteral("row texture resize transaction failed");
                    qCWarning(lcGui)
                        << "SpectrumWidget: using legacy waterfall pipeline:"
                        << m_wfPipelineFallbackReason;
                }
                releaseAfterFrame(oldLegacySrb);
                releaseAfterFrame(oldColorTexture);
            }
        }

        const bool waterfallTextureMatchesSource =
            m_waterfall.width() == m_wfGpuTexW
            && m_waterfall.height() == m_wfGpuTexH;
        const bool supplementalTextureReady =
            m_wfPipelineMode == WaterfallPipelineMode::RowFrequencyFrames
            && m_wfFrameTexReady
            && m_wfSupplementalGpuTex != nullptr
            && m_waterfallSupplemental.size() == m_waterfall.size();
        const bool waterfallValuePath =
            waterfallTextureMatchesSource && updateWaterfallValuePath();
        if (waterfallValuePath) {
            uploadWaterfallValueRows(batch);
        } else if (m_wfTexFullUpload && waterfallTextureMatchesSource) {
            // Full upload (init or resize)
            QImage rgba = m_waterfall.convertToFormat(QImage::Format_RGBA8888);
            QRhiTextureSubresourceUploadDescription desc(rgba);
            batch->uploadTexture(m_wfGpuTex, QRhiTextureUploadEntry(0, 0, desc));
            m_panStats.wfUploadBytes += static_cast<quint64>(rgba.sizeInBytes());
            if (supplementalTextureReady) {
                QImage supplementalRgba =
                    m_waterfallSupplemental.convertToFormat(
                        QImage::Format_RGBA8888);
                QRhiTextureSubresourceUploadDescription supplementalDesc(
                    supplementalRgba);
                batch->uploadTexture(
                    m_wfSupplementalGpuTex,
                    QRhiTextureUploadEntry(0, 0, supplementalDesc));
                m_panStats.wfUploadBytes += static_cast<quint64>(
                    supplementalRgba.sizeInBytes());
            }
            if (perfEnabled)
                PerfTelemetry::instance().recordGpuUpload(PerfTelemetry::GpuUploadKind::WaterfallFull);
            m_wfLastUploadedRow = m_wfWriteRow;
            m_wfTexFullUpload = false;
        } else if (waterfallTextureMatchesSource
                   && m_wfWriteRow != m_wfLastUploadedRow) {
            // Incremental upload — only the rows that changed since last frame
            const int texH = m_wfGpuTexH;
            int from = m_wfLastUploadedRow;
            int to = m_wfWriteRow;

            // Walk backwards from 'from' to 'to' (ring buffer decrements)
            // Upload each dirty row individually
            QRhiTextureUploadDescription uploadDesc;
            QVector<QRhiTextureUploadEntry> entries;
            QRhiTextureUploadDescription supplementalUploadDesc;
            QVector<QRhiTextureUploadEntry> supplementalEntries;

            int row = from;
            int maxRows = texH;  // safety cap
            while (row != to && maxRows-- > 0) {
                row = (row - 1 + texH) % texH;
                // Extract one scanline from the waterfall QImage, convert to RGBA8
                const uchar* srcLine = m_waterfall.constScanLine(row);
                QImage rowImg(reinterpret_cast<const uchar*>(srcLine),
                              m_wfGpuTexW, 1, m_waterfall.bytesPerLine(),
                              QImage::Format_RGB32);
                QImage rowRgba = rowImg.convertToFormat(QImage::Format_RGBA8888);

                QRhiTextureSubresourceUploadDescription desc(rowRgba);
                desc.setDestinationTopLeft(QPoint(0, row));
                entries.append(QRhiTextureUploadEntry(0, 0, desc));
                if (supplementalTextureReady) {
                    const uchar* supplementalSrcLine =
                        m_waterfallSupplemental.constScanLine(row);
                    QImage supplementalRowImage(
                        reinterpret_cast<const uchar*>(
                            supplementalSrcLine),
                        m_wfGpuTexW, 1,
                        m_waterfallSupplemental.bytesPerLine(),
                        QImage::Format_RGB32);
                    QImage supplementalRowRgba =
                        supplementalRowImage.convertToFormat(
                            QImage::Format_RGBA8888);
                    QRhiTextureSubresourceUploadDescription supplementalDesc(
                        supplementalRowRgba);
                    supplementalDesc.setDestinationTopLeft(QPoint(0, row));
                    supplementalEntries.append(
                        QRhiTextureUploadEntry(0, 0, supplementalDesc));
                }
            }

            if (!entries.isEmpty()) {
                uploadDesc.setEntries(entries.begin(), entries.end());
                batch->uploadTexture(m_wfGpuTex, uploadDesc);
                if (!supplementalEntries.isEmpty()) {
                    supplementalUploadDesc.setEntries(
                        supplementalEntries.begin(),
                        supplementalEntries.end());
                    batch->uploadTexture(
                        m_wfSupplementalGpuTex,
                        supplementalUploadDesc);
                }
                m_panStats.wfUploadBytes +=
                    static_cast<quint64>(
                        entries.size() + supplementalEntries.size())
                    * m_wfGpuTexW * 4;
                if (perfEnabled) {
                    PerfTelemetry::instance().recordGpuUpload(
                        PerfTelemetry::GpuUploadKind::WaterfallIncremental);
                }
            }
            m_wfLastUploadedRow = m_wfWriteRow;
        }

        const double maxReferenceDriftMhz = std::max(
            1.0, std::abs(m_bandwidthMhz) * 8.0);
        if (!std::isfinite(m_wfFrameReferenceCenterMhz)
            || std::abs(m_centerMhz - m_wfFrameReferenceCenterMhz)
                > maxReferenceDriftMhz) {
            m_wfFrameTexDirty = true;
        }
        if (waterfallTextureMatchesSource
            && m_wfPipelineMode == WaterfallPipelineMode::RowFrequencyFrames
            && m_wfFrameTexReady && m_wfFrameTexDirty) {
            m_wfValueWindowDirty = true;
            prepareWaterfallFrameUpload();
            QRhiTextureSubresourceUploadDescription frameDesc(
                m_wfFrameUpload.constData(),
                m_wfFrameUpload.size() * static_cast<int>(sizeof(float)));
            frameDesc.setSourceSize(QSize(1, m_wfGpuTexH));
            batch->uploadTexture(m_wfFrameTex,
                                 QRhiTextureUploadEntry(0, 0, frameDesc));
            m_panStats.wfUploadBytes += static_cast<quint64>(
                m_wfFrameUpload.size() * static_cast<int>(sizeof(float)));
            m_wfFrameTexDirty = false;
        }
        if (waterfallValuePath) {
            uploadWaterfallValueMapping(batch);
        }
    }

    // Update waterfall uniforms. Each row carries its own source frame, so new
    // radio rows can expose frequencies that were outside the drag-start view.
    const float scrollProgressRows = waterfallScrollProgressRows();
    const float scrollSampleOffsetUnit =
        m_waterfallScrollClock.isValid()
        ? AetherSDR::waterfallScrollSampleOffsetUnit(
              scrollProgressRows, m_waterfallScrollDistanceRows,
              m_wfGpuTexH)
        : 0.0f;
    float rowOffset = (m_wfGpuTexH > 0)
        ? static_cast<float>(m_wfWriteRow) / m_wfGpuTexH
        : 0.0f;
    const float waterfallTargetCenterOffsetMhz = static_cast<float>(
        m_centerMhz - m_wfFrameReferenceCenterMhz);
    // Effective (cropped) bandwidth -- matches mhzToX()/xToMhz() and the CPU
    // remap path (remapHistoryRowInto()'s curBwMhz), since the per-row frame
    // texture this shader reprojects against (m_wfFrameUpload, built from
    // m_wfHistoryRowBwMhz) is already stamped with the effective bandwidth
    // by pushWaterfallRow()'s explicit appendHistoryRow() call.
    const float waterfallTargetBandwidthMhz =
        static_cast<float>(effectiveBandwidthMhz());
    const float waterfallRowFrequencyFrames =
        waterfallRowFramesReady() ? 1.0f : 0.0f;
    const QRgb wfFloorRgb = waterfallFloorRgb();
    float uniforms[] = {
        rowOffset,
        waterfallTargetCenterOffsetMhz,
        waterfallTargetBandwidthMhz,
        waterfallRowFrequencyFrames,
        scrollSampleOffsetUnit,
        m_wfGpuTexH > 0 ? 1.0f / static_cast<float>(m_wfGpuTexH) : 0.0f,
        static_cast<float>(m_wfGpuTexH),
        0.0f,
        // floorColor -- the palette's t=0 colour, so the shader's "no data
        // here" exits match the CPU fills (waterfallFloorRgb()) instead of
        // hardcoding black. No-op for every preset that is #000000 at zero.
        static_cast<float>(qRed(wfFloorRgb)) / 255.0f,
        static_cast<float>(qGreen(wfFloorRgb)) / 255.0f,
        static_cast<float>(qBlue(wfFloorRgb)) / 255.0f,
        1.0f,
    };
    static_assert(sizeof(uniforms) == kWaterfallUboFloats * sizeof(float),
                  "waterfall UBO writer must match kWaterfallUboFloats, the "
                  "buffer allocs, and the .frag Uniforms blocks");
    batch->updateDynamicBuffer(m_wfUbo, 0, sizeof(uniforms), uniforms);

    // Every DSS row carries its own capture frame, matching the waterfall.
    // The shader maps all rows directly into this target without rebuilding or
    // destructively reprojecting the scrolling ring during a gesture.
    // Effective (cropped) bandwidth throughout -- every stored row is now
    // stamped with the effective bandwidth (appendDssWaterfallRow()'s cropped
    // bins + effectiveBandwidthMhz()), so the target frame the
    // shader reprojects those rows against has to match, same reasoning as
    // the 2D waterfall's waterfallTargetBandwidthMhz above.
    double dssTargetCenterMhz = m_centerMhz;
    double dssTargetBandwidthMhz = effectiveBandwidthMhz();
    if (m_frequencyPreviewActive
        && std::isfinite(m_frequencyPreviewTargetCenterMhz)
        && std::isfinite(m_frequencyPreviewTargetBandwidthMhz)
        && m_frequencyPreviewTargetBandwidthMhz > 0.0) {
        dssTargetCenterMhz = m_frequencyPreviewTargetCenterMhz;
        dssTargetBandwidthMhz = panEdgeCropActive()
            ? m_frequencyPreviewTargetBandwidthMhz * (1.0 - 2.0 * kEdgeTaperFraction)
            : m_frequencyPreviewTargetBandwidthMhz;
        ++m_frequencyPreviewPresentCount;
    }

    if (m_ovPreviewPipeline && m_ovPreviewSrb && m_ovPreviewUbo) {
        float overlayScale = 1.0f;
        float overlayOffset = 0.0f;
        float overlayPreview = 0.0f;
        const FrequencyPreviewTransform overlayTransform =
            frequencyPreviewTransform(
                FrequencyFrame{m_frequencyPreviewOverlayBaseCenterMhz,
                               panDisplayBandwidthMhz(m_frequencyPreviewOverlayBaseBandwidthMhz,
                                                      panEdgeCropActive())},
                FrequencyFrame{m_frequencyPreviewTargetCenterMhz,
                               panDisplayBandwidthMhz(m_frequencyPreviewTargetBandwidthMhz,
                                                      panEdgeCropActive())});
        if (m_frequencyPreviewActive && overlayTransform.valid) {
            overlayScale = static_cast<float>(overlayTransform.scale);
            overlayOffset = static_cast<float>(overlayTransform.offset);
            overlayPreview = 1.0f;
            ++m_frequencyPreviewOverlayTransformCount;
            ++m_panStats.previewOverlayTransforms;
        }

        const float logicalW = static_cast<float>(std::max(1, w));
        const float logicalH = static_cast<float>(std::max(1, h));
        const float previewUniforms[8] = {
            overlayScale,
            overlayOffset,
            overlayPreview,
            static_cast<float>(specContentW) / logicalW,
            static_cast<float>(specH) / logicalH,
            static_cast<float>(wfY) / logicalH,
            static_cast<float>(wfContentW) / logicalW,
            0.0f,
        };
        batch->updateDynamicBuffer(
            m_ovPreviewUbo, 0, sizeof(previewUniforms), previewUniforms);
    }

    // Render overlays — split into static (on state change) and dynamic (every frame)
    {
        // Resize overlay images if needed
        const qreal dpr = devicePixelRatioF();
        // Match the pinned QRhi color buffer exactly. The old width*dpr
        // truncation produced 1919-pixel RGBA textures at the fractional DPR
        // in #4319; pop-out recreated them and opening a slice uploaded into
        // them, reaching the same old-Intel D3D11 crash class as #4091.
        const QSize fullFramePx = fullFrameTextureSize();
        const int pw = fullFramePx.width();
        const int ph = fullFramePx.height();
        if (!resizePreview && m_overlayStatic.size() != QSize(pw, ph)) {
            m_overlayStatic = QImage(pw, ph, QImage::Format_RGBA8888_Premultiplied);
            m_overlayStatic.setDevicePixelRatio(dpr);
            m_overlayFrequency = QImage(
                pw, ph, QImage::Format_RGBA8888_Premultiplied);
            m_overlayFrequency.setDevicePixelRatio(dpr);
            m_ovGpuTex->setPixelSize(QSize(pw, ph));
            m_ovGpuTex->create();
            m_ovSrb->setBindings({
                QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, m_ovGpuTex, m_ovSampler),
            });
            m_ovSrb->create();
            m_ovFrequencyGpuTex->setPixelSize(QSize(pw, ph));
            m_ovFrequencyGpuTex->create();
            m_ovFrequencySrb->setBindings({
                QRhiShaderResourceBinding::sampledTexture(
                    1, QRhiShaderResourceBinding::FragmentStage,
                    m_ovFrequencyGpuTex, m_ovSampler),
            });
            m_ovFrequencySrb->create();
            if (m_ovPreviewSrb && m_ovPreviewUbo) {
                m_ovPreviewSrb->setBindings({
                    QRhiShaderResourceBinding::uniformBuffer(
                        0, QRhiShaderResourceBinding::FragmentStage,
                        m_ovPreviewUbo),
                    QRhiShaderResourceBinding::sampledTexture(
                        1, QRhiShaderResourceBinding::FragmentStage,
                        m_ovFrequencyGpuTex, m_ovSampler),
                });
                m_ovPreviewSrb->create();
            }
            // #3617 flag sprites are flag-sized (not panadapter-sized), so a
            // panadapter resize doesn't touch them — their quads just reposition.
            m_overlayStaticDirty = true;
            m_overlayFrequencyDirty = true;
            m_overlayBgDirty = true;
        }

        // Size m_bgGpuTex to specRect only (top spectrum area), not full widget
        // height: 2x2 for solid fill only, 1x logical specRect for bg image
        // without grid, and Retina specRect when crisp 1px grid lines are shown.
        const QSize desiredBgPx = [&]() -> QSize {
            if (!m_showGrid && m_bgImagePath.isEmpty()) {
                return QSize(2, 2);
            }
            if (!m_showGrid) {
                return evenAlignedRhiSize(specRect.size().expandedTo(QSize(2, 2)));
            }
            const int bw = std::max(2, static_cast<int>(std::ceil(specRect.width() * dpr)));
            const int bh = std::max(2, static_cast<int>(std::ceil(specRect.height() * dpr)));
            return evenAlignedRhiSize(QSize(bw, bh));
        }();
        if (!resizePreview && m_bgGpuTex && m_bgSrb && m_bgGpuTexSize != desiredBgPx) {
            m_overlayBg = QImage(desiredBgPx, QImage::Format_RGBA8888_Premultiplied);
            m_overlayBg.fill(Qt::transparent);
            m_bgGpuTex->setPixelSize(desiredBgPx);
            m_bgGpuTex->create();
            m_bgSrb->setBindings({
                QRhiShaderResourceBinding::sampledTexture(
                    1, QRhiShaderResourceBinding::FragmentStage,
                    m_bgGpuTex, m_ovSampler),
            });
            m_bgSrb->create();
            m_bgGpuTexSize = desiredBgPx;
            m_overlayBgDirty = true;
        }

        // panstats: time the bg + static QPainter repaints when either rebuilds.
        bool rebuildBgOverlay = m_overlayBgDirty && !resizePreview;
        bool rebuildStaticOverlay = m_overlayStaticDirty && !resizePreview;
        bool panStatsOvRebuild = rebuildStaticOverlay || rebuildBgOverlay;
        QElapsedTimer panStatsOvTimer;
        if (panStatsOvRebuild) {
            panStatsOvTimer.start();
        }

        // Keep the center frequency scale exact during the GPU preview without
        // repainting either full-pan overlay. This strip is typically only a
        // few dozen pixels tall; upload it directly into the screen-space
        // texture at the divider's destination row.
        const bool refreshFrequencyScalePreview =
            m_frequencyPreviewActive
            && m_frequencyScalePreviewNeedsUpload
            && !rebuildStaticOverlay
            && !resizePreview;
        if (refreshFrequencyScalePreview) {
            QElapsedTimer previewScaleTimer;
            previewScaleTimer.start();
            const int scaleBandH = DIVIDER_H + freqScaleH();
            const QSize scalePixelSize(
                pw, static_cast<int>(scaleBandH * dpr));
            if (m_frequencyScalePreviewImage.size() != scalePixelSize) {
                m_frequencyScalePreviewImage = QImage(
                    scalePixelSize,
                    QImage::Format_RGBA8888_Premultiplied);
                m_frequencyScalePreviewImage.setDevicePixelRatio(dpr);
            }
            m_frequencyScalePreviewImage.fill(Qt::transparent);
            {
                QPainter scalePainter(&m_frequencyScalePreviewImage);
                scalePainter.setRenderHint(QPainter::Antialiasing, false);
                scalePainter.fillRect(
                    0, 0, w, DIVIDER_H,
                    AetherSDR::ThemeManager::instance().color(
                        "color.background.2"));
                drawFreqScale(
                    scalePainter,
                    QRect(0, DIVIDER_H, w, freqScaleH()));
            }

            m_panStats.previewScalePaintUs += static_cast<quint64>(
                previewScaleTimer.nsecsElapsed() / 1000);
            ++m_panStats.previewScaleRefreshes;
            const quint64 previewBytes = static_cast<quint64>(
                m_frequencyScalePreviewImage.sizeInBytes());
            m_panStats.previewScaleUploadBytes += previewBytes;
            m_panStats.overlayUploadBytes += previewBytes;

            QRhiTextureSubresourceUploadDescription scaleDesc(
                m_frequencyScalePreviewImage);
            scaleDesc.setDestinationTopLeft(
                QPoint(0, static_cast<int>(specH * dpr)));
            batch->uploadTexture(
                m_ovGpuTex,
                QRhiTextureUploadEntry(0, 0, scaleDesc));
            if (perfEnabled) {
                PerfTelemetry::instance().recordGpuUpload(
                    PerfTelemetry::GpuUploadKind::Overlay);
            }
            m_frequencyScalePreviewNeedsUpload = false;
        }

        // Position flags before painting the cached off-screen indicators:
        // their rectangles must use the same frame's VFO geometry.
        // Live-flag selection stays outside this render callback.
        repositionVfoFlags(specRect);

        const QRect labelCoveragePx = SmartMtrLabelStrip::devicePixels(
            smartMtrLabelsCoverageRect(), dpr, m_overlayStatic.rect());
        // Empty-to-live and moved flags change the restore band's geometry.
        // The saved pre-label strip is no longer valid in that case.
        if (!resizePreview && !m_frequencyPreviewActive
            && labelCoveragePx != m_smartMtrLabelStripPx) {
            if (!m_overlayStaticDirty) {
                m_panStats.noteDirty("smartMtr");
            }
            m_overlayStaticDirty = true;
            // Off-screen pills and the SWR plot lay themselves out around the flags.
            m_overlayFrequencyDirty = true;
            if (!rebuildStaticOverlay) {
                rebuildStaticOverlay = true;
                if (!panStatsOvRebuild) {
                    panStatsOvRebuild = true;
                    panStatsOvTimer.start();
                }
            }
        }

        // Repaint the foreground with the same stacking order on full and
        // SmartMTR-only refreshes. The latter clips drawing to the changed
        // strip; it never composites labels over the cursor or dBm axis.
        const auto paintAboveSmartMtrLabels = [&](QPainter& p) {
            // The auto-SQL floor and squelch line are anchored to the 2D
            // dynamic-range y-axis, which doesn't map onto the 3D surface — only
            // the (frequency) x-axis carries over there. Suppress them in 3D.
            if (!is3D) {
                drawAutoSqlFloor(p, specRect);
                drawSquelchLine(p, specRect);
            }

            // WNB / RF gain / Prop forecast indicators (top-right of spectrum)
            {
                const bool showProp = m_propForecastVisible
                    && m_propKIndex >= 0
                    && m_propAIndex >= 0
                    && m_propSfi > 0;
                const bool showRfGain = shouldShowRfGainIndicator(
                    m_rfGainValue, m_rfGainNeutralValue);
                if (m_wnbActive || showRfGain || !m_preampIndicator.isEmpty()
                    || showProp || m_wideActive || !m_shownAntenna.isEmpty()) {
                    QFont indFont(p.font().family(), 14, QFont::Bold);
                    p.setFont(indFont);
                    const QColor indicatorColor(0xc8, 0xd8, 0xe8, 180);
                    const QColor wnbDimColor(0xc8, 0xd8, 0xe8, 84);
                    const QFontMetrics fm(indFont);
                    const int y = specRect.top() + fm.ascent() + 4;
                    const int rightEdge = specRect.right()
                        - std::max(DBM_STRIP_W, m_topRightReserve) - 8;
                    int x = rightEdge;
                    int leftEdge = rightEdge;
                    auto drawSegment = [&](const QString& text, const QColor& color) {
                        const int textWidth = fm.horizontalAdvance(text);
                        x -= textWidth;
                        leftEdge = x;
                        p.setPen(color);
                        p.drawText(x, y, text);
                        x -= 10;
                    };

                    if (m_wideActive) {
                        drawSegment(QStringLiteral("WIDE"), indicatorColor);
                    }
                    if (!m_shownAntenna.isEmpty()) {
                        drawSegment(m_shownAntenna, indicatorColor);
                    }
                    if (!m_preampIndicator.isEmpty()) {
                        drawSegment(m_preampIndicator, indicatorColor);
                    }
                    if (showRfGain) {
                        drawSegment(formatRfGainIndicator(
                                        m_rfGainValue, m_rfGainUnitSuffix),
                                    indicatorColor);
                    }
                    if (m_wnbActive) {
                        drawSegment(QStringLiteral("WNB"),
                                    m_wnbUpdating ? wnbDimColor : indicatorColor);
                    }
                    if (showProp) {
                        const QString propText = QString("K%1  A%2  SFI %3")
                            .arg(m_propKIndex, 0, 'f', 2)
                            .arg(m_propAIndex)
                            .arg(m_propSfi);
                        const int propW = fm.horizontalAdvance(propText);
                        x -= propW;
                        leftEdge = x;
                        p.setPen(indicatorColor);
                        p.drawText(x, y, propText);
                        m_propClickRect = QRect(x, y - fm.ascent(), propW, fm.height());
                    } else {
                        m_propClickRect = QRect();
                    }

                    // Bounding rect of the full strip — used to suppress
                    // single-click-to-tune when clicking on these indicators (#1564).
                    m_indicatorStripRect = QRect(leftEdge, y - fm.ascent(),
                                                 rightEdge - leftEdge,
                                                 fm.height());
                } else {
                    m_indicatorStripRect = QRect();
                }

                // MQTT device status overlay (#699)
                if (!m_mqttDisplayValues.isEmpty()) {
                    QFont mqttFont(p.font().family(), 12, QFont::Bold);
                    p.setFont(mqttFont);
                    p.setPen(AetherSDR::theme::withAlpha("color.accent.bright", 200));
                    const QFontMetrics fm2(mqttFont);
                    QString mqttLabel;
                    for (auto it = m_mqttDisplayValues.constBegin();
                         it != m_mqttDisplayValues.constEnd(); ++it) {
                        if (!mqttLabel.isEmpty()) { mqttLabel += QStringLiteral("   "); }
                        mqttLabel += it.key() + QStringLiteral(": ") + it.value();
                    }
                    int mx = specRect.right() - DBM_STRIP_W - 8 - fm2.horizontalAdvance(mqttLabel);
                    int my = specRect.top() + fm2.ascent() + 22;
                    p.drawText(mx, my, mqttLabel);
                }
            }

            // Cursor frequency label (#726)
            if (cursorReadoutShowing()) {
                double freqMhz = xToMhz(m_cursorPos.x());
                // Snap to the exact VFO frequency when hovering within 8 px of a slice
                // marker so the readout exactly matches the flag value (#1369).
                for (const auto& so : m_sliceOverlays) {
                    if (std::abs(m_cursorPos.x() - mhzToX(so.freqMhz)) <= 8) {
                        freqMhz = so.freqMhz;
                        break;
                    }
                }
                const QString label = QString::number(freqMhz, 'f', 6);
                QFont f = p.font();
                f.setPointSize(9);
                p.setFont(f);
                const QFontMetrics fm(f);
                const int tw = fm.horizontalAdvance(label) + 8;
                const int th = fm.height() + 4;
                int lx = m_cursorPos.x() + 12;
                // Flip at the content edge — the strip is opaque now (#3482).
                if (lx + tw > w - DBM_STRIP_W) lx = m_cursorPos.x() - tw - 4;
                int ly = m_cursorPos.y() - th - 4;
                if (ly < m_topInset) ly = m_cursorPos.y() + 16;
                p.fillRect(lx, ly, tw, th, AetherSDR::theme::withAlpha("color.background.0", 200));
                p.setPen(AetherSDR::ThemeManager::instance().color("color.text.primary"));
                p.drawText(lx + 4, ly + fm.ascent() + 2, label);
            }

            // Tune guide overlay (vertical line + frequency label)
            if (m_showTuneGuides && m_hoveredTnfId < 0 && m_tuneGuideVisible
                && m_cursorPos.x() >= 0 && m_cursorPos.y() >= 0) {
                const int cx = m_cursorPos.x();
                p.setPen(QPen(AetherSDR::ThemeManager::instance().color("color.text.label"), 1));
                p.drawLine(cx, 0, cx, h);

                const double freqMhz = xToMhz(cx);
                long long hz = static_cast<long long>(std::round(freqMhz * 1e6));
                int mhzPart = static_cast<int>(hz / 1000000);
                int khzPart = static_cast<int>((hz / 1000) % 1000);
                int hzPart  = static_cast<int>(hz % 1000);
                const QString label = QString("%1.%2.%3")
                    .arg(mhzPart)
                    .arg(khzPart, 3, 10, QChar('0'))
                    .arg(hzPart, 3, 10, QChar('0'));
                QFont f = p.font();
                f.setPointSize(12);
                p.setFont(f);
                const QFontMetrics fm(f);
                const int tw = fm.horizontalAdvance(label) + 8;
                const int th = fm.height() + 4;
                int lx = cx + 12;
                if (lx + tw > w - DBM_STRIP_W) { lx = cx - tw - 4; }  // content edge (#3482)
                int ly = m_cursorPos.y() - th - 4;
                if (ly < m_topInset) { ly = m_cursorPos.y() + 16; }
                p.fillRect(lx, ly, tw, th, AetherSDR::theme::withAlpha("color.background.0", 200));
                p.setPen(AetherSDR::ThemeManager::instance().color("color.text.primary"));
                p.drawText(lx + 4, ly + fm.ascent() + 2, label);
            }

            drawConnectionAnimation(p, specRect);
            // dBm strip: both render modes use a readable full-height amplitude
            // reference; the 3D surface itself is perspective-foreshortened.
            if (is3D) {
                drawDbmScale3D(p, specRect, dssFrameFloorDbm);
            } else {
                drawDbmScale(p, specRect);
            }
            drawTimeScale(p, wfRect);
        };

        // Background-image layer — kept separate from the static overlay so
        // it can render BELOW the FFT trace (parity with software paint).
        // Rebuilt only when m_overlayBgDirty is set and sized to specRect only.
        if (rebuildBgOverlay && m_bgGpuTex) {
            if (m_overlayBg.size() != m_bgGpuTexSize) {
                m_overlayBg = QImage(m_bgGpuTexSize, QImage::Format_RGBA8888_Premultiplied);
            }
            m_overlayBg.fill(m_bgFillColor);
            if (m_showGrid) {
                m_overlayBg.setDevicePixelRatio(dpr);
                QPainter bp(&m_overlayBg);
                bp.setRenderHint(QPainter::Antialiasing, false);
                if (!m_bgImagePath.isEmpty()) {
                    const QImage& scaledBg = scaledBackground(specRect.size());
                    if (!scaledBg.isNull()) {
                        bp.setOpacity(1.0 - m_bgOpacity / 100.0);
                        bp.drawImage(specRect.topLeft(), scaledBg);
                    }
                }
                bp.setOpacity(1.0);
                drawGrid(bp, specRect);
            } else if (!m_bgImagePath.isEmpty()) {
                m_overlayBg.setDevicePixelRatio(1.0);
                const QImage& scaledBg = scaledBackground(m_bgGpuTexSize);
                if (!scaledBg.isNull()) {
                    QPainter bp(&m_overlayBg);
                    bp.setRenderHint(QPainter::Antialiasing, false);
                    bp.setOpacity(1.0 - m_bgOpacity / 100.0);
                    bp.drawImage(QPoint(0, 0), scaledBg);
                }
            } else {
                m_overlayBg.setDevicePixelRatio(1.0);
            }
            m_overlayBgDirty = false;
            m_overlayBgNeedsUpload = true;
        }

        // Frequency-anchored markers live in their own texture so the preview
        // shader can move them without distorting chrome, and so spot/slice
        // updates repaint and upload only this layer.
        const bool rebuildFrequencyOverlay = m_overlayFrequencyDirty && !resizePreview;
        const bool frequencyLayerOnly = !rebuildStaticOverlay && rebuildFrequencyOverlay;
        QElapsedTimer frequencyLayerTimer;
        if (frequencyLayerOnly) {
            frequencyLayerTimer.start();
        }
        if (rebuildFrequencyOverlay) {
            m_overlayFrequency.fill(Qt::transparent);
            QPainter frequencyPainter(&m_overlayFrequency);
            frequencyPainter.setRenderHint(QPainter::Antialiasing, false);

            if (m_bandPlanFontSize > 0) {
                drawBandPlan(frequencyPainter, specRect);
            }
            drawTnfMarkers(frequencyPainter, specRect, wfRect);
            if ((m_showSpots || m_showSHistory || m_showSHistoryQrm) && m_spotMarkersOnPan) {
                drawSpotMarkers(frequencyPainter, specRect);
            }
            drawSwrSweep(frequencyPainter, specRect);
            drawSliceMarkers(frequencyPainter, specRect, wfRect);
            drawWsjtxMarkers(frequencyPainter, specRect, wfRect);
            drawOffScreenSlices(frequencyPainter, specRect);
            frequencyPainter.end();
            m_overlayFrequencyDirty = false;
            m_overlayFrequencyNeedsUpload = true;
        }
        if (frequencyLayerOnly) {
            ++m_panStats.overlayFrequencyRebuilds;
            m_panStats.overlayFrequencyRebuildUs += static_cast<quint64>(
                frequencyLayerTimer.nsecsElapsed() / 1000);
        }

        // Handle dBm-scale-only updates (e.g. noise-floor auto-leveling):
        // repaint and upload only the opaque 32px right-hand dBm strip when
        // aligned to device pixels, falling back to a static rebuild otherwise.
        if (m_dbmScaleDirty && !rebuildStaticOverlay && !resizePreview) {
            const QRect dbmLogical(
                specRect.right() - DBM_STRIP_W + 1, specRect.top(),
                DBM_STRIP_W, specRect.height());
            const bool pixelAligned =
                std::abs(dbmLogical.left() * dpr - std::round(dbmLogical.left() * dpr)) < 1.0e-4
                && std::abs(dbmLogical.height() * dpr - std::round(dbmLogical.height() * dpr)) < 1.0e-4;
            const QRect dbmPx = SmartMtrLabelStrip::devicePixels(
                dbmLogical, dpr, QRect(0, 0, pw, ph));
            if (!m_connectionAnimationVisible && pixelAligned && !dbmPx.isEmpty()) {
                QImage dbmStrip(dbmPx.size(), QImage::Format_RGBA8888_Premultiplied);
                dbmStrip.setDevicePixelRatio(dpr);
                dbmStrip.fill(Qt::transparent);
                {
                    QPainter dp(&dbmStrip);
                    dp.setRenderHint(QPainter::Antialiasing, false);
                    dp.translate(-static_cast<qreal>(dbmPx.left()) / dpr,
                                 -static_cast<qreal>(dbmPx.top()) / dpr);
                    if (is3D) {
                        drawDbmScale3D(dp, specRect, dssFrameFloorDbm);
                    } else {
                        drawDbmScale(dp, specRect);
                    }
                }
                QRhiTextureSubresourceUploadDescription dbmDesc(dbmStrip);
                dbmDesc.setDestinationTopLeft(dbmPx.topLeft());
                batch->uploadTexture(
                    m_ovGpuTex, QRhiTextureUploadEntry(0, 0, dbmDesc));
                m_panStats.overlayUploadBytes += static_cast<quint64>(dbmStrip.sizeInBytes());
                if (perfEnabled) {
                    PerfTelemetry::instance().recordGpuUpload(
                        PerfTelemetry::GpuUploadKind::Overlay);
                }
                m_dbmScaleDirty = false;
            } else {
                m_overlayStaticDirty = true;
                rebuildStaticOverlay = true;
                if (!panStatsOvRebuild) {
                    panStatsOvRebuild = true;
                    panStatsOvTimer.start();
                }
            }
        }

        if (rebuildStaticOverlay) {
            m_overlayStatic.fill(Qt::transparent);
            QPainter p(&m_overlayStatic);
            p.setRenderHint(QPainter::Antialiasing, false);

            // Edge crop (panEdgeCropActive()) happens upstream now, at the
            // bin/coordinate level (croppedBinsForDisplay(), and
            // mhzToX()/xToMhz()'s effectiveBandwidthMhz()) rather than as a
            // post-render overlay here -- see kEdgeTaperFraction's own comment
            // for why. The trace and waterfall content fills
            // specContentW/wfContentW edge to edge, with no cropped margin
            // left to paint over.

            // Divider bar
            p.fillRect(0, specH, w, DIVIDER_H, AetherSDR::ThemeManager::instance().color("color.background.2"));
            drawFreqScale(p, QRect(0, specH + DIVIDER_H, w, freqScaleH()));

            // Save the pixels underneath the value labels before painting
            // them. Subsequent chrome must cover the labels in the same order
            // as the software renderer, including cursor and dBm readouts.
            m_smartMtrLabelStripPx = labelCoveragePx;
            m_smartMtrLabelBaseStrip = labelCoveragePx.isEmpty()
                ? QImage{} : m_overlayStatic.copy(labelCoveragePx);
            drawSmartMtrValueLabels(p);
            paintAboveSmartMtrLabels(p);
            p.end();
            m_smartMtrLabelsDirty = false;
            m_dbmScaleDirty = false;
            m_overlayStaticDirty = false;
            m_overlayNeedsUpload = true;
            m_frequencyScalePreviewNeedsUpload = false;
        }

        if (panStatsOvRebuild) {
            m_panStats.overlayRebuilds++;
            m_panStats.overlayRebuildUs +=
                static_cast<quint64>(panStatsOvTimer.nsecsElapsed() / 1000);
        }

        // Between connection-animation ticks the strip would show a newer
        // animation phase than the rest of the overlay; the next tick's full
        // rebuild picks up the pending labels instead.
        if (m_smartMtrLabelsDirty && !rebuildStaticOverlay && !resizePreview
            && !m_overlayNeedsUpload && !m_connectionAnimationVisible) {
            // A band that no longer matches the saved strip (it moved during a
            // frequency preview) needs a full rebuild; a preview's commit does
            // that rebuild, so do not schedule frames for it meanwhile.
            const bool repainted = labelCoveragePx == m_smartMtrLabelStripPx
                && SmartMtrLabelStrip::repaint(
                    m_overlayStatic, m_smartMtrLabelBaseStrip,
                    m_smartMtrLabelStripPx, dpr, [&](QPainter& labelsPainter) {
                        drawSmartMtrValueLabels(labelsPainter);
                        paintAboveSmartMtrLabels(labelsPainter);
                    });
            if (!repainted) {
                markStaticOverlayDirty("smartMtr", !m_frequencyPreviewActive);
            } else {
                m_panStats.noteDirty("smartMtrStrip");
                const QImage changedPixels =
                    m_overlayStatic.copy(m_smartMtrLabelStripPx);
                QRhiTextureSubresourceUploadDescription labelsDesc(changedPixels);
                labelsDesc.setDestinationTopLeft(m_smartMtrLabelStripPx.topLeft());
                batch->uploadTexture(
                    m_ovGpuTex, QRhiTextureUploadEntry(0, 0, labelsDesc));
                m_panStats.overlayUploadBytes +=
                    static_cast<quint64>(changedPixels.sizeInBytes());
                if (perfEnabled) {
                    PerfTelemetry::instance().recordGpuUpload(
                        PerfTelemetry::GpuUploadKind::Overlay);
                }
                m_smartMtrLabelsDirty = false;
            }
        }

        // Upload overlay texture only when content changed
        if (m_overlayNeedsUpload && !resizePreview) {
            QRhiTextureSubresourceUploadDescription ovDesc(m_overlayStatic);
            batch->uploadTexture(m_ovGpuTex, QRhiTextureUploadEntry(0, 0, ovDesc));
            m_panStats.overlayUploadBytes += static_cast<quint64>(m_overlayStatic.sizeInBytes());
            if (perfEnabled)
                PerfTelemetry::instance().recordGpuUpload(PerfTelemetry::GpuUploadKind::Overlay);
            m_overlayNeedsUpload = false;
        }
        if (m_overlayFrequencyNeedsUpload && !resizePreview) {
            QRhiTextureSubresourceUploadDescription frequencyDesc(
                m_overlayFrequency);
            batch->uploadTexture(
                m_ovFrequencyGpuTex,
                QRhiTextureUploadEntry(0, 0, frequencyDesc));
            m_panStats.overlayUploadBytes += static_cast<quint64>(
                m_overlayFrequency.sizeInBytes());
            if (perfEnabled) {
                PerfTelemetry::instance().recordGpuUpload(
                    PerfTelemetry::GpuUploadKind::Overlay);
            }
            m_overlayFrequencyNeedsUpload = false;
        }
        if (m_overlayBgNeedsUpload && !resizePreview) {
            QRhiTextureSubresourceUploadDescription bgDesc(m_overlayBg);
            batch->uploadTexture(m_bgGpuTex, QRhiTextureUploadEntry(0, 0, bgDesc));
            m_panStats.overlayUploadBytes += static_cast<quint64>(m_overlayBg.sizeInBytes());
            if (perfEnabled)
                PerfTelemetry::instance().recordGpuUpload(PerfTelemetry::GpuUploadKind::Overlay);
            m_overlayBgNeedsUpload = false;
        }

        // 3DSS GPU resources are lazily allocated in Mode3D and released when
        // switching back to Mode2D so 2D mode pays zero for 3DSS VBOs/textures.
        if (!is3D) {
            if (m_dssMeshInitAttempted || m_dssMeshFillPipeline || m_dssMeshVbo
                || m_dssGpuTex || m_dssDepthVbo) {
                releaseDssGpuResources();
            }
        } else {
            applyDssStyle(m_dss);
            if (m_dssMeshReady && (m_dssMeshCols != m_dss.cols()
                                   || m_dssMeshRows != m_dss.visibleRows())) {
                releaseDssGpuResources();
            }
            if (!m_dssMeshInitAttempted) {
                ensureDssMeshPipeline(batch);
                applyDssStyle(m_dss);  // the fallback uses fewer columns
            }
        }

        // 3DSS surface texture — 3D mode only, rebuilt/uploaded only when the
        // cached surface actually changed (generation bump). Rendered at a
        // CAPPED resolution (the surface is intrinsically 56x256, so a smaller
        // texture is visually free via the Linear overlay sampler) and stretched
        // to the specRect viewport. This keeps the per-frame QPainter rebuild and
        // texture upload an order of magnitude cheaper than a full-widget image.
        if (is3D && m_dssMeshReady) {
            // GPU mesh path: keep the palette LUT current, upload every height
            // row pushed since the last frame into the ring texture, and refresh
            // the uniforms. Geometry is static — pan/zoom rebuild nothing.
            const float floorDbm = dssFrameFloorDbm;
            const float rangeDb  = std::round(dssSpanDb() * 2.0f) / 2.0f;
            uploadDssPaletteLut(batch, floorDbm, rangeDb);

            const int cols = m_dss.cols();
            const int rows = m_dss.rows();
            const int head = m_dss.headRing();
            const int valid = m_dss.rowCount();
            const quint64 rowGeneration = m_dss.rowGeneration();
            std::array<float, DssRenderer::kMaxCols> softRow;
            std::array<float, DssRenderer::kMaxCols> softSupplementalRow;
            const auto dssUploadRow = [&](int ring, bool supplemental) {
                const int age = (ring - head + rows) % rows;
                if (!m_dssSmoothSurface || age >= valid) {
                    return supplemental ? m_dss.rowSupplementalDataRing(ring)
                                        : m_dss.rowDataRing(ring);
                }
                auto& soft = supplemental ? softSupplementalRow : softRow;
                m_dss.softenedRow(age, soft.data(), supplemental);
                return static_cast<const float*>(soft.data());
            };
            // Catch-up upload: pushRow runs per FFT block (often faster than
            // vsync), so the ring head can advance by >1 between frames. Small
            // catch-ups upload only changed ring slots; large catch-ups refresh the
            // full height texture in one entry to avoid many per-row uploads right
            // when the GUI is already behind.
            if (valid > 0 && rowGeneration != m_dssMeshRowGenUploaded) {
                static_assert(DssRenderer::kMaxCols <= 65536,
                              "qfloat16 row fits a texture width");
                const quint64 rowsSinceUpload =
                    (m_dssMeshRowGenUploaded == ~0ull
                     || rowGeneration < m_dssMeshRowGenUploaded)
                    ? static_cast<quint64>(valid)
                    : rowGeneration - m_dssMeshRowGenUploaded;
                int newRows = (m_dssMeshHeadUploaded < 0
                               || rowsSinceUpload >= static_cast<quint64>(rows))
                    ? valid
                    : static_cast<int>(rowsSinceUpload);
                newRows = std::clamp(newRows, 0, valid);
                if (newRows > kDssMaxIncrementalUploadRows) {
                    constexpr int kChannels = 4;
                    const int rowBytes =
                        cols * kChannels * int(sizeof(qfloat16));
                    m_dssTextureScratch.resize(rows * rowBytes);
                    char* textureData = m_dssTextureScratch.data();
                    for (int ring = 0; ring < rows; ++ring) {
                        qfloat16* dst = reinterpret_cast<qfloat16*>(textureData + ring * rowBytes);
                        const float* srcRow = dssUploadRow(ring, false);
                        const quint8* coverage = m_dss.rowCoverageRing(ring);
                        const float* supplemental =
                            dssUploadRow(ring, true);
                        const quint8* supplementalCoverage =
                            m_dss.rowSupplementalCoverageRing(ring);
                        for (int c = 0; c < cols; ++c) {
                            dst[c * kChannels] = qfloat16(srcRow[c]);
                            dst[c * kChannels + 1] =
                                qfloat16(coverage[c] != 0 ? 1.0f : 0.0f);
                            dst[c * kChannels + 2] =
                                qfloat16(supplemental[c]);
                            dst[c * kChannels + 3] = qfloat16(
                                supplementalCoverage[c] != 0 ? 1.0f : 0.0f);
                        }
                    }
                    QRhiTextureSubresourceUploadDescription fullDesc;
                    fullDesc.setData(m_dssTextureScratch);
                    fullDesc.setSourceSize(QSize(cols, rows));
                    batch->uploadTexture(m_dssHeightTex, QRhiTextureUploadEntry(0, 0, fullDesc));
                    if (perfEnabled) {
                        PerfTelemetry::instance().recordGpuUpload(
                            PerfTelemetry::GpuUploadKind::Overlay);
                    }
                } else {
                    QVarLengthArray<QRhiTextureUploadEntry, kDssMaxIncrementalUploadRows> entries;
                    constexpr int kChannels = 4;
                    m_dssRowScratch.resize(
                        cols * kChannels * int(sizeof(qfloat16)));
                    for (int n = 0; n < newRows; ++n) {
                        const int ring = (head + n) % rows;  // head..head+newRows-1
                        const float* srcRow = dssUploadRow(ring, false);
                        const quint8* coverage = m_dss.rowCoverageRing(ring);
                        const float* supplemental =
                            dssUploadRow(ring, true);
                        const quint8* supplementalCoverage =
                            m_dss.rowSupplementalCoverageRing(ring);
                        qfloat16* dst = reinterpret_cast<qfloat16*>(m_dssRowScratch.data());
                        for (int c = 0; c < cols; ++c) {
                            dst[c * kChannels] = qfloat16(srcRow[c]);
                            dst[c * kChannels + 1] =
                                qfloat16(coverage[c] != 0 ? 1.0f : 0.0f);
                            dst[c * kChannels + 2] =
                                qfloat16(supplemental[c]);
                            dst[c * kChannels + 3] = qfloat16(
                                supplementalCoverage[c] != 0 ? 1.0f : 0.0f);
                        }
                        QRhiTextureSubresourceUploadDescription rowDesc;
                        rowDesc.setData(m_dssRowScratch);  // descriptor keeps the bytes alive
                        rowDesc.setSourceSize(QSize(cols, 1));
                        rowDesc.setDestinationTopLeft(QPoint(0, ring));
                        entries.append(QRhiTextureUploadEntry(0, 0, rowDesc));
                    }
                    if (!entries.isEmpty()) {
                        QRhiTextureUploadDescription desc;
                        desc.setEntries(entries.cbegin(), entries.cend());
                        batch->uploadTexture(m_dssHeightTex, desc);
                        if (perfEnabled) {
                            PerfTelemetry::instance().recordGpuUpload(
                                PerfTelemetry::GpuUploadKind::Overlay);
                        }
                    }
                }
                m_dssMeshHeadUploaded = head;
                m_dssMeshRowGenUploaded = rowGeneration;
            }

            // rowOffset carries a half-texel so the shader (texY = fract(rowOffset
            // + v), v = rr/rows) samples row (head+rr) CENTRES, not boundaries —
            // avoids Nearest off-by-one. Column centring uses texCols in the shader.
            const float rowOffset = rows > 0
                ? (static_cast<float>(head) + 0.5f) / static_cast<float>(rows)
                : 0.0f;
            const float dssScrollProgressRows =
                m_waterfallScrollClock.isValid()
                ? scrollProgressRows
                : m_waterfallScrollDistanceRows;
            // Scalar UBO prefix as a deduced-size array so a dropped or added
            // field is a COMPILE error here, not a silently zero-filled uniform.
            // A bare std::array<float, kDssMeshUboFloats>{…} sized to the whole
            // UBO would swallow a short initializer list (breaking e.g. preview
            // zoom/pan) without complaint; the shadow descriptors are filled
            // separately below.
            // Overhang the near rows past the plot edges by as much as the
            // offscreen spectrum supports, easing so a zoom or a stream switch
            // can't snap the silhouette. See dss_mesh.vert's rowSpanFactor.
            {
                const float target =
                    dssRowSpanTarget(dssTargetBandwidthMhz);
                constexpr float kRowSpanAlpha = 0.12f;
                m_dssRowSpanFactor += kRowSpanAlpha
                    * (target - m_dssRowSpanFactor);
                if (std::abs(target - m_dssRowSpanFactor) < 0.002f) {
                    m_dssRowSpanFactor = target;
                } else {
                    // The ease advances one step per PRESENTED frame, so it has
                    // to keep its own frames coming. Without this it stalls
                    // wherever the last repaint left it whenever nothing else is
                    // driving the pane — an idle or disconnected stream leaves
                    // the slider reading 100 over a half-widened surface.
                    coalescedUpdate();
                }
            }
            constexpr int kDssMeshScalarFields = 28;  // through the bgFill vec4
            const float depthSpan = DssRenderer::depthSpanForTilt(m_dssTiltPct);
            const float backDepth = DssRenderer::depthForRows(
                static_cast<float>(m_dssMeshRows) / DssRenderer::kVisibleRows, depthSpan);
            const float uboScalars[] = {
                rowOffset,
                floorDbm, rangeDb, m_dssZCurve,
                DssRenderer::kBackWidthFrac, depthSpan,
                DssRenderer::maxRidgeFrac(depthSpan, backDepth), DssRenderer::kHaze,
                static_cast<float>(cols),
                static_cast<float>(dssTargetBandwidthMhz),
                0.0f, 1.0f,
                dssScrollProgressRows,
                static_cast<float>(rows), m_waterfallScrollDistanceRows,
                std::min(rangeDb, DssRenderer::kColorSpanDb),
                static_cast<float>(valid),
                static_cast<float>(m_dssMeshRows),
                static_cast<float>(specContentW * dpr),
                static_cast<float>(specRect.height() * dpr),
                m_dssRowSpanFactor,
                static_cast<float>(DssRenderer::meshColumns(cols)),
                DssRenderer::depthTail(depthSpan), backDepth,
                static_cast<float>(m_bgFillColor.redF()),
                static_cast<float>(m_bgFillColor.greenF()),
                static_cast<float>(m_bgFillColor.blueF()),
                1.0f,                                         // bgFill vec4
            };
            static_assert(std::size(uboScalars) == kDssMeshScalarFields,
                "a missed field here is a compile error, not silent garbage");
            std::array<float, kDssMeshUboFloats> ubo{};
            std::copy(std::begin(uboScalars), std::end(uboScalars),
                      ubo.begin());

            // Slice shadows are decals evaluated by the DSS shader itself.
            // Because the mask modifies the existing curtain/ridge fragments,
            // it cannot hover above or cut through the rendered surface.
            constexpr int kShadowBandsOffset = 28;
            static_assert(kShadowBandsOffset == kDssMeshScalarFields,
                "shadow descriptors must begin right after the scalar prefix");
            constexpr int kShadowStylesOffset =
                kShadowBandsOffset + kDssMeshShadowSlices * 4;
            constexpr int kShadowMetaOffset =
                kShadowStylesOffset + kDssMeshShadowSlices * 4;
            const double shadowCenterMhz = dssTargetCenterMhz;
            const double shadowBandwidthMhz = dssTargetBandwidthMhz;
            const double shadowStartMhz =
                shadowCenterMhz - shadowBandwidthMhz * 0.5;
            const double shadowEndMhz =
                shadowCenterMhz + shadowBandwidthMhz * 0.5;
            int shadowCount = 0;
            // A widened row covers frequencies outside the on-screen viewport,
            // so slice decals now live on [-margin, 1+margin] in target-frame
            // units rather than [0,1]. margin is 0 at span 1.0, which restores
            // the old clamps exactly.
            const float shadowUnitMargin =
                (m_dssRowSpanFactor - 1.0f) * 0.5f;
            const float shadowUnitLow = -shadowUnitMargin;
            const float shadowUnitHigh = 1.0f + shadowUnitMargin;
            const auto unitForShadowMhz = [&](double mhz) {
                return static_cast<float>(
                    (mhz - shadowStartMhz) / shadowBandwidthMhz);
            };
            // One shadow descriptor slot carries one passband band plus one
            // marker cue (dss_mesh.frag). A band-less slot (bandAlpha 0) is a
            // pure cue; a cue-less slot (cueAlpha 0) is a pure passband.
            const auto writeShadowSlot = [&](float low, float high,
                                             bool bandVisible, float cueCenter,
                                             const QColor& cueColor,
                                             bool cueVisible, bool active) {
                if (shadowCount >= kDssMeshShadowSlices) {
                    return false;
                }
                const int bandBase = kShadowBandsOffset + shadowCount * 4;
                ubo.at(bandBase) =
                    std::clamp(low, shadowUnitLow, shadowUnitHigh);
                ubo.at(bandBase + 1) =
                    std::clamp(high, shadowUnitLow, shadowUnitHigh);
                ubo.at(bandBase + 2) =
                    std::clamp(cueCenter, shadowUnitLow, shadowUnitHigh);
                ubo.at(bandBase + 3) =
                    bandVisible ? (active ? 0.42f : 0.17f) : 0.0f;
                const int styleBase = kShadowStylesOffset + shadowCount * 4;
                ubo.at(styleBase) = static_cast<float>(cueColor.redF());
                ubo.at(styleBase + 1) = static_cast<float>(cueColor.greenF());
                ubo.at(styleBase + 2) = static_cast<float>(cueColor.blueF());
                ubo.at(styleBase + 3) =
                    cueVisible ? (active ? 0.36f : 0.11f) : 0.0f;
                ++shadowCount;
                return true;
            };
            // Match drawSliceMarkers / the CPU 3D fallback: the passband band
            // and marker cue(s) are placed independently (an off-screen passband
            // must not drop an on-screen cue, and vice versa); RTTY draws a
            // mark+space pair rather than a carrier cue; markerWidth == 0 draws
            // the passband with no cue at all.
            const auto appendShadow = [&](const SliceOverlay& so) {
                const double shadowMarginMhz =
                    static_cast<double>(shadowUnitMargin) * shadowBandwidthMhz;
                if (shadowCount >= kDssMeshShadowSlices
                    || !std::isfinite(shadowBandwidthMhz)
                    || shadowBandwidthMhz <= 0.0
                    || so.freqMhz < shadowStartMhz - shadowMarginMhz
                    || so.freqMhz > shadowEndMhz + shadowMarginMhz) {
                    return;
                }
                float low = unitForShadowMhz(
                    so.freqMhz + so.filterLowHz / 1.0e6);
                float high = unitForShadowMhz(
                    so.freqMhz + so.filterHighHz / 1.0e6);
                if (low > high) {
                    std::swap(low, high);
                }
                const bool bandVisible =
                    !(high < shadowUnitLow || low > shadowUnitHigh);

                struct ShadowCue { float center; QColor color; };
                std::array<ShadowCue, 2> cues;
                int cueCount = 0;
                // RTTY keeps its exclusive mark/space pair — the RF frequency
                // IS the mark, so a carrier cue would be coincident with it and
                // would spend a third descriptor against kDssMeshShadowSlices
                // for no visible gain. DIGL now falls through to the carrier
                // cue instead of being treated as RTTY (#5097).
                if (drawsRttyToneCues(so.mode, so.rttyMarkRelative)) {
                    // RTTY: RF_frequency IS the mark (radio applies IF shift).
                    const double markMhz = so.freqMhz;
                    const double spaceMhz = markMhz - so.rttyShift / 1.0e6;
                    // REV swaps the colors, not the lines (#7408).
                    const bool swapped = so.isActive && m_rttyToneCuesSwapped;
                    cues[cueCount++] = {unitForShadowMhz(markMhz),
                        AetherSDR::ThemeManager::instance().color(
                            swapped ? "color.accent.danger" : "color.accent.success")};
                    cues[cueCount++] = {unitForShadowMhz(spaceMhz),
                        AetherSDR::ThemeManager::instance().color(
                            swapped ? "color.accent.success" : "color.accent.danger")};
                } else if (so.markerWidth > 0) {
                    cues[cueCount++] = {unitForShadowMhz(so.freqMhz),
                                        sliceColorForOverlay(so)};
                }

                // Cull each cue by its own position, matching appendLine.
                std::array<ShadowCue, 2> visible;
                int visibleCount = 0;
                for (int i = 0; i < cueCount; ++i) {
                    if (cues[i].center >= shadowUnitLow
                        && cues[i].center <= shadowUnitHigh) {
                        visible[visibleCount++] = cues[i];
                    }
                }

                if (!bandVisible && visibleCount == 0) {
                    return;
                }
                if (visibleCount == 0) {
                    // Passband only (markerWidth == 0, or all cues off-screen).
                    writeShadowSlot(low, high, bandVisible,
                                    (low + high) * 0.5f,
                                    sliceColorForOverlay(so), false,
                                    so.isActive);
                    return;
                }
                // First cue shares the passband slot; extra cues (RTTY space)
                // take band-less slots until the descriptor budget is spent.
                writeShadowSlot(low, high, bandVisible, visible[0].center,
                                visible[0].color, true, so.isActive);
                for (int i = 1; i < visibleCount; ++i) {
                    if (!writeShadowSlot(0.0f, 0.0f, false, visible[i].center,
                                         visible[i].color, true, so.isActive)) {
                        break;
                    }
                }
            };
            // Only compute shadow descriptors when the effect is on; otherwise
            // the loops are wasted per-frame work (the shader discards them via
            // shadowMeta.y anyway).
            if (m_threeDSliceDepth) {
                for (const SliceOverlay& so : m_sliceOverlays) {
                    if (!so.isActive) {
                        appendShadow(so);
                    }
                }
                for (const SliceOverlay& so : m_sliceOverlays) {
                    if (so.isActive) {
                        appendShadow(so);
                    }
                }
            }
            ubo.at(kShadowMetaOffset) = static_cast<float>(shadowCount);
            ubo.at(kShadowMetaOffset + 1) =
                m_threeDSliceDepth ? 1.0f : 0.0f;
            ubo.at(kShadowMetaOffset + 2) =
                static_cast<float>(specContentW);

            constexpr int kDssRowFramesOffset = kShadowMetaOffset + 4;
            for (int age = 0; age < rows; ++age) {
                double rowCenterMhz = m_dss.rowCenterMhzAtAge(age);
                double rowBandwidthMhz = m_dss.rowBandwidthMhzAtAge(age);
                if (!std::isfinite(rowCenterMhz)
                    || !std::isfinite(rowBandwidthMhz)
                    || rowCenterMhz <= 0.0 || rowBandwidthMhz <= 0.0) {
                    rowCenterMhz = dssTargetCenterMhz;
                    rowBandwidthMhz = dssTargetBandwidthMhz;
                }
                const int frameBase = kDssRowFramesOffset + age * 4;
                ubo.at(frameBase) = static_cast<float>(
                    rowCenterMhz - dssTargetCenterMhz);
                ubo.at(frameBase + 1) =
                    static_cast<float>(rowBandwidthMhz);
                const double supplementalCenterMhz =
                    m_dss.rowSupplementalCenterMhzAtAge(age);
                const double supplementalBandwidthMhz =
                    m_dss.rowSupplementalBandwidthMhzAtAge(age);
                if (std::isfinite(supplementalCenterMhz)
                    && std::isfinite(supplementalBandwidthMhz)
                    && supplementalCenterMhz > 0.0
                    && supplementalBandwidthMhz > 0.0) {
                    ubo.at(frameBase + 2) = static_cast<float>(
                        supplementalCenterMhz - dssTargetCenterMhz);
                    ubo.at(frameBase + 3) =
                        static_cast<float>(supplementalBandwidthMhz);
                }
            }

            static_assert(
                kDssRowFramesOffset + DssRenderer::kMaxRows * 4 + 4
                    == kDssMeshUboFloats,
                "DSS row frames and the surface style must fill the mesh UBO");
            constexpr int kDssSheenOffset =
                kDssRowFramesOffset + DssRenderer::kMaxRows * 4;
            ubo.at(kDssSheenOffset) = static_cast<float>(m_dssSheenColor.redF());
            ubo.at(kDssSheenOffset + 1) = static_cast<float>(m_dssSheenColor.greenF());
            ubo.at(kDssSheenOffset + 2) = static_cast<float>(m_dssSheenColor.blueF());
            ubo.at(kDssSheenOffset + 3) = m_dssSmoothSurface ? 1.0f : 0.0f;
            if (m_dss.visibleRowCount() > 0 && m_dssMeshFillPipeline && m_dssMeshSrb) {
                batch->updateDynamicBuffer(
                    m_dssMeshUbo, 0, sizeof(ubo), ubo.data());
            }
        } else if (is3D) {
            // CPU cached-image fallback (no mesh pipeline). Rendered at a capped
            // resolution and stretched to the specRect viewport.
            const float fbDpr = static_cast<float>(renderTarget()->pixelSize().width())
                              / static_cast<float>(qMax(1, w));
            const int specPwDev = qMax(1, qRound(specContentW * fbDpr));
            const int specPhDev = qMax(1, qRound(specH * fbDpr));
            const double sc = qMin(1.0, qMin(double(kDssMaxW) / specPwDev,
                                             double(kDssMaxH) / specPhDev));
            // The CPU fallback uses even dimensions on older D3D11 drivers.
            const QSize dssSize = evenAlignedRhiSize(QSize(
                qMax(2, static_cast<int>(specPwDev * sc)),
                qMax(2, static_cast<int>(specPhDev * sc))));
            const QImage& surf = buildDssImage(dssSize, 0, dssFrameFloorDbm);
            if (!surf.isNull() && m_ovSampler && !m_dssFallbackFailed
                && (!m_dssGpuTex || m_dssGpuTex->pixelSize() != dssSize)) {
                // Retire the old pair after its last frame. A failed allocation
                // must not be retried every frame or leave stale bindings.
                if (m_dssSrb) {
                    std::exchange(m_dssSrb, nullptr)->deleteLater();
                }
                if (m_dssGpuTex) {
                    std::exchange(m_dssGpuTex, nullptr)->deleteLater();
                }
                std::unique_ptr<QRhiTexture> texture(r->newTexture(QRhiTexture::RGBA8, dssSize));
                std::unique_ptr<QRhiShaderResourceBindings> bindings(r->newShaderResourceBindings());
                bindings->setBindings({
                    QRhiShaderResourceBinding::sampledTexture(
                        1, QRhiShaderResourceBinding::FragmentStage, texture.get(), m_ovSampler),
                });
                if (texture->create() && bindings->create()) {
                    m_dssGpuTex = texture.release();
                    m_dssSrb = bindings.release();
                    m_dssTexW = dssSize.width();
                    m_dssTexH = dssSize.height();
                    m_dssTexNeedsUpload = true;
                } else {
                    m_dssFallbackFailed = true;
                }
            }
            if (!surf.isNull() && m_dssGpuTex && m_dssSrb && m_ovSampler) {
                if (m_dssTexNeedsUpload
                    || m_dss.generation() != m_dssLastUploadedGen) {
                    QRhiTextureSubresourceUploadDescription dssDesc(surf);
                    batch->uploadTexture(m_dssGpuTex, QRhiTextureUploadEntry(0, 0, dssDesc));
                    if (perfEnabled)
                        PerfTelemetry::instance().recordGpuUpload(PerfTelemetry::GpuUploadKind::Overlay);
                    m_dssLastUploadedGen = m_dss.generation();
                    m_dssTexNeedsUpload = false;
                }
            }
        }

        if (is3D && !m_dssMeshReady) {
            // Lazily build the fallback pipeline/VBO on first use (runs before
            // beginPass, so resource creation is outside the render pass). Only
            // when the effect is on — buildDssDepthGeometry returns empty
            // otherwise, so the pipeline would sit unused.
            if (m_threeDSliceDepth) {
                initDssDepthPipeline();
            }
            updateDssDepthVertices(
                batch, buildDssDepthGeometry(specRect, dssFrameFloorDbm),
                logicalSize);
        } else {
            m_dssDepthVertexCount = 0;
        }

        // FFT trace columns. 2D only — in 3D the surface replaces the trace.
        // The display trace (spatially smoothed + Catmull-Rom resampled by
        // buildFftDisplayTrace) is sampled at one point per DEVICE pixel
        // column, normalized to the dynamic range, and uploaded as a width×1
        // R32F texture; panscope.frag evaluates fill + feather + core stroke
        // per pixel. This replaces the per-frame feather/core/fill vertex
        // bake and its ~1.4 MB/frame VBO uploads.
        QElapsedTimer panStatsFftTimer;
        panStatsFftTimer.start();
        if (!is3D && m_fftScopePipeline && m_fftColTex) {
            const float fbDpr = static_cast<float>(renderTarget()->pixelSize().width())
                              / static_cast<float>(qMax(1, w));
            const int cols = std::clamp(
                static_cast<int>(std::lround(specContentW * fbDpr)),
                2, kMaxFftDisplayTracePoints);
            // Crop to the central (1 - 2*kEdgeTaperFraction) fraction of
            // bins first: buildFftDisplayTrace()'s existing resample already
            // stretches whatever it's given across `cols`, so feeding it a
            // pre-cropped array is what fills the panel with just that range.
            const QVector<float> croppedBins =
                croppedBinsForDisplay(displaySpectrumBins());
            const QVector<float>& trace =
                buildFftDisplayTrace(croppedBins, cols, specContentW);
            const int n = trace.size();
            if (n >= 2) {
                fftTracePointCount = n;
                renderedTraceFloorDbm = estimateNoiseFloorDbm(trace);
                if (m_fftColTexW != n) {
                    m_fftColTexW = n;
                    m_fftColTex->setPixelSize(QSize(n, 1));
                    m_fftColTex->create();
                    m_fftScopeSrb->setBindings({
                        QRhiShaderResourceBinding::uniformBuffer(
                            0, QRhiShaderResourceBinding::FragmentStage, m_fftScopeUbo),
                        QRhiShaderResourceBinding::sampledTexture(
                            1, QRhiShaderResourceBinding::FragmentStage,
                            m_fftColTex, m_fftColSampler),
                    });
                    m_fftScopeSrb->create();
                }

                const float minDbm = m_refLevel - m_dynamicRange;
                const float range = qMax(1e-3f, m_dynamicRange);
                if (m_fftColFormat == QRhiTexture::R32F) {
                    m_fftColScratch.resize(n * int(sizeof(float)));
                    float* colData = reinterpret_cast<float*>(m_fftColScratch.data());
                    for (int i = 0; i < n; ++i) {
                        colData[i] = qBound(0.0f, (trace[i] - minDbm) / range, 1.0f);
                    }
                } else {  // R16F fallback (GL without float32 filtering)
                    m_fftColScratch.resize(n * int(sizeof(qfloat16)));
                    qfloat16* colData = reinterpret_cast<qfloat16*>(m_fftColScratch.data());
                    for (int i = 0; i < n; ++i) {
                        colData[i] = qfloat16(
                            qBound(0.0f, (trace[i] - minDbm) / range, 1.0f));
                    }
                }
                QRhiTextureSubresourceUploadDescription colDesc;
                colDesc.setData(m_fftColScratch);
                colDesc.setSourceSize(QSize(n, 1));
                batch->uploadTexture(m_fftColTex, QRhiTextureUploadEntry(0, 0, colDesc));
                m_panStats.fftVboBytes += static_cast<quint64>(m_fftColScratch.size());

                // UBO — see panscope.frag's U block.
                const QColor dk = m_fftFillColor.darker(300);
                const float fa = m_fftFillAlpha;
                const float ubo[24] = {
                    static_cast<float>(specContentW) * fbDpr,       // plot: wPx
                    static_cast<float>(specH) * fbDpr,              // hPx
                    static_cast<float>(n),                          // columnCount
                    1.0f,                                           // hasData
                    // The slider is a FULL width in device px (the QPainter
                    // path sets a cosmetic pen of exactly m_fftLineWidth), and
                    // the shader takes a HALF width, so halve it here. Passing
                    // the full value as the half drew every trace at twice its
                    // labelled width on the GPU path (RFC #5561 §A). Device
                    // pixels, no dpr scaling, as the old vertex bake did.
                    AetherSDR::fftLineHalfWidth(m_fftLineWidth),      // coreHalfWidthPx
                    kFftLineFeatherPx,                              // featherPx
                    kFftLineCoreAlpha,
                    kFftLineFeatherAlpha,
                    fa,                                             // fillAlpha
                    m_fftHeatMap ? 1.0f : 0.0f,
                    0.0f,                                           // fillP.z — unused (pad)
                    0.0f,
                    static_cast<float>(m_fftFillColor.redF()),
                    static_cast<float>(m_fftFillColor.greenF()),
                    static_cast<float>(m_fftFillColor.blueF()),
                    1.0f,
                    static_cast<float>(dk.redF()),
                    static_cast<float>(dk.greenF()),
                    static_cast<float>(dk.blueF()),
                    1.0f,
                    // lineColor — trace stroke, independent of fill (#4239)
                    static_cast<float>(m_fftLineColor.redF()),
                    static_cast<float>(m_fftLineColor.greenF()),
                    static_cast<float>(m_fftLineColor.blueF()),
                    1.0f,
                };
                batch->updateDynamicBuffer(m_fftScopeUbo, 0, sizeof(ubo), ubo);
            }
        }
        if (!is3D)
            m_panStats.fftBuildUs +=
                static_cast<quint64>(panStatsFftTimer.nsecsElapsed() / 1000);
    }

    prepareWaterfallTimeMarkersGpu(batch,
        QRect(wfRect.x(), wfRect.y(),
              std::min(wfContentW, waterfallTimeScaleRect(wfRect).left() - wfRect.left()),
              wfRect.height()), logicalSize);
    // The smooth 3D surface is drawn in its own multisampled pass, so only it
    // pays for edge smoothing. Without support it draws directly, as before.
    const float dssDpr = renderTarget()->pixelSize().width()
        / static_cast<float>(qMax(1, w));
    const int dssSmoothRows = m_dss.visibleRowCount();
    // During a window resize the two directions stretch by different amounts.
    const float dssDprY = renderTarget()->pixelSize().height()
        / static_cast<float>(qMax(1, h));
    const QSize dssContentPx(qRound(specContentW * dssDpr),
                             qRound(specRect.height() * dssDprY));
    const bool dssSmoothPass = is3D && m_dssSmoothSurface && m_dssMeshReady
        && m_dssMeshFillPipeline && m_ovPipeline && dssSmoothRows > 0
        && ensureDssSmoothTarget(dssContentPx, resizePreview, batch);
    if (!(is3D && m_dssSmoothSurface) && m_dssSmoothPipeline) {
        releaseDssSmoothTarget();
    }
    cb->resourceUpdate(batch);
    if (dssSmoothPass) {
        const QSize size = m_dssSmoothContentSize;
        cb->beginPass(m_dssSmoothRt, Qt::transparent, {1.0f, 0});
        cb->setGraphicsPipeline(m_dssSmoothPipeline);
        cb->setShaderResources(m_dssMeshSrb);
        cb->setViewport({0.0f, 0.0f, static_cast<float>(size.width()),
                         static_cast<float>(size.height())});
        const QRhiCommandBuffer::VertexInput vbuf(m_dssMeshVbo, 0);
        cb->setVertexInput(0, 1, &vbuf);
        const int skippedStrips = dssSkippedFillStrips(m_dssMeshRows, dssSmoothRows);
        cb->draw((dssFillStrips(m_dssMeshRows) - skippedStrips)
                     * dssVerticesPerStrip(m_dssMeshCols), 1,
                 skippedStrips * dssVerticesPerStrip(m_dssMeshCols), 0);
        cb->endPass();
    }

    // Begin render pass
    const QColor clearColor(0x0a, 0x0a, 0x14);
    cb->beginPass(renderTarget(), clearColor, {1.0f, 0});

    const QSize outputSize = renderTarget()->pixelSize();
    const float dpr = outputSize.width() / static_cast<float>(qMax(1, w));

    // Draw waterfall quad — viewport restricted to waterfall rect. Always drawn:
    // 3DSS replaces only the spectrum trace, the waterfall stays below it.
    const bool useRowFrequencyPipeline =
        m_wfPipelineMode == WaterfallPipelineMode::RowFrequencyFrames
        && m_wfFramePipeline && m_wfFrameSrb && m_wfFrameTexReady
        && m_wfSupplementalGpuTex != nullptr;
    const bool useValuePipeline =
        useRowFrequencyPipeline && m_wfValuePathActive && m_wfValuePipeline;
    QRhiGraphicsPipeline* waterfallPipeline = useValuePipeline
        ? m_wfValuePipeline
        : useRowFrequencyPipeline ? m_wfFramePipeline : m_wfPipeline;
    QRhiShaderResourceBindings* waterfallSrb = useValuePipeline
        ? m_wfValueSrb
        : useRowFrequencyPipeline ? m_wfFrameSrb : m_wfSrb;
    if (waterfallPipeline && waterfallSrb) {
        cb->setGraphicsPipeline(waterfallPipeline);
        cb->setShaderResources(waterfallSrb);
        // QRhiViewport: (x, y, width, height) — y is bottom-up in GL convention
        float vpX = static_cast<float>(wfRect.x()) * dpr;
        float vpY = static_cast<float>(h - wfRect.bottom() - 1) * dpr;
        float vpW = static_cast<float>(wfContentW) * dpr;
        float vpH = static_cast<float>(wfRect.height()) * dpr;

        cb->setViewport({vpX, vpY, vpW, vpH});
        const QRhiCommandBuffer::VertexInput vbuf(m_wfVbo, 0);
        cb->setVertexInput(0, 1, &vbuf);
        cb->draw(4);
    }

    // Draw background-image quad BELOW the FFT — restricted to specRect so
    // m_bgGpuTex covers only the spectrum area (saving 60-90% GPU memory).
    if (m_ovPipeline && m_bgSrb) {
        cb->setGraphicsPipeline(m_ovPipeline);
        cb->setShaderResources(m_bgSrb);
        const float bgVpX = static_cast<float>(specRect.x()) * dpr;
        const float bgVpY = static_cast<float>(h - specRect.bottom() - 1) * dpr;
        const float bgVpW = static_cast<float>(specRect.width()) * dpr;
        const float bgVpH = static_cast<float>(specRect.height()) * dpr;
        cb->setViewport({bgVpX, bgVpY, bgVpW, bgVpH});
        const QRhiCommandBuffer::VertexInput vbuf(m_ovVbo, 0);
        cb->setVertexInput(0, 1, &vbuf);
        cb->draw(4);
    }

    // Draw the 3DSS surface in the SPECTRUM viewport (FFT z-slot; waterfall + bg
    // below, static overlay on top).
    int dssMeshOutlineRows = 0;
    int dssMeshOutlineSkippedRows = 0;
    if (dssSmoothPass) {
        // Whole pixels, so the finished image is placed one to one. The image
        // can have an empty extra row or column to keep its size even.
        const QSizeF size(
            m_dssSmoothTex->pixelSize().width()
                * (double(dssContentPx.width()) / m_dssSmoothContentSize.width()),
            m_dssSmoothTex->pixelSize().height()
                * (double(dssContentPx.height()) / m_dssSmoothContentSize.height()));
        cb->setGraphicsPipeline(m_ovPipeline);
        cb->setShaderResources(m_dssSmoothSrb);
        cb->setViewport({static_cast<float>(qRound(specRect.x() * dpr)),
                         static_cast<float>(qRound((h - specRect.bottom() - 1) * dssDprY)),
                         static_cast<float>(size.width()),
                         static_cast<float>(size.height())});
        const QRhiCommandBuffer::VertexInput vbuf(m_dssSmoothQuadVbo, 0);
        cb->setVertexInput(0, 1, &vbuf);
        cb->draw(4);
    } else if (is3D && m_dssMeshReady && m_dssMeshFillPipeline) {
        // GPU height-map mesh: static grid, height from the ring texture.
        const QRhiViewport vp(static_cast<float>(specRect.x()) * dpr,
                              static_cast<float>(h - specRect.bottom() - 1) * dpr,
                              static_cast<float>(specContentW) * dpr,
                              static_cast<float>(specRect.height()) * dpr);
        const int drawnRows = m_dss.visibleRowCount();

        if (drawnRows > 0) {
            // Draw back-to-front: exact interior rows move through depth, while
            // the first and last rows remain fixed old/new crossfades.
            const int skippedRows =
                m_dssMeshRows - drawnRows;
            cb->setGraphicsPipeline(m_dssMeshFillPipeline);
            cb->setShaderResources(m_dssMeshSrb);
            cb->setViewport(vp);
            {
                const QRhiCommandBuffer::VertexInput vbuf(m_dssMeshVbo, 0);
                cb->setVertexInput(0, 1, &vbuf);
                const int skippedStrips =
                    dssSkippedFillStrips(m_dssMeshRows, drawnRows);
                cb->draw((dssFillStrips(m_dssMeshRows) - skippedStrips)
                             * dssVerticesPerStrip(m_dssMeshCols), 1,
                         skippedStrips * dssVerticesPerStrip(m_dssMeshCols), 0);
            }
            // The smooth style is one lit surface with no line between rows.
            dssMeshOutlineRows = m_dssSmoothSurface ? 0 : drawnRows;
            dssMeshOutlineSkippedRows = skippedRows;
        }
    } else if (is3D && m_ovPipeline && m_dssSrb && m_dssTexW > 0) {
        // Cached-image fallback quad, stretched to the specRect viewport.
        cb->setGraphicsPipeline(m_ovPipeline);
        cb->setShaderResources(m_dssSrb);
        cb->setViewport({static_cast<float>(specRect.x()) * dpr,
                         static_cast<float>(h - specRect.bottom() - 1) * dpr,
                         static_cast<float>(specContentW) * dpr,
                         static_cast<float>(specRect.height()) * dpr});
        const QRhiCommandBuffer::VertexInput vbuf(m_ovVbo, 0);
        cb->setVertexInput(0, 1, &vbuf);
        cb->draw(4);
    }

    QRhiGraphicsPipeline* outlinePipeline = dssOutlinePipelineFor(
        m_dssOutlinePipelineMode, m_dssMeshFillPipeline, m_dssMeshLinePipeline);
    if (dssMeshOutlineRows > 0 && outlinePipeline && m_dssMeshSrb && m_dssMeshLineVbo) {
        const QRhiViewport vp(
            static_cast<float>(specRect.x()) * dpr,
            static_cast<float>(h - specRect.bottom() - 1) * dpr,
            static_cast<float>(specContentW) * dpr,
            static_cast<float>(specRect.height()) * dpr);
        // Reuse the working OpenGL fill program for ribbon outlines. Its blend
        // state matches the dedicated outline pipeline; live probes isolated
        // the flat/stale rows to the separate-program path.
        //
        // On the shared-fill path this rebind is deliberately a no-op: the fill
        // draw above leaves m_dssMeshFillPipeline current, so QRhi skips the GL
        // program switch and this draw inherits its state. Do not bind another
        // pipeline between that draw and this one; doing so reintroduces the
        // Linux-only flat-row failure that this path avoids.
        cb->setGraphicsPipeline(outlinePipeline);
        cb->setShaderResources(m_dssMeshSrb);
        cb->setViewport(vp);
        const QRhiCommandBuffer::VertexInput vbuf(m_dssMeshLineVbo, 0);
        cb->setVertexInput(0, 1, &vbuf);
        cb->draw(
            dssMeshOutlineRows * dssVerticesPerLineRow(m_dssMeshCols), 1,
            dssMeshOutlineSkippedRows * dssVerticesPerLineRow(m_dssMeshCols), 0);
    }

    // The mesh path applies the shadow in dss_mesh.frag. Keep this separate
    // geometry only for the cached-image fallback, which has no surface shader.
    if (is3D && !m_dssMeshReady && m_threeDSliceDepth && m_dssDepthPipeline
        && m_dssDepthSrb && m_dssDepthVbo
        && m_dssDepthVertexCount > 0) {
        cb->setGraphicsPipeline(m_dssDepthPipeline);
        cb->setShaderResources(m_dssDepthSrb);
        cb->setViewport({0, 0,
            static_cast<float>(outputSize.width()),
            static_cast<float>(outputSize.height())});
        const QRhiCommandBuffer::VertexInput vbuf(m_dssDepthVbo, 0);
        cb->setVertexInput(0, 1, &vbuf);
        cb->draw(m_dssDepthVertexCount);
    }

    // Draw FFT spectrum — viewport restricted to spectrum rect (2D only).
    // One full-viewport quad; panscope.frag evaluates fill + feather + core
    // stroke per pixel from the column texture.
    if (!is3D && m_fftScopePipeline && m_ovVbo && fftTracePointCount > 0) {
        float specVpX = static_cast<float>(specRect.x()) * dpr;
        float specVpY = static_cast<float>(h - specRect.bottom() - 1) * dpr;
        float specVpW = static_cast<float>(specContentW) * dpr;
        float specVpH = static_cast<float>(specRect.height()) * dpr;
        cb->setGraphicsPipeline(m_fftScopePipeline);
        cb->setShaderResources(m_fftScopeSrb);
        cb->setViewport({specVpX, specVpY, specVpW, specVpH});
        const QRhiCommandBuffer::VertexInput vbuf(m_ovVbo, 0);
        cb->setVertexInput(0, 1, &vbuf);
        cb->draw(4);
        recordRenderedTrace(renderedTraceFloorDbm);
    }

    // Frequency-anchored overlay geometry follows the preview transform. When
    // the preview shader is unavailable, the CPU fallback refreshes this
    // texture at the target frame and the ordinary overlay pipeline draws it.
    QRhiGraphicsPipeline* frequencyOverlayPipeline =
        m_frequencyPreviewActive && m_ovPreviewPipeline
            ? m_ovPreviewPipeline : m_ovPipeline;
    QRhiShaderResourceBindings* frequencyOverlaySrb =
        m_frequencyPreviewActive && m_ovPreviewPipeline
            ? m_ovPreviewSrb : m_ovFrequencySrb;
    if (frequencyOverlayPipeline && frequencyOverlaySrb) {
        cb->setGraphicsPipeline(frequencyOverlayPipeline);
        cb->setShaderResources(frequencyOverlaySrb);
        cb->setViewport({0, 0,
            static_cast<float>(outputSize.width()),
            static_cast<float>(outputSize.height())});
        const QRhiCommandBuffer::VertexInput vbuf(m_ovVbo, 0);
        cb->setVertexInput(0, 1, &vbuf);
        cb->draw(4);
    }

    // Screen-space chrome stays fixed above the transformed markers: frequency
    // and amplitude scales, SQL lines, cursor/status text, and time controls.
    if (m_ovPipeline && m_ovSrb) {
        cb->setGraphicsPipeline(m_ovPipeline);
        cb->setShaderResources(m_ovSrb);
        cb->setViewport({0, 0,
            static_cast<float>(outputSize.width()),
            static_cast<float>(outputSize.height())});
        const QRhiCommandBuffer::VertexInput vbuf(m_ovVbo, 0);
        cb->setVertexInput(0, 1, &vbuf);
        cb->draw(4);
    }

    drawWaterfallTimeMarkersGpu(cb);
    cb->endPass();

    // VFO flag/widget repositioning now runs earlier (repositionVfoFlags(),
    // before the flag-layer render) so GPU-composited flags follow the marker
    // without a one-frame lag (#3617).

    raisePanadapterMessageOverlay();

    if (perfEnabled) {
        PerfTelemetry::instance().recordRender(
            static_cast<double>(PerfTelemetry::nowNs() - perfStartNs) / 1000000.0);
    }
}

void SpectrumWidget::render(QRhiCommandBuffer* cb)
{
    if (m_shutdownPrepared) {
        return;
    }
    if (!m_rhiInitialized) {
        initialize(cb);
        if (!m_rhiInitialized) return;
    }
    if (!ensureColorOnlyRenderTarget()) {
        return;
    }
    if (m_rhiFailureForcedForAutomation) {
        // Keep the widget on its production QRhi API. Mixing Null with Metal or
        // D3D11 in one top-level window can crash Qt's backing-store compositor.
        cb->beginPass(renderTarget(), Qt::black, {1.0f, 0});
        cb->endPass();
        return;
    }
    if (m_resizeBufferSettleTimer && m_resizeBufferSettleTimer->isActive()) {
        // Keep presenting fresh FFT/waterfall data from the last settled
        // logical frame into QRhiWidget's automatically sized render target.
        // This preserves motion without recreating full-size resources at every
        // intermediate mouse position (once per visible panadapter).
        static const bool liveResizePreviewEnabled = [] {
            if (!qEnvironmentVariableIsSet("AETHER_RESIZE_LIVE_PREVIEW")) {
                return true;
            }
            return qEnvironmentVariableIntValue("AETHER_RESIZE_LIVE_PREVIEW") != 0;
        }();
        if (liveResizePreviewEnabled && m_resizePresentationSize.isValid()) {
            ++m_resizePreviewFrameCount;
            renderGpuFrame(cb, m_resizePresentationSize, true);
            return;
        }
        ++m_resizeFrameHoldCount;
        return;
    }
    renderGpuFrame(cb, size(), false);
}

void SpectrumWidget::releaseResources()
{
    releaseWaterfallTimeMarkersGpu();
    releaseWaterfallFramePipelineResources();
    delete m_wfPipeline;     m_wfPipeline = nullptr;
    delete m_wfSrb;          m_wfSrb = nullptr;
    delete m_wfVbo;          m_wfVbo = nullptr;
    delete m_wfUbo;          m_wfUbo = nullptr;
    delete m_wfGpuTex;       m_wfGpuTex = nullptr;
    delete m_wfSampler;      m_wfSampler = nullptr;
    m_wfPipelineFallbackReason.clear();
    m_wfValuePathFailed = false;
    m_wfValueFallbackReason.clear();

    delete m_ovPipeline;     m_ovPipeline = nullptr;
    delete m_ovSrb;          m_ovSrb = nullptr;
    delete m_ovFrequencySrb; m_ovFrequencySrb = nullptr;
    delete m_ovFrequencyGpuTex; m_ovFrequencyGpuTex = nullptr;
    delete m_ovPreviewPipeline; m_ovPreviewPipeline = nullptr;
    delete m_ovPreviewSrb;      m_ovPreviewSrb = nullptr;
    delete m_ovPreviewUbo;      m_ovPreviewUbo = nullptr;
    delete m_ovVbo;          m_ovVbo = nullptr;
    delete m_ovGpuTex;       m_ovGpuTex = nullptr;
    delete m_ovSampler;      m_ovSampler = nullptr;

    // Bg-image layer (added with the FFT-above-bg fix) — same lifecycle
    // as the overlay scaffolding it lives alongside; release in the same
    // teardown sweep.
    delete m_bgSrb;          m_bgSrb = nullptr;
    delete m_bgGpuTex;       m_bgGpuTex = nullptr;
    m_bgGpuTexSize = {};

    // 3DSS surface layer — same lifecycle as the overlay scaffolding.
    delete m_dssSrb;         m_dssSrb = nullptr;
    delete m_dssGpuTex;      m_dssGpuTex = nullptr;
    m_dssTexW = m_dssTexH = 0;
    m_dssTexNeedsUpload = true;
    m_dssLastUploadedGen = ~0ull;

    // 3DSS GPU mesh.
    releaseDssSmoothTarget();
    delete m_dssMeshFillPipeline; m_dssMeshFillPipeline = nullptr;
    delete m_dssMeshLinePipeline; m_dssMeshLinePipeline = nullptr;
    delete m_dssMeshSrb;          m_dssMeshSrb = nullptr;
    delete m_dssMeshVbo;          m_dssMeshVbo = nullptr;
    delete m_dssMeshLineVbo;      m_dssMeshLineVbo = nullptr;
    delete m_dssMeshUbo;          m_dssMeshUbo = nullptr;
    delete m_dssHeightTex;        m_dssHeightTex = nullptr;
    delete m_dssPaletteTex;       m_dssPaletteTex = nullptr;
    delete m_dssHeightSampler;    m_dssHeightSampler = nullptr;
    delete m_dssPaletteSampler;   m_dssPaletteSampler = nullptr;
    m_dssMeshReady = false;
    m_dssMeshInitAttempted = false;
    m_dssFallbackFailed = false;
    m_dssMeshHeadUploaded = -1;
    m_dssMeshRowGenUploaded = ~0ull;
    m_dssLutToken = ~0ull;
    m_dssRowScratch.clear();
    m_dssRowScratch.squeeze();
    m_dssTextureScratch.clear();
    m_dssTextureScratch.squeeze();

    delete m_dssDepthPipeline; m_dssDepthPipeline = nullptr;
    delete m_dssDepthSrb;      m_dssDepthSrb = nullptr;
    delete m_dssDepthVbo;      m_dssDepthVbo = nullptr;
    m_dssDepthVertices.clear();
    m_dssDepthVertices.squeeze();
    m_dssDepthVertexCount = 0;

    delete m_fftScopePipeline; m_fftScopePipeline = nullptr;
    delete m_fftScopeSrb;      m_fftScopeSrb = nullptr;
    delete m_fftScopeUbo;      m_fftScopeUbo = nullptr;
    delete m_fftColTex;        m_fftColTex = nullptr;
    delete m_fftColSampler;    m_fftColSampler = nullptr;
    m_fftColTexW = 0;

    // Delete our color-only render target & render pass descriptor AFTER all
    // pipelines that referenced m_colorOnlyRpDesc have been destroyed.
    delete m_colorOnlyRt;      m_colorOnlyRt = nullptr;
    delete m_colorOnlyRpDesc;  m_colorOnlyRpDesc = nullptr;
    m_colorOnlyRtTex = nullptr;
    m_colorOnlyRtSize = {};

    m_rhiInitialized = false;
    reclaimUnusedLargeHeapPages();
    qDebug() << "SpectrumWidget: QRhi resources released";
}

#else // !AETHER_GPU_SPECTRUM

void SpectrumWidget::paintEvent(QPaintEvent* ev)
{
    if (width() <= 0 || height() <= freqScaleH() + DIVIDER_H + 2) return;

    // panstats: software-path paint cost. These counters are written only here,
    // so they are meaningful only in an AETHER_GPU_SPECTRUM=OFF build — a GPU
    // build never compiles this function and reports 0.
    m_panStats.paintEvents++;
    struct PaintCost {
        quint64& acc;
        QElapsedTimer t;
        explicit PaintCost(quint64& a) : acc(a) { t.start(); }
        ~PaintCost() { acc += static_cast<quint64>(t.nsecsElapsed() / 1000); }
    } panStatsPaintCost(m_panStats.paintUs);
    Q_UNUSED(ev);

    QElapsedTimer frameTimer;
    frameTimer.start();

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, false);

    const int chromeH  = freqScaleH() + DIVIDER_H;
    const int contentH = height() - chromeH;
    // Both via the shared helpers so this rect and the waterfall QImage
    // allocated by applySettledResizeBuffers() are always the same height — a
    // 1:1 vertical blit. (wfH == contentH - specH by construction; see
    // waterfallPixelHeight().)
    const int specH    = spectrumPixelHeight();
    const int wfH      = waterfallPixelHeight();

    const int divY     = specH;
    const int scaleY   = specH + DIVIDER_H;
    const int wfY      = scaleY + freqScaleH();

    const QRect specRect (0, 0,       width(), specH);
    const QRect divRect  (0, divY,    width(), DIVIDER_H);
    const QRect scaleRect(0, scaleY,  width(), freqScaleH());
    const QRect wfRect   (0, wfY,     width(), wfH);

    // The FFT trace and waterfall span only the frequency canvas (width minus
    // the right dBm / time strip) so they end at the tape rather than painting
    // under it, matching the contentWidth() mapping used by mhzToX (#3482).
    const QRect specContentRect = specRect.adjusted(0, 0, -DBM_STRIP_W, 0);
    const QRect wfContentRect   = wfRect.adjusted(0, 0, -DBM_STRIP_W, 0);

    const bool is3D = (m_spectrumRenderMode == SpectrumRenderMode::Mode3D);
    const float dssFrameFloorDbm = is3D
        ? dssFloorDbm()
        : m_lastDetectDssFloor;

    // Spectrum region: the 3DSS surface, or the classic bg + grid + FFT trace.
    // 3DSS replaces ONLY the spectrum trace — the divider, freq scale, waterfall,
    // overlays, and scales below run identically in both modes.
    if (is3D) {
        // Cap the software surface (like the GPU path) so a HiDPI/maximized
        // window doesn't rebuild a multi-megapixel QImage every frame; the
        // surface is intrinsically low-res, so stretch it on draw.
        const QImage& surf =
            buildDssImage(specRect.size().boundedTo(QSize(kDssMaxW, kDssMaxH)),
                          0, dssFrameFloorDbm);
        p.fillRect(specRect, m_bgFillColor);
        if (!surf.isNull()) {
            p.drawImage(specContentRect, surf);
        }
    } else {
        // Composition z-order: bg fill → bg image → grid → FFT trace.
        p.fillRect(specRect, m_bgFillColor);
        if (!m_bgImagePath.isEmpty()) {
            const QImage& scaledBg = scaledBackground(specRect.size());
            if (!scaledBg.isNull()) {
                p.setOpacity(1.0 - m_bgOpacity / 100.0);
                p.drawImage(specRect.topLeft(), scaledBg);
                p.setOpacity(1.0);
            }
        }
        drawGrid(p, specRect);
        drawSpectrum(p, specContentRect);
        recordRenderedTrace(estimateNoiseFloorDbm(displaySpectrumBins()));
    }

    if (m_bandPlanFontSize > 0) drawBandPlan(p, specRect);

    p.fillRect(divRect, AetherSDR::ThemeManager::instance().color("color.background.1"));
    p.setPen(QColor(m_draggingDivider ? 0x00b4d8 : 0x304050));
    p.drawLine(divRect.left(), divRect.center().y(), divRect.right(), divRect.center().y());

    drawFreqScale(p, scaleRect);
    // Paint the strip gap before the time tape. Palette floor, not black: with
    // Glacier the gap would otherwise read as a pure-black seam beside the
    // #05183c noise floor on every repaint.
    p.fillRect(wfRect, QColor::fromRgb(waterfallFloorRgb()));
    drawWaterfall(p, wfContentRect);

    // Edge crop (panEdgeCropActive()) now happens upstream, at the bin/
    // coordinate level (croppedBinsForDisplay(), mhzToX()/xToMhz()'s
    // effectiveBandwidthMhz()) rather than as a post-render overlay here --
    // see kEdgeTaperFraction's own comment for why, and renderGpuFrame()'s
    // mirrored comment at its own former overlay site.

    repositionVfoFlags(specRect);
    if (is3D && m_threeDSliceDepth) {
        drawDssDepthGeometry(
            p, buildDssDepthGeometry(specRect, dssFrameFloorDbm));
    }
    drawTnfMarkers(p, specRect, wfRect);
    if ((m_showSpots || m_showSHistory || m_showSHistoryQrm) && m_spotMarkersOnPan) drawSpotMarkers(p, specRect);
    drawSwrSweep(p, specRect);
    drawSliceMarkers(p, specRect, wfRect);
    drawWsjtxMarkers(p, specRect, wfRect);  // CPU path: GPU path adds this in renderGpuFrame()
    drawSmartMtrValueLabels(p);
    drawOffScreenSlices(p, specRect);

    // dB-axis overlays don't map onto the 3D surface (see GPU path) — suppress.
    if (!is3D) {
        drawAutoSqlFloor(p, specRect);
        drawSquelchLine(p, specRect);
    }

    drawConnectionAnimation(p, specRect);

    // Active widget on top, but overlay stays above all
    applyActiveVfoZOrder();

    // ── WNB / RF Gain / Prop Forecast indicators (top-right of FFT area) ────
    {
        const bool showProp = m_propForecastVisible
            && m_propKIndex >= 0
            && m_propAIndex >= 0
            && m_propSfi > 0;
        const bool showRfGain = shouldShowRfGainIndicator(
            m_rfGainValue, m_rfGainNeutralValue);
        if (m_wnbActive || showRfGain || !m_preampIndicator.isEmpty()
            || showProp || m_wideActive || !m_shownAntenna.isEmpty()) {
            QFont indFont = p.font();
            indFont.setPointSize(18);
            indFont.setBold(true);
            p.setFont(indFont);
            const QColor indicatorColor(255, 255, 255, 84);
            const QColor wnbActiveColor(0xc8, 0xd8, 0xe8, 180);
            const QColor wnbDimColor(0xc8, 0xd8, 0xe8, 84);

            const QFontMetrics fm(indFont);
            const int rightEdge = specRect.right()
                - std::max(DBM_STRIP_W, m_topRightReserve) - 6;
            const int topY = specRect.top() + fm.ascent() + 2;

            int x = rightEdge;
            int leftEdge = rightEdge;
            auto drawSegment = [&](const QString& text, const QColor& color) {
                const int textWidth = fm.horizontalAdvance(text);
                x -= textWidth;
                leftEdge = x;
                p.setPen(color);
                p.drawText(x, topY, text);
                x -= 10;
            };

            // WIDE (rightmost)
            if (m_wideActive) {
                drawSegment(QStringLiteral("WIDE"), indicatorColor);
            }

            if (!m_shownAntenna.isEmpty()) {
                drawSegment(m_shownAntenna, wnbActiveColor);
            }
            if (!m_preampIndicator.isEmpty()) {
                drawSegment(m_preampIndicator, indicatorColor);
            }

            // RF Gain (to the left of WIDE)
            if (showRfGain) {
                drawSegment(formatRfGainIndicator(
                                m_rfGainValue, m_rfGainUnitSuffix),
                            indicatorColor);
            }

            // WNB (to the left of RF Gain)
            if (m_wnbActive) {
                drawSegment(QStringLiteral("WNB"),
                            m_wnbUpdating ? wnbDimColor : wnbActiveColor);
            }

            // Prop forecast (leftmost: "K3  A12  SFI 110")
            if (showProp) {
                const QString propStr = QString("K%1  A%2  SFI %3")
                    .arg(m_propKIndex, 0, 'f', 2)
                    .arg(m_propAIndex)
                    .arg(m_propSfi);
                const int pw = fm.horizontalAdvance(propStr);
                x -= pw;
                leftEdge = x;
                p.setPen(indicatorColor);
                p.drawText(x, topY, propStr);
                m_propClickRect = QRect(x, topY - fm.ascent(), pw, fm.height());
            } else {
                m_propClickRect = QRect();
            }

            // Bounding rect of the full strip (prop + WNB + RF Gain + WIDE) —
            // used to suppress single-click-to-tune within (#1564).
            m_indicatorStripRect = QRect(leftEdge, topY - fm.ascent(),
                                         rightEdge - leftEdge, fm.height());
        } else {
            m_indicatorStripRect = QRect();
        }
    }

    // ── Cursor frequency label (#456) ──────────────────────────────────────
    if (cursorReadoutShowing()) {
        double freqMhz = xToMhz(m_cursorPos.x());
        // Snap to the exact VFO frequency when hovering within 8 px of a slice
        // marker so the readout exactly matches the flag value (#1369).
        for (const auto& so : m_sliceOverlays) {
            if (std::abs(m_cursorPos.x() - mhzToX(so.freqMhz)) <= 8) {
                freqMhz = so.freqMhz;
                break;
            }
        }
        const QString label = QString::number(freqMhz, 'f', 6);
        QFont f = p.font();
        f.setPointSize(9);
        p.setFont(f);
        const QFontMetrics fm(f);
        const int tw = fm.horizontalAdvance(label) + 8;
        const int th = fm.height() + 4;
        // Position label to the right of cursor, flip left if near right edge
        int lx = m_cursorPos.x() + 12;
        // Flip at the content edge — the strip is opaque now (#3482).
        if (lx + tw > contentWidth()) lx = m_cursorPos.x() - tw - 4;
        int ly = m_cursorPos.y() - th - 4;
        if (ly < m_topInset) ly = m_cursorPos.y() + 16;
        p.fillRect(lx, ly, tw, th, AetherSDR::theme::withAlpha("color.background.0", 200));
        p.setPen(AetherSDR::ThemeManager::instance().color("color.text.primary"));
        p.drawText(lx + 4, ly + fm.ascent() + 2, label);
    }

    // ── Tune guide overlay (vertical line + frequency label) ──────────────
    if (m_showTuneGuides && m_hoveredTnfId < 0 && m_tuneGuideVisible
        && m_cursorPos.x() >= 0 && m_cursorPos.y() >= 0) {
        const int cx = m_cursorPos.x();
        p.setPen(QPen(AetherSDR::ThemeManager::instance().color("color.text.label"), 1));
        p.drawLine(cx, 0, cx, height());

        const double freqMhz = xToMhz(cx);
        long long hz = static_cast<long long>(std::round(freqMhz * 1e6));
        int mhzPart = static_cast<int>(hz / 1000000);
        int khzPart = static_cast<int>((hz / 1000) % 1000);
        int hzPart  = static_cast<int>(hz % 1000);
        const QString label = QString("%1.%2.%3")
            .arg(mhzPart)
            .arg(khzPart, 3, 10, QChar('0'))
            .arg(hzPart, 3, 10, QChar('0'));
        QFont f = p.font();
        f.setPointSize(12);
        p.setFont(f);
        const QFontMetrics fm(f);
        const int tw = fm.horizontalAdvance(label) + 8;
        const int th = fm.height() + 4;
        int lx = cx + 12;
        if (lx + tw > contentWidth()) { lx = cx - tw - 4; }  // content edge (#3482)
        int ly = m_cursorPos.y() - th - 4;
        if (ly < m_topInset) { ly = m_cursorPos.y() + 16; }
        p.fillRect(lx, ly, tw, th, AetherSDR::theme::withAlpha("color.background.0", 200));
        p.setPen(AetherSDR::ThemeManager::instance().color("color.text.primary"));
        p.drawText(lx + 4, ly + fm.ascent() + 2, label);
    }

    // dBm strip: 2D draws a linear dBm axis; 3D maps the ticks onto the front
    // (live) trace's ridge band. Same strip chrome and click targets either way.
    if (is3D) {
        drawDbmScale3D(p, specRect, dssFrameFloorDbm);
    } else {
        drawDbmScale(p, specRect);
    }
    drawWaterfallTimeMarkers(p, QRect(wfRect.x(), wfRect.y(),
        std::min(wfContentRect.width(), waterfallTimeScaleRect(wfRect).left() - wfRect.left()),
        wfRect.height()));
    drawTimeScale(p, wfRect);

    if (PerfTelemetry::instance().enabled()) {
        PerfTelemetry::instance().recordRender(
            static_cast<double>(frameTimer.nsecsElapsed()) / 1000000.0);
    }
}

#endif // AETHER_GPU_SPECTRUM

// Reposition VFO widgets in both renderers. Keeping this shared prevents the
// interactive flag from lagging its ordinary slice marker during motion
// or pan/zoom (#3617).
void SpectrumWidget::repositionVfoFlags(const QRect& specRect)
{
    placeVfoFlags(specRect);

    QVector<QRect> areas;
    for (const VfoWidget* flag : std::as_const(m_vfoWidgets)) {
        if (flag->isVisibleTo(this)) {
            areas.append(flag->geometry());
        }
    }
    if (areas != m_vfoFlagAreas) {
        m_vfoFlagAreas = areas;
        markFrequencyOverlayDirty("vfoFlagMoved");
    }
}

void SpectrumWidget::placeVfoFlags(const QRect& specRect)
{
    QVector<VfoPos> vfos;
    for (const SliceOverlay& so : m_sliceOverlays) {
        if (VfoWidget* flag = m_vfoWidgets.value(so.sliceId, nullptr)) {
            int x = mhzToX(so.freqMhz);
            if (drawsRttyToneCues(so.mode, so.rttyMarkRelative)) {
                const double hiMhz =
                    so.freqMhz + so.filterHighHz / 1.0e6;
                x = mhzToX(hiMhz) + VfoWidget::kRttyFlagEdgeGapPx;
            }
            vfos.append({so.sliceId, x, flag, so.splitPartnerId, &so});
        }
    }
    std::sort(vfos.begin(), vfos.end(), [](const VfoPos& a, const VfoPos& b) {
        return a.x < b.x;
    });

    const int panelW = vfos.isEmpty() ? 0 : vfos.constFirst().w->width();
    const int specW = contentWidth();
    QMap<int, VfoWidget::FlagDir> directionBySlice;
    assignDiversityPairDirections(vfos, directionBySlice);
    assignSplitPairDirections(vfos, directionBySlice);
    assignModeForcedDirections(m_sliceOverlays, directionBySlice);

    // An RTTY marker sits at a filter edge, and which edge depends on the
    // side the flag is drawn: the high edge for a right-side flag, the low
    // edge for one locked left (#7215). Every other mode keeps its x.
    const auto anchorX = [this](const VfoPos& vfo, VfoWidget::FlagDir direction) {
        if (!vfo.overlay || !drawsRttyToneCues(vfo.overlay->mode, vfo.overlay->rttyMarkRelative)) {
            return vfo.x;
        }
        const SliceOverlay& so = *vfo.overlay;
        return VfoWidget::rttyFlagAnchorX(
            mhzToX(so.freqMhz + so.filterLowHz / 1.0e6),
            mhzToX(so.freqMhz + so.filterHighHz / 1.0e6), direction);
    };

    if (vfos.size() == 1) {
        VfoWidget::FlagDir direction =
            directionBySlice.value(vfos[0].sliceId, VfoWidget::Auto);
        if (!directionBySlice.contains(vfos[0].sliceId)
            && vfos[0].overlay) {
            direction = singleVfoFlagDirectionForOverlay(
                *vfos[0].overlay, vfos[0].w, vfos[0].x, specW);
        }
        vfos[0].w->updatePosition(
            anchorX(vfos[0], direction), specRect.top() + flagTopPad(), direction);
        return;
    }

    for (int index = 0; index < vfos.size(); ++index) {
        VfoWidget::FlagDir direction = VfoWidget::Auto;
        if (directionBySlice.contains(vfos[index].sliceId)) {
            direction = directionBySlice[vfos[index].sliceId];
        } else {
            direction =
                deconflictedVfoFlagDirection(vfos, index, panelW, specW);
        }
        vfos[index].w->updatePosition(
            anchorX(vfos[index], direction), specRect.top() + flagTopPad(), direction);
    }
}

// ─── Grid ─────────────────────────────────────────────────────────────────────

// Compute the effective frequency grid step in MHz, honouring user override (#1390).
// When m_freqGridSpacingKhz is 0 (Auto), uses the 1-2-5 sequence for ~5 grid lines.
// When a manual value is set, clamps up to the next valid option if labels would overlap.
double SpectrumWidget::effectiveGridStepMhz(int /* widgetWidth */) const
{
    // 1-2-5 auto algorithm
    auto autoStep = [&]() {
        const double rawStep = effectiveBandwidthMhz() / 5.0;
        const double mag = std::pow(10.0, std::floor(std::log10(rawStep)));
        const double norm = rawStep / mag;
        if      (norm >= 5.0) return 5.0 * mag;
        else if (norm >= 2.0) return 2.0 * mag;
        else                  return 1.0 * mag;
    };

    if (m_freqGridSpacingKhz <= 0)
        return autoStep();

    // Manual spacing — always respect the user's choice for grid lines.
    // Labels are thinned separately in drawFreqScale() to prevent overlap.
    return m_freqGridSpacingKhz * 0.001;
}

void SpectrumWidget::drawGrid(QPainter& p, const QRect& r)
{
    if (!m_showGrid) return;
    const int w = r.width();
    const int h = r.height();

    // Horizontal dB grid lines — adaptive step matching the dBm scale strip.
    // Shared with the mini-pan so both views rule at the same dB values.
    const float dbStep = AetherSDR::SpectrumGrid::dbStep(m_dynamicRange);

    const float bottomDbm = m_refLevel - m_dynamicRange;
    const float firstDb = std::ceil(bottomDbm / dbStep) * dbStep;
    p.setPen(QPen(AetherSDR::ThemeManager::instance().color("color.spectrum.grid"), 1, Qt::DotLine));
    for (float dbm = firstDb; dbm <= m_refLevel; dbm += dbStep) {
        const float frac = (m_refLevel - dbm) / m_dynamicRange;
        const int y = r.top() + static_cast<int>(frac * h);
        p.drawLine(0, y, w, y);
    }

    // Vertical frequency grid lines (#1390: honour user spacing override)
    const double startMhz = m_centerMhz - effectiveBandwidthMhz() / 2.0;
    const double endMhz   = m_centerMhz + effectiveBandwidthMhz() / 2.0;
    const double gridStep = effectiveGridStepMhz(w);
    const double firstLine = std::ceil(startMhz / gridStep) * gridStep;

    p.setPen(QPen(AetherSDR::ThemeManager::instance().color("color.spectrum.grid"), 1, Qt::DotLine));
    for (double f = firstLine; f <= endMhz; f += gridStep)
        p.drawLine(mhzToX(f), r.top(), mhzToX(f), r.bottom());
}

// ─── Spectrum line ────────────────────────────────────────────────────────────

void SpectrumWidget::drawSpectrum(QPainter& p, const QRect& r)
{
    // Crop first -- see the matching comment at renderGpuFrame()'s own
    // buildFftDisplayTrace() call.
    const QVector<float> croppedBins = croppedBinsForDisplay(displaySpectrumBins());
    const QVector<float>& fftBins =
        buildFftDisplayTrace(croppedBins,
                             qMax(2, r.width() * kFftDisplayOversample),
                             r.width());
    if (fftBins.isEmpty()) {
        p.setPen(AetherSDR::ThemeManager::instance().color("color.accent.dim"));
        p.drawText(r, Qt::AlignCenter, "No panadapter data — waiting for radio stream");
        return;
    }

    const int w = r.width();
    const int h = r.height();
    const int n = fftBins.size();

    // Heat-map ramp shared with the mini-pan — see gui/FftHeatMap.h.
    const auto heatColor = &AetherSDR::FftHeatMap::heatColor;

    // Pre-compute positions and normalized levels
    struct Pt { float x, y, t; };
    QVector<Pt> pts(n);
    for (int i = 0; i < n; ++i) {
        const float dbm  = fftBins[i];
        const float norm = qBound(0.0f, (m_refLevel - dbm) / m_dynamicRange, 1.0f);
        const float xFrac = n > 1 ? static_cast<float>(i) / static_cast<float>(n - 1) : 0.0f;
        pts[i].x = static_cast<float>(r.left()) + xFrac * static_cast<float>(w);
        pts[i].y = static_cast<float>(r.top())
            + qBound(0.0f, norm * static_cast<float>(h), static_cast<float>(h - 1));
        pts[i].t = 1.0f - norm;  // 0=noise floor, 1=strong signal
    }

    p.setRenderHint(QPainter::Antialiasing, true);

    // Mirror GPU-path semantics (renderGpuFrame, ~L5065): width 0 = "Off"
    // (line draw skipped); otherwise honor the slider with a cosmetic pen so
    // the requested pixel width survives high-DPI on Windows.
    const bool drawLine = m_fftLineWidth > 0.0f;
    QPen linePen;
    linePen.setCosmetic(true);
    linePen.setWidthF(m_fftLineWidth);
    linePen.setCapStyle(Qt::RoundCap);
    linePen.setJoinStyle(Qt::RoundJoin);

    if (m_fftHeatMap) {
        // Heat map fill: per-column vertical gradient from heat color at top to dark blue at base
        const int bottom = r.bottom();
        for (int i = 0; i < n - 1; ++i) {
            QPolygonF trapezoid;
            trapezoid << QPointF(pts[i].x, pts[i].y)
                      << QPointF(pts[i + 1].x, pts[i + 1].y)
                      << QPointF(pts[i + 1].x, bottom)
                      << QPointF(pts[i].x, bottom);

            float avgT = (pts[i].t + pts[i + 1].t) * 0.5f;
            QColor top = heatColor(avgT);
            const float swFillAlpha = m_fftFillAlpha;
            top.setAlphaF(swFillAlpha * AetherSDR::FftHeatMap::kTopAlphaScale);
            const QColor bot = AetherSDR::FftHeatMap::gradientBase(swFillAlpha);
            QLinearGradient grad(0, std::min(pts[i].y, pts[i + 1].y), 0, bottom);
            grad.setColorAt(0.0, top);
            grad.setColorAt(1.0, bot);
            p.setPen(Qt::NoPen);
            p.setBrush(grad);
            p.drawPolygon(trapezoid);
        }

        // Heat map line: per-segment coloring
        if (drawLine) {
            for (int i = 0; i < n - 1; ++i) {
                float avgT = (pts[i].t + pts[i + 1].t) * 0.5f;
                linePen.setColor(heatColor(avgT));
                p.setPen(linePen);
                p.drawLine(QPointF(pts[i].x, pts[i].y),
                           QPointF(pts[i + 1].x, pts[i + 1].y));
            }
        }
    } else {
        // Solid color fill + line
        QPainterPath linePath;
        linePath.moveTo(pts[0].x, pts[0].y);
        for (int i = 1; i < n; ++i) {
            linePath.lineTo(pts[i].x, pts[i].y);
        }

        QPainterPath fillPath(linePath);
        fillPath.lineTo(r.right(), r.bottom());
        fillPath.lineTo(r.left(),  r.bottom());
        fillPath.closeSubpath();

        const int alphaTop = static_cast<int>(200 * m_fftFillAlpha);
        const int alphaBot = static_cast<int>(60 * m_fftFillAlpha);
        QColor topColor(m_fftFillColor);
        topColor.setAlpha(alphaTop);
        QColor botColor = m_fftFillColor.darker(300);
        botColor.setAlpha(alphaBot);
        QLinearGradient grad(0, r.top(), 0, r.bottom());
        grad.setColorAt(0.0, topColor);
        grad.setColorAt(1.0, botColor);

        p.fillPath(fillPath, grad);
        if (drawLine) {
            linePen.setColor(m_fftFillColor);
            p.setPen(linePen);
            p.drawPath(linePath);
        }
    }

    p.setRenderHint(QPainter::Antialiasing, false);
}

// ─── Waterfall ────────────────────────────────────────────────────────────────

void SpectrumWidget::drawWaterfall(QPainter& p, const QRect& r)
{
    if (m_waterfall.isNull()) {
        p.fillRect(r, QColor::fromRgb(waterfallFloorRgb()));
        return;
    }

    // Ring buffer rendering: m_wfWriteRow is the newest row. Begin each
    // received-row interval at the previous completed sample position, then
    // close the residual one-row offset continuously. This makes the handoff
    // frame-identical instead of flashing the new top row into place.
    const int h = m_waterfall.height();
    const qreal sampleOffsetRows = m_waterfallScrollClock.isValid()
        ? m_waterfallScrollDistanceRows - waterfallScrollProgressRows()
        : 0.0;
    const qreal sourceStart = std::fmod(
        static_cast<qreal>(m_wfWriteRow) + sampleOffsetRows,
        static_cast<qreal>(h));
    const qreal firstRows = h - sourceStart;
    const qreal firstHeight = r.height() * firstRows / h;
    const qreal secondHeight = r.height() - firstHeight;

    p.save();
    p.setClipRect(r);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    p.drawImage(QRectF(r.x(), r.y(), r.width(), firstHeight),
                m_waterfall,
                QRectF(0, sourceStart, m_waterfall.width(), firstRows));
    if (sourceStart > 0.0 && secondHeight > 0.0) {
        p.drawImage(QRectF(r.x(), r.y() + firstHeight,
                           r.width(), secondHeight),
                    m_waterfall,
                    QRectF(0, 0, m_waterfall.width(), sourceStart));
    }
    p.restore();
}

// ─── Band plan overlay (bottom 8px of FFT area) ─────────────────────────────

void SpectrumWidget::drawBandPlan(QPainter& p, const QRect& specRect)
{
    const double startMhz = m_centerMhz - effectiveBandwidthMhz() / 2.0;
    const double endMhz   = m_centerMhz + effectiveBandwidthMhz() / 2.0;
    const int bandH = m_bandPlanFontSize + 4;  // scale strip height with font
    const int bandY = specRect.bottom() - bandH + 1;

    const auto& segments = m_bandPlanMgr ? m_bandPlanMgr->segments()
                                         : QVector<BandPlanManager::Segment>{};
    for (const auto& seg : segments) {
        if (seg.highMhz <= startMhz || seg.lowMhz >= endMhz) continue;

        const int x1 = mhzToX(std::max(seg.lowMhz, startMhz));
        const int x2 = mhzToX(std::min(seg.highMhz, endMhz));
        if (x2 <= x1) continue;

        // License class contrast: Extra-only = dim, wider access = brighter.
        // Fully opaque — mix segment color with dark background to simulate
        // the old alpha look without letting FFT fill bleed through.
        const QString& lic = seg.license;
        float blend = 0.6f;  // how much of the segment color to show
        if (lic == "E")          blend = 0.20f;
        else if (lic == "E,G")   blend = 0.40f;
        else if (lic.contains("T")) blend = 0.60f;
        else if (lic.isEmpty())  blend = 0.50f;

        const QColor bg(0x0a, 0x0a, 0x14);  // dark background
        QColor fill(
            static_cast<int>(seg.color.red()   * blend + bg.red()   * (1.0f - blend)),
            static_cast<int>(seg.color.green() * blend + bg.green() * (1.0f - blend)),
            static_cast<int>(seg.color.blue()  * blend + bg.blue()  * (1.0f - blend)),
            255);
        p.fillRect(x1, bandY, x2 - x1, bandH, fill);

        // Draw separator lines between adjacent segments
        p.setPen(AetherSDR::theme::withAlpha("color.background.0", 200));
        p.drawLine(x1, bandY, x1, bandY + bandH);

        // Label: mode + lowest license class allowed
        if (x2 - x1 > 20) {
            QFont f = p.font();
            f.setPointSize(m_bandPlanFontSize);
            f.setBold(true);
            p.setFont(f);

            // Determine lowest (least restrictive) license class
            QString lowestClass;
            if (lic.contains("T"))       lowestClass = "Tech";
            else if (lic.contains("G"))  lowestClass = "General";
            else if (lic == "E")         lowestClass = "Extra";

            QString label = seg.label;
            if (!lowestClass.isEmpty() && x2 - x1 > 60)
                label = QString("%1 %2").arg(seg.label, lowestClass);

            p.setPen(Qt::white);
            p.drawText(QRect(x1, bandY, x2 - x1, bandH),
                       Qt::AlignCenter, label);
        }
    }

    // Draw single-frequency spot markers (white circles) — issue #3339
    if (m_bandPlanShowSpots) {
        const auto& spots = m_bandPlanMgr ? m_bandPlanMgr->spots()
                                           : QVector<BandPlanManager::Spot>{};
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(Qt::white);
        for (const auto& spot : spots) {
            if (spot.freqMhz < startMhz || spot.freqMhz > endMhz) continue;
            const int sx = mhzToX(spot.freqMhz);
            p.drawEllipse(QPoint(sx, bandY + bandH / 2), 4, 4);
        }
        p.setRenderHint(QPainter::Antialiasing, false);
    }

    // Draw KiwiSDR DX Community spots (cyan diamonds)
    if (m_showKiwiDxSpots) {
        const auto& kiwiSpots = m_bandPlanMgr ? m_bandPlanMgr->kiwiDxSpots()
                                               : QVector<BandPlanManager::KiwiDxSpot>{};
        p.setRenderHint(QPainter::Antialiasing, true);
        const QColor kiwiColor = AetherSDR::ThemeManager::instance().color("color.accent.bright");
        p.setPen(QPen(kiwiColor, 1));
        QColor fill = kiwiColor;
        fill.setAlpha(220);
        p.setBrush(fill);
        const int cy = bandY + bandH / 2;
        for (const auto& spot : kiwiSpots) {
            if (spot.freqMhz < startMhz || spot.freqMhz > endMhz) continue;
            const int sx = mhzToX(spot.freqMhz);
            const QPoint points[4] = {
                QPoint(sx, cy - 4),
                QPoint(sx + 4, cy),
                QPoint(sx, cy + 4),
                QPoint(sx - 4, cy)
            };
            p.drawPolygon(points, 4);
        }
        p.setRenderHint(QPainter::Antialiasing, false);
    }
}

// ─── TNF markers ────────────────────────────────────────────────────────────

void SpectrumWidget::setTnfMarkers(const QVector<TnfMarker>& markers)
{
    const bool unchanged = [&] {
        if (m_tnfMarkers.size() != markers.size()) {
            return false;
        }
        for (int i = 0; i < markers.size(); ++i) {
            const auto& a = m_tnfMarkers.at(i);
            const auto& b = markers.at(i);
            if (a.id != b.id
                || std::abs(a.freqMhz - b.freqMhz) > 1.0e-7
                || a.widthHz != b.widthHz
                || a.depthDb != b.depthDb
                || a.permanent != b.permanent) {
                return false;
            }
        }
        return true;
    }();
    if (unchanged) {
        return;
    }
    m_tnfMarkers = markers;
    markFrequencyOverlayDirty("tnf");
}

void SpectrumWidget::setSpotMarkers(const QVector<SpotMarker>& markers)
{
    // Prune confirmed-spot cache to only entries still present in the new list.
    if (!m_spotConfirmedMs.isEmpty()) {
        QHash<QString, qint64> pruned;
        pruned.reserve(markers.size());
        for (const auto& m : markers) {
            const QString key = m.callsign + QChar('@') +
                                QString::number(qRound(m.freqMhz * 1000.0));
            auto it = m_spotConfirmedMs.find(key);
            if (it != m_spotConfirmedMs.end())
                pruned.insert(key, it.value());
        }
        m_spotConfirmedMs = std::move(pruned);
    }

    const bool spotsPainted =
        m_spotMarkersOnPan && (m_showSpots || m_showSHistory || m_showSHistoryQrm);
    bool visualChange = false;
    if (spotsPainted) {
        const double bwMhz = effectiveBandwidthMhz();
        if (std::isfinite(m_centerMhz) && std::isfinite(bwMhz) && bwMhz > 0.0) {
            // Margin covers the 3 kHz S-History override neighborhood too.
            const double halfSpan = bwMhz * 0.5 + 0.005;
            visualChange = !spotMarkersVisuallyEqualInRange(
                m_spotMarkers, markers,
                m_centerMhz - halfSpan, m_centerMhz + halfSpan);
        } else {
            visualChange = !spotMarkersVisuallyEqual(m_spotMarkers, markers);
        }
    }
    m_spotMarkers = markers;
    if (!visualChange) {
        return;
    }
    // Input can arrive before the next paint. Never resolve an old label
    // against a different station in the replacement vector.
    m_spotClickRects.clear();
    m_spotClusters.clear();
    markFrequencyOverlayDirty("spots");
}

void SpectrumWidget::setWsjtxMarkers(const QVector<WsjtxMarker>& markers)
{
    // MainWindow pushes an updated list on every WSJT-X Status (roughly once
    // per decode cycle, more often while transmitting) — skip the overlay
    // texture rebuild when nothing actually moved, matching setSpotMarkers()
    // above.
    const bool visualChange = [&] {
        if (m_wsjtxMarkers.size() != markers.size()) return true;
        for (int i = 0; i < markers.size(); ++i) {
            const auto& a = m_wsjtxMarkers.at(i);
            const auto& b = markers.at(i);
            if (a.id != b.id || a.transmitting != b.transmitting ||
                a.mode != b.mode ||
                std::abs(a.dialFreqHz - b.dialFreqHz) > 0.5 ||
                std::abs(a.rxFreqHz - b.rxFreqHz) > 0.5 ||
                std::abs(a.txFreqHz - b.txFreqHz) > 0.5) {
                return true;
            }
        }
        return false;
    }();
    m_wsjtxMarkers = markers;
    if (!visualChange) {
        return;
    }
    markFrequencyOverlayDirty("wsjtx");
}

void SpectrumWidget::setSHistoryMarkers(const QVector<SpotMarker>& markers)
{
    const bool sHistPainted = m_spotMarkersOnPan
        && (m_showSHistory || m_showSHistoryQrm || (m_showSpots && m_smartSpotFilter));
    bool visualChange = false;
    if (sHistPainted && m_showSpots && m_smartSpotFilter) {
        // Even an offscreen voice entry enables dimming of unmatched spots.
        visualChange = !spotMarkersVisuallyEqual(m_sHistoryMarkers, markers);
        if (visualChange) {
            // Spots the outgoing list confirmed were confirmed until now, however
            // long ago the layer was painted.
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            for (const QString& key : std::as_const(m_spotsMatchedAtPaint)) {
                m_spotConfirmedMs[key] = nowMs;
            }
        }
    } else if (sHistPainted) {
        const double bwMhz = effectiveBandwidthMhz();
        if (std::isfinite(m_centerMhz) && std::isfinite(bwMhz) && bwMhz > 0.0) {
            const double halfSpan = bwMhz * 0.5 + 0.005;
            visualChange = !spotMarkersVisuallyEqualInRange(
                m_sHistoryMarkers, markers,
                m_centerMhz - halfSpan, m_centerMhz + halfSpan);
        } else {
            visualChange = !spotMarkersVisuallyEqual(m_sHistoryMarkers, markers);
        }
    }
    m_sHistoryMarkers = markers;
    if (!visualChange) {
        return;
    }
    markFrequencyOverlayDirty("sHistory");
}

void SpectrumWidget::setSwrSweepPoints(const QVector<SwrSweepPoint>& points,
                                       bool running,
                                       double currentFreqMhz,
                                       const QString& sourceLabel)
{
    m_swrSweepPoints = points;
    m_swrSweepRunning = running;
    m_swrSweepCurrentFreqMhz = currentFreqMhz;
    m_swrSweepSourceLabel = sourceLabel;
    markFrequencyOverlayDirty("swrSweep");
}

void SpectrumWidget::clearSwrSweepPoints()
{
    if (m_swrSweepPoints.isEmpty() && !m_swrSweepRunning
        && m_swrSweepCurrentFreqMhz < 0.0 && m_swrSweepSourceLabel.isEmpty()) {
        return;
    }
    m_swrSweepPoints.clear();
    m_swrSweepRunning = false;
    m_swrSweepCurrentFreqMhz = -1.0;
    m_swrSweepSourceLabel.clear();
    markFrequencyOverlayDirty("swrSweep");
}

void SpectrumWidget::setNotchCapabilities(int maxNotches, bool hasDepth,
                                          int minWidthHz, int maxWidthHz)
{
    m_maxNotchFilters = std::max(0, maxNotches);
    m_notchHasDepth = hasDepth;
    // Guard the ordering rather than trusting it: these come from a backend,
    // and an inverted pair would make std::clamp in the drag path undefined.
    if (minWidthHz > 0 && maxWidthHz > minWidthHz) {
        m_notchMinWidthHz = minWidthHz;
        m_notchMaxWidthHz = maxWidthHz;
    }
}

void SpectrumWidget::setTnfGlobalEnabled(bool on)
{
    if (m_tnfGlobalEnabled == on) {
        return;
    }
    m_tnfGlobalEnabled = on;
    markFrequencyOverlayDirty("tnf");
}

void SpectrumWidget::drawTnfMarkers(QPainter& p, const QRect& specRect,
                                    const QRect& wfRect)
{
    if (m_tnfMarkers.isEmpty()) return;

    // Opt-in mirror of the notch band in the waterfall (sibling of Extended
    // Passband). The band itself -- fill, hatch and both edge lines -- is
    // reproduced exactly, so the extended part is the same object seen further
    // down rather than a fainter cousin of it. Only the drag triangle stays
    // behind: it is a grab handle, the notch is draggable in the FFT area
    // alone, and a second one over the waterfall would advertise a control
    // that isn't there.
    const bool extendToWaterfall = m_extendedTnf && !wfRect.isEmpty();

    const auto drawDepthHatch = [&](const QRect& rect, const QColor& color, int left, int right, int spacing) {
        if (rect.isEmpty()) {
            return;
        }
        p.save();
        p.setClipRect(rect);
        p.setPen(QPen(color, 1));
        const int height = rect.height();
        // Seed at a whole number of `spacing` steps back from `left`, not at
        // `left - height`. Each 45-degree line crosses the band at a height of
        // (left - x) above the bottom edge, so seeding from the rect's own
        // height puts the rungs at a phase of (height % spacing) -- different
        // for the spectrum and waterfall bands, which have different heights,
        // leaving the extended copy visibly out of step with the original.
        // Rounding the seed UP to a multiple of spacing pins the first rung to
        // each band's bottom edge and still starts far enough left to cover it.
        const int steps = (height + spacing - 1) / spacing;
        for (int x = left - steps * spacing; x < right; x += spacing) {
            p.drawLine(x, rect.bottom(), x + height, rect.top());
        }
        p.restore();
    };

    for (const auto& tnf : m_tnfMarkers) {
        const int cx = mhzToX(tnf.freqMhz);
        const int halfW = std::max(2, mhzToX(tnf.freqMhz + tnf.widthHz / 2.0e6) - cx);
        const int left = cx - halfW;
        const int right = cx + halfW;

        // Skip if fully off-screen
        if (right < 0 || left > width()) continue;

        // Permanent = green, temporary = yellow
        const QColor baseColor = tnfColor(tnf);
        const QColor fillColor = tnfFillColor(tnf);
        const QColor lineColor = tnfLineColor(tnf);
        const int hatchSpacing = (tnf.depthDb <= 1) ? 12 : (tnf.depthDb == 2 ? 8 : 5);

        // One renderer for both regions. The waterfall copy has to be
        // indistinguishable from the spectrum one, and the edge lines are most
        // of what a narrow notch actually shows -- fill (alpha 40) and a 45
        // degree hatch alone read as a dashed line, not a band. Drawing the two
        // from one lambda is what keeps them identical; the first cut hand-rolled
        // the waterfall copy without the edges and promptly looked wrong.
        const auto drawBand = [&](int top, int height) {
            p.fillRect(left, top, right - left, height, fillColor);
            drawDepthHatch(QRect(left, top, right - left, height), lineColor, left, right, hatchSpacing);
            p.setPen(QPen(lineColor, 1, Qt::SolidLine));
            p.drawLine(left, top, left, top + height - 1);
            p.drawLine(right, top, right, top + height - 1);
        };

        drawBand(specRect.top(), specRect.height());
        if (extendToWaterfall) {
            drawBand(wfRect.top(), wfRect.height());
        }

        // Center triangle (grab handle) at top of spectrum
        const int triH = 8 + tnf.depthDb * 2;  // bigger triangle for deeper notch
        QPolygon tri;
        tri << QPoint(cx - 5, specRect.top())
            << QPoint(cx + 5, specRect.top())
            << QPoint(cx, specRect.top() + triH);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(baseColor.red(), baseColor.green(), baseColor.blue(), m_tnfGlobalEnabled ? 200 : 80));
        p.drawPolygon(tri);
    }
}

const SpectrumWidget::TnfMarker* SpectrumWidget::tnfMarkerById(int id) const
{
    for (const auto& tnf : m_tnfMarkers) {
        if (tnf.id == id) {
            return &tnf;
        }
    }
    return nullptr;
}

QColor SpectrumWidget::tnfColor(const TnfMarker& tnf) const
{
    return tnf.permanent ? AetherSDR::ThemeManager::instance().color("color.accent.success") : AetherSDR::ThemeManager::instance().color("color.accent.warning");
}

QColor SpectrumWidget::tnfFillColor(const TnfMarker& tnf) const
{
    const QColor baseColor = tnfColor(tnf);
    const int alpha = m_tnfGlobalEnabled ? 40 : 15;
    return QColor(baseColor.red(), baseColor.green(), baseColor.blue(), alpha);
}

QColor SpectrumWidget::tnfLineColor(const TnfMarker& tnf) const
{
    const QColor baseColor = tnfColor(tnf);
    const int alpha = m_tnfGlobalEnabled ? 160 : 70;
    const QColor bgBase(0x0f, 0x0f, 0x1a);
    const auto blend = [alpha](int bg, int fg) {
        return (bg * (255 - alpha) + fg * alpha) / 255;
    };
    return QColor(blend(bgBase.red(), baseColor.red()),
                  blend(bgBase.green(), baseColor.green()),
                  blend(bgBase.blue(), baseColor.blue()));
}

void SpectrumWidget::updateTnfHoverPopup()
{
    const TnfMarker* tnf = tnfMarkerById(m_hoveredTnfId);
    if (!tnf || m_cursorPos.x() < 0 || m_cursorPos.y() < 0) {
        if (m_tnfHoverPopup) {
            m_tnfHoverPopup->hide();
        }
        return;
    }

    const QString title = QStringLiteral("RF Tracking Notch");
    const QString freq = QString("%1 MHz").arg(formatFlagFrequency(tnf->freqMhz));
    const QString widthText = QString("%1 Hz Wide").arg(tnf->widthHz);
    // The popup is dark in every theme, so a temporary notch takes its warning
    // color from the popup's own scope.
    const QColor baseColor = tnf->permanent
        ? tnfColor(*tnf)
        : AetherSDR::ThemeManager::instance().color(m_tnfHoverPopup, QStringLiteral("color.accent.warning"));
    QColor fillBase(0x0f, 0x0f, 0x1a, 220);
    fillBase.setRed((fillBase.red() * 3 + baseColor.red()) / 4);
    fillBase.setGreen((fillBase.green() * 3 + baseColor.green()) / 4);
    fillBase.setBlue((fillBase.blue() * 3 + baseColor.blue()) / 4);
    const QColor lineColor = baseColor.lighter(115);

    const QString html = QString(
        "<div style='font-size:9pt; font-weight:600;'>%1</div>"
        "<div style='font-size:11pt;'>%2</div>"
        "<div style='font-size:11pt;'>%3</div>")
            .arg(title, freq, widthText);

    m_tnfHoverPopup->setStyleSheet(QString(
        "QLabel {"
        " background-color: rgba(%1,%2,%3,%4);"
        " color: rgb(%5,%6,%7);"
        " border: 1px solid rgb(%5,%6,%7);"
        " border-radius: 2px;"
        " }")
            .arg(fillBase.red())
            .arg(fillBase.green())
            .arg(fillBase.blue())
            .arg(fillBase.alpha())
            .arg(lineColor.red())
            .arg(lineColor.green())
            .arg(lineColor.blue()));
    m_tnfHoverPopup->setText(html);
    m_tnfHoverPopup->adjustSize();

    const QSize boxSize = m_tnfHoverPopup->sizeHint();
    int left = m_cursorPos.x() + 12;
    if (left + boxSize.width() > width()) {
        left = m_cursorPos.x() - boxSize.width() - 4;
    }
    int top = m_cursorPos.y() - boxSize.height() - 4;
    if (top < m_topInset) {
        top = std::min(height() - boxSize.height(), m_cursorPos.y() + 16);
    }
    m_tnfHoverPopup->move(left, top);
    m_tnfHoverPopup->show();
    m_tnfHoverPopup->raise();
}

int SpectrumWidget::tnfAtPixel(int x, int preferredId) const
{
    const auto containsPixel = [this, x](const TnfMarker& tnf) {
        const int cx = mhzToX(tnf.freqMhz);
        const int halfW = std::max(2, mhzToX(tnf.freqMhz + tnf.widthHz / 2.0e6) - cx);
        const int left = cx - halfW - 3;
        const int right = cx + halfW + 3;
        return x >= left && x <= right;
    };

    if (preferredId >= 0) {
        if (const TnfMarker* preferredTnf = tnfMarkerById(preferredId)) {
            if (containsPixel(*preferredTnf)) {
                return preferredId;
            }
        }
    }

    int bestId = -1;
    int bestDistance = INT_MAX;
    for (int i = m_tnfMarkers.size() - 1; i >= 0; --i) {
        const TnfMarker& tnf = m_tnfMarkers[i];
        if (!containsPixel(tnf)) {
            continue;
        }

        const int distance = std::abs(x - mhzToX(tnf.freqMhz));
        if (distance < bestDistance) {
            bestDistance = distance;
            bestId = tnf.id;
        }
    }
    return bestId;
}

// ─── VFO marker (filter passband + tuned frequency line) ──────────────────────

static QString spotMarkerTooltip(const SpectrumWidget::SpotMarker& sm)
{
    if (sm.source == QStringLiteral("EiBi")) {
        QString tip = QStringLiteral("<b>%1</b> &nbsp;<b>%2 MHz</b>")
            .arg(sm.callsign.toHtmlEscaped())
            .arg(sm.freqMhz, 0, 'f', 4);

        if (!sm.comment.isEmpty()) {
            const QStringList parts = sm.comment.split(QStringLiteral(" | "));
            QStringList lines;
            lines.reserve(parts.size());
            for (const QString& part : parts) {
                lines << part.toHtmlEscaped();
            }
            if (!lines.isEmpty()) {
                tip += QStringLiteral("<br>") + lines.join(QStringLiteral("<br>"));
            }
        }
        tip += QStringLiteral("<br><small style='color:%1;'>Source: EiBi Shortwave Schedules (eibispace.de)</small>")
                   .arg(AetherSDR::ThemeManager::instance().color(QStringLiteral("color.text.label")).name());
        return tip;
    }

    QString tip = QString("<b>%1</b>  %2 MHz").arg(sm.callsign).arg(sm.freqMhz, 0, 'f', 4);
    if (!sm.source.isEmpty())
        tip += QString("<br>Source: %1").arg(sm.source);
    if (!sm.spotterCallsign.isEmpty())
        tip += QString("<br>Spotter: %1").arg(sm.spotterCallsign);
    if (!sm.comment.isEmpty())
        tip += QString("<br>%1").arg(sm.comment);
    if (sm.timestampMs > 0)
        tip += QString("<br>Spotted: %1 UTC").arg(
            QDateTime::fromMSecsSinceEpoch(sm.timestampMs, QTimeZone::utc()).toString("yyyy-MM-dd HH:mm:ss"));
    return tip;
}

void SpectrumWidget::drawSpotMarkers(QPainter& p, const QRect& specRect)
{
    // Merge DX spots, Signal History markers, and QRM History markers.
    // Each category is gated by its own flag.  S-History markers within 3 kHz of
    // an active DX spot are suppressed — the spot carries richer callsign/DXCC info.
    QVector<SpotMarker> allMarkers;
    if (m_showSpots) { allMarkers = m_spotMarkers; }
    if (m_showSHistory || m_showSHistoryQrm) {
        constexpr double kSpotOverrideMhz = 0.003;
        for (const auto& sh : m_sHistoryMarkers) {
            const bool isQrm = (sh.source == QStringLiteral("QRM"));
            if (isQrm  && !m_showSHistoryQrm) { continue; }
            if (!isQrm && !m_showSHistory)    { continue; }
            bool masked = false;
            for (const auto& sp : m_spotMarkers) {
                if (std::abs(sh.freqMhz - sp.freqMhz) < kSpotOverrideMhz) {
                    masked = true;
                    break;
                }
            }
            if (!masked) { allMarkers.append(sh); }
        }
    }
    m_spotClickRects.clear();
    m_spotClusters.clear();
    m_spotsMatchedAtPaint.clear();
    m_spotFilterRefresh.stop();
    if (allMarkers.isEmpty()) return;

    // Smart Spot Filter: cache S-History voice frequencies for O(n) per spot.
    // Hoist the current timestamp once — used for warmup check and per-spot
    // confirmation cache, avoiding repeated syscalls at frame rate.
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const qint64 smartFilterWarmupMs = static_cast<qint64>(m_smartSpotFilterDelayS) * 1000;
    const bool smartFilterReady = m_smartSpotFilter &&
        (nowMs - m_smartSpotFilterEnabledMs) >= smartFilterWarmupMs;
    // A cached layer can outlive both the warmup and the last confirmation.
    // Repaint once at the next change even when no new spots arrive.
    qint64 refreshMs = m_smartSpotFilter && m_showSpots && !smartFilterReady
        ? smartFilterWarmupMs - (nowMs - m_smartSpotFilterEnabledMs) : 0;
    QVector<double> sHistVoiceFreqs;
    if (smartFilterReady) {
        for (const auto& sh : m_sHistoryMarkers) {
            if (sh.source != QStringLiteral("QRM"))
                sHistVoiceFreqs.append(sh.freqMhz);
        }
    }

    QFont spotFont = p.font();
    spotFont.setPixelSize(m_spotFontSize);
    spotFont.setBold(true);
    p.setFont(spotFont);
    const QFontMetrics fm(spotFont);

    // Label-geometry constants.  Extracted from inline literals so the
    // padding and inter-label spacing can be tuned in one place (#2622).
    constexpr int kSpotLabelHPad = 6;   // horizontal padding inside each label
    constexpr int kSpotLabelVPad = 2;   // vertical padding inside each label
    constexpr int kSpotLabelGap  = 2;   // inter-label gap (collision only — not painted)

    // Starting Y position based on percentage setting
    const int startY = specRect.top() + specRect.height() * m_spotStartPct / 100;
    const int th = fm.height() + kSpotLabelVPad;
    // Each label occupies th + kSpotLabelGap of vertical space once the
    // collision-nudge gap is included, so m_spotMaxLevels keeps meaning
    // "this many labels stack" rather than shrinking by the gap factor.
    const int maxBottom = startY + (th + kSpotLabelGap) * m_spotMaxLevels;

    // Track label positions to avoid overlap and for click detection
    QVector<QRect> placed;

    // Track which spots overflow (can't be placed within max levels)
    // Key: x pixel position (quantized to label width), Value: list of overflowed spots
    QMap<int, QVector<SpotMarker>> overflowGroups;
    constexpr int ClusterBinWidth = 40;  // pixels — spots within this range cluster together

    int mIdx = 0;
    for (const auto& spot : allMarkers) {
        const int x = mhzToX(spot.freqMhz);
        // Cull at the content edge: a spot past the tape would be laid out
        // invisibly under the opaque strip while still consuming a cluster
        // bin — demoting a real visible spot into the "+N" overflow (#3482).
        if (x < 0 || x > contentWidth()) { ++mIdx; continue; }

        // Color priority: override → DXCC → spot-provided → default cyan
        QColor col(0x00, 0xb4, 0xd8);  // default cyan
        if (m_spotOverrideColors) {
            col = m_spotColor;
        } else if (spot.dxccColor.isValid()) {
            col = spot.dxccColor;
        } else if (!spot.color.isEmpty() && spot.color.startsWith('#')) {
            QColor parsed(spot.color);
            if (parsed.isValid()) col = parsed;
        }

        // Draw callsign label
        const QString label = spot.callsign;
        const int tw = fm.horizontalAdvance(label) + kSpotLabelHPad;

        // Start at configured position, nudge down to avoid overlap.
        // Re-scan from the start after each nudge to handle cases where
        // nudging past label A lands on top of label B.
        QRect labelRect(x - tw / 2, startY, tw, th);
        bool collision = true;
        while (collision) {
            collision = false;
            for (const auto& r : placed) {
                if (labelRect.intersects(r.adjusted(0, -kSpotLabelGap, 0, kSpotLabelGap))) {
                    labelRect.moveTop(r.bottom() + kSpotLabelGap + 1);
                    collision = true;
                    break;
                }
            }
        }
        // Overflow — collect for cluster badge
        if (labelRect.bottom() > maxBottom) {
            int bin = x / ClusterBinWidth;
            overflowGroups[bin].append(spot);
            ++mIdx;
            continue;
        }

        // Determine draw opacity.
        // QRM markers: always 30%.  Smart-filter unmatched/expired spots: user-configurable (default 20%).  Normal: 100%.
        const bool isQrm    = (spot.source == QStringLiteral("QRM"));
        const bool isMemory = (spot.source == QStringLiteral("Memory"));
        bool dimForFilter = false;
        if (!isQrm && !isMemory && smartFilterReady && !sHistVoiceFreqs.isEmpty()) {
            // Only apply to voice/SSB spots; leave CW/digital at full opacity.
            const QString mu = spot.mode.toUpper();
            const bool isDigital = mu.contains("CW")   || mu.contains("FT")  ||
                                   mu.contains("JS8")  || mu.contains("PSK") ||
                                   mu.contains("RTTY") || mu.contains("WSPR");
            if (!isDigital) {
                // ±N Hz of detected signal start — user-configurable via the
                // "Filter Match Window" slider in SpotHub Display. (#2609)
                const double matchMhz = m_smartSpotFilterMatchHz / 1.0e6;
                constexpr qint64 kConfirmGraceMs = 120000; // 2 min grace after last confirmation
                const QString spotKey = spot.callsign + QChar('@') +
                                        QString::number(qRound(spot.freqMhz * 1000.0));
                bool matched = false;
                for (double shFreq : sHistVoiceFreqs) {
                    if (std::abs(spot.freqMhz - shFreq) <= matchMhz) {
                        matched = true;
                        break;
                    }
                }
                if (matched) {
                    m_spotConfirmedMs[spotKey] = nowMs;
                    m_spotsMatchedAtPaint.insert(spotKey);
                } else {
                    const qint64 lastConfirmed = m_spotConfirmedMs.value(spotKey, 0);
                    const qint64 remainingMs = kConfirmGraceMs - (nowMs - lastConfirmed);
                    if (remainingMs > 0) {
                        matched = true;
                        if (refreshMs == 0 || remainingMs < refreshMs) {
                            refreshMs = remainingMs;
                        }
                    }
                }
                dimForFilter = !matched;
            }
        }
        const double dimOpacity = 1.0 - m_smartSpotFilterOpacity / 100.0;
        const double drawOpacity = isQrm ? 0.3 : (dimForFilter ? dimOpacity : 1.0);
        if (drawOpacity < 1.0) p.setOpacity(drawOpacity);

        // Draw vertical tick line from bottom of spectrum up to the label
        if (m_spotShowLines) {
            p.setPen(QPen(QColor(col.red(), col.green(), col.blue(), 120), 1, Qt::DotLine));
            p.drawLine(x, specRect.bottom(), x, labelRect.bottom());
        }

        placed.append(labelRect);
        // History entries must remain non-DX hits when the DX list grows
        // offscreen or its display is disabled.
        const int dxIndex = m_showSpots && mIdx < m_spotMarkers.size() ? mIdx : -1;
        m_spotClickRects.append({labelRect, spot.freqMhz, dxIndex, spot.callsign});

        // Background pill — local Override Background color wins when on
        // (#768).  When off, fall through to the protocol-supplied
        // `background_color` field if the spot carries one (#2550).  The
        // #AARRGGBB form encodes alpha directly so no separate opacity
        // multiplier is applied — the upstream tool's choice is honored.
        // Opacity for QRM markers / smart-filter dimming is set above
        // (drawOpacity block) so the pill participates in the same
        // opacity as the label.
        if (m_spotOverrideBg) {
            int bgAlpha = m_spotBgOpacity * 255 / 100;
            QColor bgCol = m_spotBgColor;
            bgCol.setAlpha(bgAlpha);
            p.setPen(Qt::NoPen);
            p.setBrush(bgCol);
            p.drawRoundedRect(labelRect, 3, 3);
        } else if (!spot.backgroundColor.isEmpty()
                   && spot.backgroundColor.startsWith('#')) {
            QColor bgCol(spot.backgroundColor);
            if (bgCol.isValid()) {
                p.setPen(Qt::NoPen);
                p.setBrush(bgCol);
                p.drawRoundedRect(labelRect, 3, 3);
            }
        }

        // Text
        p.setPen(col);
        p.drawText(labelRect, Qt::AlignCenter, label);

        if (drawOpacity < 1.0) p.setOpacity(1.0);
        ++mIdx;
    }

    // Draw cluster badges for overflow groups
    if (!overflowGroups.isEmpty()) {
        QFont badgeFont = spotFont;
        badgeFont.setPixelSize(m_spotFontSize - 2);
        p.setFont(badgeFont);
        const QFontMetrics bfm(badgeFont);

        for (auto it = overflowGroups.constBegin(); it != overflowGroups.constEnd(); ++it) {
            const auto& spots = it.value();
            if (spots.isEmpty()) continue;

            // Position badge at average x of the group, at maxBottom
            int avgX = 0;
            for (const auto& s : spots)
                avgX += mhzToX(s.freqMhz);
            avgX /= spots.size();

            const QString badgeText = QString("+%1").arg(spots.size());
            const int bw = bfm.horizontalAdvance(badgeText) + 10;
            QRect badgeRect(avgX - bw / 2, maxBottom + 2, bw, th);

            // Nudge horizontally to avoid overlapping other badges/labels
            for (const auto& r : placed) {
                if (badgeRect.intersects(r))
                    badgeRect.moveLeft(r.right() + 3);
            }
            placed.append(badgeRect);

            // Draw badge with distinct style
            p.setPen(Qt::NoPen);
            p.setBrush(AetherSDR::theme::withAlpha("color.background.2", 200));
            p.drawRoundedRect(badgeRect, 3, 3);

            p.setPen(AetherSDR::ThemeManager::instance().color("color.accent.warning"));  // amber text
            p.drawText(badgeRect, Qt::AlignCenter, badgeText);

            // Store for click detection
            SpotCluster cluster;
            cluster.rect = badgeRect;
            cluster.spots = spots;
            m_spotClusters.append(cluster);
        }

        p.setFont(spotFont);  // restore spot font
    }

    p.setFont(QFont());  // restore default

    if (refreshMs > 0) {
        m_spotFilterRefresh.start(static_cast<int>(
            std::min<qint64>(refreshMs, std::numeric_limits<int>::max())));
    }

    // Re-show tooltip for the hovered spot after every rect rebuild. Without
    // this, the jitter in spot label positions (collision-nudge cascade) causes
    // Qt to hide the tooltip each repaint because the registered rect shifts
    // slightly. Called via QueuedConnection because drawSpotMarkers runs on the
    // render thread; QToolTip must be touched on the main thread. (#2553)
    if (!m_hoveredSpotKey.isEmpty() && !m_tooltipRefreshPending) {
        m_tooltipRefreshPending = true;
        QMetaObject::invokeMethod(this, [this]() {
            m_tooltipRefreshPending = false;
            if (m_hoveredSpotKey.isEmpty()) return;
            const QPoint cursorPos = QCursor::pos();
            for (const auto& hr : m_spotClickRects) {
                const QString key = hr.callsign + QChar('@')
                    + QString::number(qRound(hr.freqMhz * 1000.0));
                if (key != m_hoveredSpotKey) continue;
                if (!hr.rect.contains(mapFromGlobal(cursorPos))) continue;
                if (hr.markerIndex >= 0 && hr.markerIndex < m_spotMarkers.size()) {
                    if (hr.rect != m_lastTooltipRect) {
                        m_lastTooltipRect = hr.rect;
                        QToolTip::showText(cursorPos + QPoint(0, 20),
                                           spotMarkerTooltip(m_spotMarkers[hr.markerIndex]),
                                           this, hr.rect);
                    }
                }
                break;
            }
        }, Qt::QueuedConnection);
    }
}

QRect SpectrumWidget::leftOccludedRect() const
{
    if (m_overlayMenu && m_overlayMenu->isVisible())
        return m_overlayMenu->geometry();
    return {};
}

void SpectrumWidget::drawSwrSweep(QPainter& p, const QRect& specRect)
{
    if (m_swrSweepPoints.isEmpty())
        return;

    const int rightEdge = specRect.right() - DBM_STRIP_W - 8;
    const int plotLeft = specRect.left() + 8;
    const int plotHeight = qBound(42, specRect.height() / 5, 64);

    int wantedTop = specRect.top() + m_topInset + 6;
    bool sawVfo = false;
    for (auto it = m_vfoWidgets.cbegin(); it != m_vfoWidgets.cend(); ++it) {
        auto* vfo = it.value();
        if (!vfo || !vfo->isVisible())
            continue;
        sawVfo = true;
        wantedTop = qMax(wantedTop, vfo->geometry().bottom() + 8);
    }
    if (!sawVfo && !m_sliceOverlays.isEmpty())
        wantedTop = specRect.top() + m_topInset + 96;

    const int minTop = specRect.top() + m_topInset + 6;
    const int maxTop = qMax(minTop, specRect.bottom() - plotHeight - 8);
    const int plotTop = qBound(minTop, wantedTop, maxTop);
    const QRect plotRect(plotLeft, plotTop,
                         qMax(0, rightEdge - plotLeft), plotHeight);
    if (plotRect.width() < 80 || plotRect.height() < 28)
        return;

    struct ValidSweepPoint {
        double freqMhz{0.0};
        float swr{1.0f};
    };
    QVector<ValidSweepPoint> validPoints;
    validPoints.reserve(m_swrSweepPoints.size());

    int bestPointIndex = -1;
    double bestFreqMhz = 0.0;
    float bestSwr = 0.0f;
    float maxSwr = 3.0f;
    for (const auto& point : m_swrSweepPoints) {
        if (!std::isfinite(static_cast<double>(point.swr))
            || !std::isfinite(static_cast<double>(point.freqMhz))) {
            continue;
        }

        const float swr = qMax(1.0f, point.swr);
        if (bestPointIndex < 0 || swr < bestSwr) {
            bestPointIndex = validPoints.size();
            bestSwr = swr;
            bestFreqMhz = point.freqMhz;
        }

        maxSwr = qMax(maxSwr, swr);
        validPoints.append({point.freqMhz, swr});
    }
    const bool hasBest = bestPointIndex >= 0;
    maxSwr = qBound(2.0f, std::ceil(maxSwr * 2.0f) / 2.0f, 10.0f);
    constexpr float minSwr = 1.0f;
    const float logRange = qMax(0.1f, static_cast<float>(std::log(maxSwr / minSwr)));

    auto yForSwr = [&](float swr) {
        const float clipped = qBound(minSwr, swr, maxSwr);
        const float frac = static_cast<float>(std::log(clipped / minSwr)) / logRange;
        return plotRect.bottom() - frac * plotRect.height();
    };

    struct BandwidthSpan {
        bool valid{false};
        float threshold{0.0f};
        double lowMhz{0.0};
        double highMhz{0.0};
    };

    auto interpolateThreshold = [](const ValidSweepPoint& a,
                                   const ValidSweepPoint& b,
                                   float threshold) {
        const double denom = static_cast<double>(b.swr) - static_cast<double>(a.swr);
        if (std::abs(denom) < 1.0e-9)
            return (a.freqMhz + b.freqMhz) * 0.5;

        const double frac = qBound(0.0,
                                   (static_cast<double>(threshold) - a.swr) / denom,
                                   1.0);
        return a.freqMhz + (b.freqMhz - a.freqMhz) * frac;
    };

    auto spanForThreshold = [&](float threshold) {
        BandwidthSpan span;
        span.threshold = threshold;
        if (bestPointIndex < 0 || validPoints.size() < 2
            || validPoints[bestPointIndex].swr > threshold) {
            return span;
        }

        int left = bestPointIndex;
        while (left > 0 && validPoints[left - 1].swr <= threshold)
            --left;

        int right = bestPointIndex;
        while (right + 1 < validPoints.size() && validPoints[right + 1].swr <= threshold)
            ++right;

        span.lowMhz = (left == 0)
            ? validPoints.first().freqMhz
            : interpolateThreshold(validPoints[left - 1], validPoints[left], threshold);
        span.highMhz = (right == validPoints.size() - 1)
            ? validPoints.last().freqMhz
            : interpolateThreshold(validPoints[right], validPoints[right + 1], threshold);
        span.valid = std::isfinite(span.lowMhz)
            && std::isfinite(span.highMhz)
            && span.highMhz > span.lowMhz;
        return span;
    };

    const BandwidthSpan bw15 = spanForThreshold(1.5f);
    const BandwidthSpan bw20 = spanForThreshold(2.0f);

    auto formatBandwidth = [](double widthMhz) {
        const double khz = widthMhz * 1000.0;
        if (khz >= 1000.0)
            return QStringLiteral("%1 MHz").arg(widthMhz, 0, 'f', 2);
        if (khz >= 100.0)
            return QStringLiteral("%1 kHz").arg(khz, 0, 'f', 0);
        return QStringLiteral("%1 kHz").arg(khz, 0, 'f', 1);
    };

    p.save();
    p.setClipRect(specRect);
    p.setRenderHint(QPainter::Antialiasing, true);

    p.setPen(Qt::NoPen);
    p.setBrush(AetherSDR::theme::withAlpha("color.background.0", 190));
    p.drawRoundedRect(plotRect, 3, 3);

    auto fillThresholdBand = [&](float lowSwr, float highSwr, const QColor& color) {
        const float high = qMin(highSwr, maxSwr);
        if (high <= lowSwr)
            return;
        const qreal top = yForSwr(high);
        const qreal bottom = yForSwr(lowSwr);
        p.fillRect(QRectF(plotRect.left(), top, plotRect.width(), bottom - top), color);
    };
    fillThresholdBand(1.0f, 1.5f, AetherSDR::theme::withAlpha("color.accent.success", 28));
    fillThresholdBand(1.5f, 2.0f, AetherSDR::theme::withAlpha("color.accent.warning", 22));
    fillThresholdBand(2.0f, maxSwr, AetherSDR::theme::withAlpha("color.accent.danger", 16));

    p.setPen(QPen(AetherSDR::theme::withAlpha("color.text.secondary", 120), 1, Qt::DotLine));
    const float gridSwrs[] = {1.5f, 2.0f, 3.0f, 5.0f, 10.0f};
    for (float gridSwr : gridSwrs) {
        if (gridSwr < maxSwr)
            p.drawLine(plotRect.left(), yForSwr(gridSwr), plotRect.right(), yForSwr(gridSwr));
    }

    struct PlotPoint {
        QPointF pos;
        double freqMhz{0.0};
        float swr{1.0f};
    };
    QVector<PlotPoint> visiblePoints;
    int bestVisibleIndex = -1;
    QPolygonF poly;
    for (int i = 0; i < validPoints.size(); ++i) {
        const auto& point = validPoints[i];
        const int x = mhzToX(point.freqMhz);
        if (x < plotRect.left() - 4 || x > plotRect.right() + 4)
            continue;
        const QPointF pos(x, yForSwr(point.swr));
        if (i == bestPointIndex)
            bestVisibleIndex = visiblePoints.size();
        visiblePoints.append({pos, point.freqMhz, point.swr});
        poly << pos;
    }

    if (poly.size() >= 2) {
        QPen sweepPen(AetherSDR::theme::withAlpha("color.accent.warning", 235), 2);
        sweepPen.setCapStyle(Qt::RoundCap);
        sweepPen.setJoinStyle(Qt::RoundJoin);
        p.setPen(sweepPen);
        p.drawPolyline(poly);
    }
    p.setPen(QPen(AetherSDR::theme::withAlpha("color.background.0", 220), 1));
    p.setBrush(AetherSDR::theme::withAlpha("color.accent.warning", 240));
    for (const QPointF& pt : poly)
        p.drawEllipse(pt, 3.2, 3.2);

    if (!visiblePoints.isEmpty()) {
        auto drawEndpointNotch = [&](const QPointF& pt) {
            const qreal top = std::clamp(pt.y() - 6.0, qreal(plotRect.top() + 2),
                                         qreal(plotRect.bottom() - 2));
            const qreal bottom = std::clamp(pt.y() + 6.0, qreal(plotRect.top() + 2),
                                            qreal(plotRect.bottom() - 2));
            p.drawLine(QPointF(pt.x(), top), QPointF(pt.x(), bottom));
        };

        QPen endpointPen(AetherSDR::theme::withAlpha("color.accent.warning", 245), 2);
        endpointPen.setCapStyle(Qt::RoundCap);
        p.setPen(endpointPen);
        drawEndpointNotch(visiblePoints.first().pos);
        if (visiblePoints.size() > 1)
            drawEndpointNotch(visiblePoints.last().pos);
    }

    if (bestVisibleIndex >= 0 && bestVisibleIndex < visiblePoints.size()) {
        const QPointF bestPos = visiblePoints[bestVisibleIndex].pos;
        QPen resonancePen(AetherSDR::theme::withAlpha("color.accent.success", 245), 2);
        resonancePen.setCapStyle(Qt::RoundCap);
        resonancePen.setJoinStyle(Qt::RoundJoin);
        p.setPen(resonancePen);
        p.setBrush(Qt::NoBrush);

        const bool placeBelow = bestPos.y() - 11.0 < plotRect.top() + 2;
        const qreal tipY = std::clamp(bestPos.y() + (placeBelow ? 2.0 : -2.0),
                                      qreal(plotRect.top() + 2),
                                      qreal(plotRect.bottom() - 2));
        const qreal wingY = std::clamp(bestPos.y() + (placeBelow ? 11.0 : -11.0),
                                       qreal(plotRect.top() + 2),
                                       qreal(plotRect.bottom() - 2));
        QPolygonF caret;
        caret << QPointF(bestPos.x() - 6.0, wingY)
              << QPointF(bestPos.x(), tipY)
              << QPointF(bestPos.x() + 6.0, wingY);
        p.drawPolyline(caret);
        p.drawEllipse(bestPos, 4.4, 4.4);
    }

    auto drawBandwidthSpan = [&](const BandwidthSpan& span, int row, const QColor& color) {
        if (m_swrSweepRunning || !span.valid)
            return;
        int x1 = mhzToX(span.lowMhz);
        int x2 = mhzToX(span.highMhz);
        if (x2 < x1)
            std::swap(x1, x2);
        x1 = qBound(plotRect.left() + 2, x1, plotRect.right() - 2);
        x2 = qBound(plotRect.left() + 2, x2, plotRect.right() - 2);
        if (x2 - x1 < 6)
            return;

        const qreal y = plotRect.bottom() - 5.0 - row * 5.0;
        QPen spanPen(color, 2);
        spanPen.setCapStyle(Qt::RoundCap);
        p.setPen(spanPen);
        p.drawLine(QPointF(x1, y), QPointF(x2, y));
        p.drawLine(QPointF(x1, y - 3.0), QPointF(x1, y + 3.0));
        p.drawLine(QPointF(x2, y - 3.0), QPointF(x2, y + 3.0));
    };
    drawBandwidthSpan(bw20, 0, AetherSDR::theme::withAlpha("color.accent.warning", 205));
    drawBandwidthSpan(bw15, 1, AetherSDR::theme::withAlpha("color.accent.success", 225));

    if (m_swrSweepCurrentFreqMhz > 0.0) {
        const int cx = mhzToX(m_swrSweepCurrentFreqMhz);
        if (cx >= plotRect.left() && cx <= plotRect.right()) {
            p.setPen(QPen(AetherSDR::theme::withAlpha("color.accent", 210), 1, Qt::DashLine));
            p.drawLine(cx, plotRect.top(), cx, plotRect.bottom());
        }
    }

    QFont f = p.font();
    f.setPixelSize(10);
    f.setBold(true);
    p.setFont(f);
    const QFontMetrics fm(f);
    QStringList labelLines;
    if (hasBest) {
        QString bestLine = QStringLiteral("SWR %1:1").arg(bestSwr, 0, 'f', 2);
        if (m_swrSweepRunning)
            bestLine += QStringLiteral("  RUN");
        labelLines << bestLine;

        QString freqLine = QStringLiteral("Res %1 MHz").arg(bestFreqMhz, 0, 'f', 3);
        if (!m_swrSweepSourceLabel.isEmpty())
            freqLine += QStringLiteral("  ") + m_swrSweepSourceLabel;
        labelLines << freqLine;

        QStringList bandwidthParts;
        if (!m_swrSweepRunning) {
            if (bw15.valid)
                bandwidthParts << QStringLiteral("1.5 %1").arg(formatBandwidth(bw15.highMhz - bw15.lowMhz));
            if (bw20.valid)
                bandwidthParts << QStringLiteral("2.0 %1").arg(formatBandwidth(bw20.highMhz - bw20.lowMhz));
        }
        if (!bandwidthParts.isEmpty())
            labelLines << QStringLiteral("BW ") + bandwidthParts.join(QStringLiteral("  "));
    } else {
        labelLines << (m_swrSweepRunning
            ? QStringLiteral("SWR Sweep  RUN")
            : QStringLiteral("SWR Sweep"));
        if (!m_swrSweepSourceLabel.isEmpty())
            labelLines << m_swrSweepSourceLabel;
    }

    int labelW = 0;
    for (const QString& line : labelLines)
        labelW = qMax(labelW, fm.horizontalAdvance(line));
    labelW += 8;
    const int labelH = fm.lineSpacing() * labelLines.size() + 4;
    int labelX = plotRect.left() + 4;
    int labelY = plotRect.top() - labelH - 3;
    if (labelY < specRect.top() + m_topInset + 3)
        labelY = plotRect.top() + 3;

    QRect labelRect(labelX, labelY, labelW, labelH);
    const QRect occluded = leftOccludedRect();
    if (!occluded.isNull()
        && labelRect.intersects(occluded.adjusted(-4, -4, 8, 4))) {
        labelX = occluded.right() + 8;
        const int maxLabelX = qMax(plotRect.left() + 4, plotRect.right() - labelW - 4);
        labelX = qBound(plotRect.left() + 4, labelX, maxLabelX);
        labelRect.moveLeft(labelX);
    }
    p.setPen(Qt::NoPen);
    p.setBrush(AetherSDR::theme::withAlpha("color.background.0", 220));
    p.drawRoundedRect(labelRect, 2, 2);
    p.setPen(AetherSDR::ThemeManager::instance().color("color.accent.warning"));
    for (int i = 0; i < labelLines.size(); ++i) {
        const QRect lineRect(labelRect.left() + 4,
                             labelRect.top() + 2 + i * fm.lineSpacing(),
                             labelRect.width() - 8,
                             fm.lineSpacing());
        p.drawText(lineRect, Qt::AlignVCenter | Qt::AlignLeft, labelLines[i]);
    }

    if (!visiblePoints.isEmpty()) {
        const int valueGap = 4;
        const int valueH = fm.height() + 4;
        const bool placeBelow = plotRect.bottom() + valueGap + valueH
            <= specRect.bottom() - 4;
        const int valueY = placeBelow
            ? plotRect.bottom() + valueGap
            : plotRect.bottom() - valueH - 4;
        constexpr int kMinValueSpacingPx = 86;
        int lastLabelRight = -1000000;
        int lastLabeled = -1;

        auto drawValueLabel = [&](int i, bool force) {
            const PlotPoint& point = visiblePoints[i];
            const QString text = QString::number(point.swr, 'f', 2);
            const int valueW = fm.horizontalAdvance(text) + 8;
            int x = qRound(point.pos.x()) - valueW / 2;
            x = qBound(plotRect.left() + 2, x, plotRect.right() - valueW - 2);
            const QRect valueRect(x, valueY, valueW, valueH);
            if (!force && valueRect.left() <= lastLabelRight + 6)
                return;

            p.setPen(QPen(AetherSDR::theme::withAlpha("color.accent.warning", 130), 1));
            const qreal notchY = std::clamp(point.pos.y(),
                                            qreal(plotRect.top() + 2),
                                            qreal(plotRect.bottom()));
            const QPointF notchTop(point.pos.x(), notchY);
            const QPointF notchBottom(point.pos.x(),
                                      placeBelow ? valueRect.top() : valueRect.bottom());
            p.drawLine(notchTop, notchBottom);

            p.setPen(Qt::NoPen);
            p.setBrush(AetherSDR::theme::withAlpha("color.background.0", 230));
            p.drawRoundedRect(valueRect, 2, 2);
            p.setPen(AetherSDR::ThemeManager::instance().color("color.accent.warning"));
            p.drawText(valueRect, Qt::AlignCenter, text);

            lastLabelRight = valueRect.right();
            lastLabeled = i;
        };

        for (int i = 0; i < visiblePoints.size(); ++i) {
            const bool first = (i == 0);
            const bool spaced = qRound(visiblePoints[i].pos.x()) > lastLabelRight + kMinValueSpacingPx;
            if (first || spaced)
                drawValueLabel(i, first);
        }

        const int lastIndex = visiblePoints.size() - 1;
        if (lastLabeled != lastIndex)
            drawValueLabel(lastIndex, false);
    }

    const QString scaleLabel = QStringLiteral("%1").arg(maxSwr, 0, 'f', 1);
    p.setPen(AetherSDR::theme::withAlpha("color.text.secondary", 180));
    p.drawText(plotRect.right() - fm.horizontalAdvance(scaleLabel) - 4,
               plotRect.top() + fm.ascent() + 3,
               scaleLabel);
    p.drawText(plotRect.right() - fm.horizontalAdvance("1.0") - 4,
               plotRect.bottom() - 3,
               "1.0");

    p.restore();
}

void SpectrumWidget::showSpotClusterPopup(const SpotCluster& cluster, const QPoint& globalPos)
{
    auto* menu = new QMenu(this);
    AetherSDR::ThemeManager::instance().applyStyleSheet(menu, "QMenu {"
        "  background: {{color.background.0}};"
        "  border: 1px solid #305070;"
        "  padding: 4px;"
        "}"
        "QMenu::item {"
        "  color: {{color.text.primary}};"
        "  padding: 4px 12px;"
        "  font-size: 12px;"
        "}"
        "QMenu::item:selected {"
        "  background: {{color.background.2}};"
        "  color: {{color.accent}};"
        "}");

    for (const auto& spot : cluster.spots) {
        QString text = QString("%1  %2 kHz")
            .arg(spot.callsign, -10)
            .arg(spot.freqMhz * 1000.0, 0, 'f', 1);
        if (!spot.mode.isEmpty())
            text += "  " + spot.mode;
        auto* action = menu->addAction(text);
        connect(action, &QAction::triggered, this, [this, spot] {
            if (spot.source == "Memory") {
                emit spotTriggered(spot.index);
            } else {
                emit frequencyClicked(spot.freqMhz);
                // Mirror direct-click path so the radio sees the spot click (#2680, #341)
                emit spotTriggered(spot.index);
            }
        });
    }

    menu->popup(globalPos);
    // QMenu self-deletes on close with WA_DeleteOnClose
    menu->setAttribute(Qt::WA_DeleteOnClose);
}

QRect SpectrumWidget::smartMtrLabelsCoverageRect() const
{
    QRect coverage;
    for (VfoWidget* flag : m_vfoWidgets) {
        if (flag)
            coverage |= flag->smartMtrLabelsCoverageRect();
    }
    return coverage.intersected(rect());
}

void SpectrumWidget::invalidateSmartMtrLabels()
{
#ifdef AETHER_GPU_SPECTRUM
    // The preview shader samples an immutable drag-start frame; its commit
    // already rebuilds the complete overlay.
    if (m_frequencyPreviewActive && m_ovPreviewPipeline
        && m_ovPreviewSrb && m_ovPreviewUbo) {
        if (!deferPresentToFft())
            update();
        return;
    }
    m_smartMtrLabelsDirty = true;
    if (!deferPresentToFft())
        update();
#else
    markOverlayDirty("smartMtr", !deferPresentToFft());
#endif
}

void SpectrumWidget::markFrequencyOverlayDirty(const char* cause)
{
#ifdef AETHER_GPU_SPECTRUM
    // During a preview the frequency layer is the shader's immutable source;
    // markOverlayDirty() defers to the commit's full rebuild there.
    if (m_frequencyPreviewActive) {
        markOverlayDirty(cause ? cause : "slice");
        return;
    }
    if (!m_overlayStaticDirty && !m_overlayFrequencyDirty) {
        m_panStats.noteDirty(cause ? cause : "sliceFreqLayer");
    }
    m_overlayFrequencyDirty = true;
    update();
#else
    markOverlayDirty(cause ? cause : "slice");
#endif
}

void SpectrumWidget::markBackgroundOverlayDirty(const char* cause, bool scheduleUpdate)
{
#ifdef AETHER_GPU_SPECTRUM
    if (m_frequencyPreviewActive && m_ovPreviewPipeline
        && m_ovPreviewSrb && m_ovPreviewUbo) {
        if (scheduleUpdate) {
            update();
        }
        return;
    }
    if (!m_overlayBgDirty && !m_overlayStaticDirty) {
        m_panStats.noteDirty(cause ? cause : "background");
    }
    m_overlayBgDirty = true;
    if (scheduleUpdate) {
        update();
    }
#else
    markOverlayDirty(cause, scheduleUpdate);
#endif
}

void SpectrumWidget::markStaticOverlayDirty(const char* cause, bool scheduleUpdate)
{
#ifdef AETHER_GPU_SPECTRUM
    if (m_frequencyPreviewActive && m_ovPreviewPipeline
        && m_ovPreviewSrb && m_ovPreviewUbo) {
        if (scheduleUpdate) {
            update();
        }
        return;
    }
    if (!m_overlayStaticDirty) {
        m_panStats.noteDirty(cause);
    }
    m_overlayStaticDirty = true;
    if (scheduleUpdate) {
        update();
    }
#else
    markOverlayDirty(cause, scheduleUpdate);
#endif
}

void SpectrumWidget::refreshAdaptiveMarkersForFloor()
{
    constexpr float kVisibleStepDb = 0.25f;
    if (std::abs(m_measuredNoiseFloorDbm - m_adaptiveMarkerFloorDbm) <= kVisibleStepDb
        || std::none_of(m_sliceOverlays.cbegin(), m_sliceOverlays.cend(),
                        hasAdaptiveFilterMarkers)) {
        return;
    }
    m_adaptiveMarkerFloorDbm = m_measuredNoiseFloorDbm;
    markFrequencyOverlayDirty("noiseFloor");
}

void SpectrumWidget::markDbmScaleDirty(const char* cause)
{
#ifdef AETHER_GPU_SPECTRUM
    // Adaptive filter handles sit on the noise floor in the marker layer.
    if (std::any_of(m_sliceOverlays.cbegin(), m_sliceOverlays.cend(), hasAdaptiveFilterMarkers)) {
        markFrequencyOverlayDirty(cause);
    }
    if (m_showGrid) {
        markBackgroundOverlayDirty(cause, false);
    }
    const bool is3D = (m_spectrumRenderMode == SpectrumRenderMode::Mode3D);
    const bool needsFullStatic =
        m_connectionAnimationVisible
        || (!is3D && (m_autoSquelchFloorVisible
                      || m_flexSquelchLineVisible
                      || m_kiwiSdrSquelchLineVisible));
    if (needsFullStatic) {
        markStaticOverlayDirty(cause, true);
        return;
    }
    if (m_frequencyPreviewActive && m_ovPreviewPipeline
        && m_ovPreviewSrb && m_ovPreviewUbo) {
        update();
        return;
    }
    if (!m_dbmScaleDirty && !m_overlayStaticDirty) {
        m_panStats.noteDirty(cause ? cause : "dbmScale");
    }
    m_dbmScaleDirty = true;
    update();
#else
    markOverlayDirty(cause);
#endif
}

bool SpectrumWidget::cursorReadoutShowing() const
{
    return m_showCursorFreq && m_hoveredTnfId < 0
        && m_cursorPos.x() >= 0 && m_cursorPos.y() >= 0;
}

void SpectrumWidget::drawSmartMtrValueLabels(QPainter& p)
{
    // Each flag draws its own SmartMTR value labels (if active) into our overlay
    // painter, in our (widget) coordinates — so they land on top of the slice
    // markers drawn just above. Drawn last = guaranteed on top of the slice.
    for (VfoWidget* w : m_vfoWidgets) {
        if (w)
            w->drawSmartMtrLabels(p);
    }
}

SpectrumWidget::DssDepthGeometry
SpectrumWidget::buildDssDepthGeometry(const QRect& specRect,
                                      float floorDbm) const
{
    DssDepthGeometry geometry;
    if (!m_threeDSliceDepth
        || m_spectrumRenderMode != SpectrumRenderMode::Mode3D
        || specRect.isEmpty()
        || !std::isfinite(floorDbm)) {
        return geometry;
    }

    // Effective (cropped) bandwidth -- matches dssTargetBandwidthMhz's own
    // comment in renderGpuFrame(): every DSS row is stamped with the
    // effective bandwidth, so this shadow-positioning frame has to agree.
    double centerMhz = m_centerMhz;
    double bandwidthMhz = effectiveBandwidthMhz();
    if (m_frequencyPreviewActive
        && std::isfinite(m_frequencyPreviewTargetCenterMhz)
        && std::isfinite(m_frequencyPreviewTargetBandwidthMhz)
        && m_frequencyPreviewTargetBandwidthMhz > 0.0) {
        centerMhz = m_frequencyPreviewTargetCenterMhz;
        bandwidthMhz = panEdgeCropActive()
            ? m_frequencyPreviewTargetBandwidthMhz * (1.0 - 2.0 * kEdgeTaperFraction)
            : m_frequencyPreviewTargetBandwidthMhz;
    }
    if (!std::isfinite(centerMhz) || !std::isfinite(bandwidthMhz)
        || bandwidthMhz <= 0.0) {
        return geometry;
    }

    const int contentW = std::max(1, specRect.width() - DBM_STRIP_W);
    const double startMhz = centerMhz - bandwidthMhz * 0.5;
    const double endMhz = centerMhz + bandwidthMhz * 0.5;
    const float rangeDb = std::round(dssSpanDb() * 2.0f) / 2.0f;

    float frequencyScale = 1.0f;
    float frequencyOffset = 0.0f;
    bool frequencyPreview = false;
    const FrequencyPreviewTransform previewTransform =
        frequencyPreviewTransform(
            FrequencyFrame{m_frequencyPreviewBaseCenterMhz,
                           panDisplayBandwidthMhz(m_frequencyPreviewBaseBandwidthMhz,
                                                  panEdgeCropActive())},
            FrequencyFrame{m_frequencyPreviewTargetCenterMhz,
                           panDisplayBandwidthMhz(m_frequencyPreviewTargetBandwidthMhz,
                                                  panEdgeCropActive())});
    if (m_frequencyPreviewActive && previewTransform.valid) {
        frequencyScale = static_cast<float>(previewTransform.scale);
        frequencyOffset = static_cast<float>(previewTransform.offset);
        frequencyPreview = true;
    }

    const int rows = m_dss.visibleRows();
    const int cols = m_dss.cols();
    const int validRows = m_dss.visibleRowCount();
    const int headRing = m_dss.headRing();

    // This geometry is only ever drawn over the CACHED surface image, which
    // DssRenderer::rebuild() renders from each row's discrete data with no
    // sub-row scroll offset (see its rowAt(age) loop). Sampling with the mesh
    // shader's `remainingRows` offset instead would blend toward a row the
    // cached surface never shows: while the scroll clock runs that offset
    // sweeps distanceRows -> 0 every row interval, so the shadow ridge would
    // track a row up to one row older and re-converge each FFT row, visibly
    // bobbing off the ridge even though the surface underneath is static
    // between rows. Snap to the same discrete row the surface drew.
    const auto sampleSurfaceDbm = [&](float displayUnit, float depth) {
        const float sourceUnit =
            0.5f + frequencyOffset
            + (displayUnit - 0.5f) * frequencyScale;
        if (frequencyPreview
            && (sourceUnit < 0.0f || sourceUnit > 1.0f)) {
            return floorDbm;
        }
        const int column = std::clamp(
            static_cast<int>(std::lround(
                std::clamp(sourceUnit, 0.0f, 1.0f) * (cols - 1))),
            0, cols - 1);
        // lround, not floor: depth is age/rows, so depth*rows lands a hair
        // under the intended integer age in float and floor() would pick the
        // row in front of it.
        const int age = static_cast<int>(std::lround(
            std::clamp(depth, 0.0f, 1.0f) * rows));
        if (age < 0 || age >= validRows) {
            return floorDbm;
        }
        const int ring = (headRing + age) % m_dss.rows();
        const float value = m_dss.rowDataRing(ring)[column];
        return std::isfinite(value) ? value : floorDbm;
    };

    // Carry the shadow to the final DSS row and fade it fully transparent
    // there. Short row-aligned segments let it follow the actual ridge height
    // instead of crossing the flat perspective floor.
    const float projectionDepth =
        static_cast<float>(rows - 1) / rows;
    constexpr int kDepthRowStride = 4;
    QVector<float> depths;
    depths.reserve(rows / kDepthRowStride + 2);
    for (int age = 0; age < rows - 1; age += kDepthRowStride) {
        depths.append(static_cast<float>(age) / rows);
    }
    if (depths.isEmpty() || depths.constLast() < projectionDepth) {
        depths.append(projectionDepth);
    }

    const auto unitForFrequency = [&](double frequencyMhz) {
        return static_cast<float>((frequencyMhz - startMhz) / bandwidthMhz);
    };
    const auto projectAtDbm = [&](float frequencyUnit, float depth,
                                  float dbm) {
        const QPointF unit = DssRenderer::projectSurface(
            frequencyUnit, depth, dbm, floorDbm, rangeDb, m_dssZCurve,
            DssRenderer::depthSpanForTilt(m_dssTiltPct));
        return QPointF(specRect.left() + unit.x() * contentW,
                       specRect.top() + unit.y() * specRect.height());
    };
    const auto projectionCueColor = [](const QColor& source) {
        QColor projected = source.toHsl();
        if (projected.hslHueF() >= 0.0f) {
            projected.setHslF(
                projected.hslHueF(),
                projected.hslSaturationF() * 0.65,
                std::min(1.0, projected.lightnessF() * 0.85 + 0.12));
        }
        return projected.toRgb();
    };
    const auto shadowColor = [](const QColor& source, int alpha) {
        // Retain just enough slice hue to associate the shadow with its flag,
        // while keeping luminance near black so normal alpha blending darkens
        // the bright DSS surface underneath.
        return QColor(
            2 + static_cast<int>(source.red() * 0.045),
            2 + static_cast<int>(source.green() * 0.045),
            2 + static_cast<int>(source.blue() * 0.045),
            alpha);
    };
    const auto fadedColor = [&](const QColor& source, int frontAlpha,
                                float depth) {
        const float normalizedDepth = projectionDepth > 0.0f
            ? std::clamp(depth / projectionDepth, 0.0f, 1.0f)
            : 1.0f;
        QColor faded = source;
        faded.setAlpha(static_cast<int>(std::lround(
            frontAlpha * std::pow(1.0f - normalizedDepth, 1.15f))));
        return faded;
    };

    auto appendSlice = [&](const SliceOverlay& so) {
        if (so.freqMhz < startMhz || so.freqMhz > endMhz) {
            return;
        }

        const QColor markerColor = sliceColorForOverlay(so);
        const int colourIdx =
            SliceLabel::displayColorIndex(so.sliceId, so.perClientLetter);
        const QColor bandColor = so.isActive
            ? SliceColorManager::instance().activeColor(colourIdx)
            : AetherSDR::ThemeManager::instance().color("color.text.secondary");

        float lowUnit =
            unitForFrequency(so.freqMhz + so.filterLowHz / 1.0e6);
        float highUnit =
            unitForFrequency(so.freqMhz + so.filterHighHz / 1.0e6);
        if (lowUnit > highUnit) {
            std::swap(lowUnit, highUnit);
        }
        if (highUnit >= 0.0f && lowUnit <= 1.0f) {
            lowUnit = std::clamp(lowUnit, 0.0f, 1.0f);
            highUnit = std::clamp(highUnit, 0.0f, 1.0f);
            const QColor fillBase = shadowColor(bandColor, 255);
            const int fillAlpha = so.isActive ? 105 : 42;
            constexpr int kBandFrequencySegments = 6;
            const auto crossSection = [&](float depth) {
                QVector<QPointF> points;
                points.reserve(kBandFrequencySegments + 1);
                for (int column = 0;
                     column <= kBandFrequencySegments; ++column) {
                    const float fraction =
                        static_cast<float>(column)
                        / kBandFrequencySegments;
                    const float unit =
                        std::lerp(lowUnit, highUnit, fraction);
                    points.append(projectAtDbm(
                        unit, depth, sampleSurfaceDbm(unit, depth)));
                }
                return points;
            };

            // Occlusion. DssRenderer::rebuild draws rows back-to-front with
            // every curtain filled down to the plot floor, so a nearer row
            // hides everything below its ridge. This shadow is a flat overlay
            // painted after that surface, so without culling, far segments get
            // stroked across the face of nearer curtains and the shadow reads
            // as floating in front of the surface — the opposite of the decal
            // the mesh path produces. Culling at build time fixes both
            // consumers of this geometry (QPainter and the RHI vertex path).
            QVector<QVector<QPointF>> crossSections;
            crossSections.reserve(depths.size());
            for (float depth : depths) {
                crossSections.append(crossSection(depth));
            }
            // Per-column visibility down the depth axis, then a quad survives
            // if either of the two columns it spans is still visible there —
            // i.e. if any of its four corners clears the nearer rows.
            QVector<QVector<bool>> columnVisible;
            columnVisible.reserve(kBandFrequencySegments + 1);
            for (int column = 0; column <= kBandFrequencySegments; ++column) {
                QVector<qreal> ys;
                ys.reserve(crossSections.size());
                for (const QVector<QPointF>& section : crossSections) {
                    ys.append(section.at(column).y());
                }
                columnVisible.append(dssDepthVisibleSegments(ys));
            }

            for (int i = 1; i < depths.size(); ++i) {
                const float frontDepth = depths.at(i - 1);
                const float backDepth = depths.at(i);
                const QVector<QPointF>& previous = crossSections.at(i - 1);
                const QVector<QPointF>& next = crossSections.at(i);
                for (int column = 0;
                     column < kBandFrequencySegments; ++column) {
                    if (!columnVisible.at(column).at(i - 1)
                        && !columnVisible.at(column + 1).at(i - 1)) {
                        continue;
                    }
                    geometry.bands.append({
                        QPolygonF{
                            previous.at(column),
                            previous.at(column + 1),
                            next.at(column + 1),
                            next.at(column),
                        },
                        fadedColor(fillBase, fillAlpha, frontDepth),
                        fadedColor(fillBase, fillAlpha, backDepth),
                    });
                }
            }
        }

        auto appendLine = [&](double frequencyMhz, const QColor& source,
                              qreal width) {
            const float unit = unitForFrequency(frequencyMhz);
            if (unit < 0.0f || unit > 1.0f) {
                return;
            }
            QVector<QPointF> points;
            points.reserve(depths.size());
            for (float depth : depths) {
                points.append(projectAtDbm(
                    unit, depth, sampleSurfaceDbm(unit, depth)));
            }
            if (!geometry.hasFirstProjection && points.size() >= 2) {
                geometry.firstProjection =
                    QLineF(points.constFirst(), points.constLast());
                geometry.hasFirstProjection = true;
            }

            // Same occlusion rule as the band above: a marker segment behind
            // the silhouette of the rows in front of it is hidden by their
            // curtains and must not be stroked over them.
            QVector<qreal> markerYs;
            markerYs.reserve(points.size());
            for (const QPointF& point : points) {
                markerYs.append(point.y());
            }
            const QVector<bool> segmentVisible =
                dssDepthVisibleSegments(markerYs);

            const QColor shadowBase = shadowColor(source, 255);
            const int shadowAlpha = so.isActive ? 185 : 72;
            for (int i = 1; i < points.size(); ++i) {
                if (!segmentVisible.at(i - 1)) {
                    continue;
                }
                geometry.lines.append({
                    QLineF(points.at(i - 1), points.at(i)),
                    fadedColor(
                        shadowBase, shadowAlpha, depths.at(i - 1)),
                    fadedColor(shadowBase, shadowAlpha, depths.at(i)),
                    std::max<qreal>(2.0, width * 1.35),
                });
            }

            const QColor cueBase = projectionCueColor(source);
            const int cueAlpha = so.isActive ? 92 : 28;
            for (int i = 1; i < points.size(); ++i) {
                if (!segmentVisible.at(i - 1)) {
                    continue;
                }
                geometry.lines.append({
                    QLineF(points.at(i - 1), points.at(i)),
                    fadedColor(cueBase, cueAlpha, depths.at(i - 1)),
                    fadedColor(cueBase, cueAlpha, depths.at(i)),
                    std::max<qreal>(0.8, width * 0.45),
                });
            }
        };

        // RTTY keeps its exclusive mark/space pair: the RF frequency IS the
        // mark, so a carrier cue would land at the identical x. DIGL now falls
        // through to the carrier cue instead of being treated as RTTY (#5097).
        if (drawsRttyToneCues(so.mode, so.rttyMarkRelative)) {
            // RTTY: RF_frequency IS the mark (radio applies the IF shift).
            const double markMhz = so.freqMhz;
            const double spaceMhz = markMhz - so.rttyShift / 1.0e6;
            // REV swaps the colors, not the lines (#7408).
            const bool swapped = so.isActive && m_rttyToneCuesSwapped;
            appendLine(
                markMhz,
                AetherSDR::ThemeManager::instance().color(
                    swapped ? "color.accent.danger" : "color.accent.success"),
                1.0);
            appendLine(
                spaceMhz,
                AetherSDR::ThemeManager::instance().color(
                    swapped ? "color.accent.success" : "color.accent.danger"),
                1.0);
        } else if (so.markerWidth > 0) {
            appendLine(so.freqMhz, markerColor,
                       std::max<qreal>(1.0, so.markerWidth));
        }

    };

    // Preserve the normal slice z-order: inactive geometry first, active last.
    for (const SliceOverlay& so : m_sliceOverlays) {
        if (!so.isActive) {
            appendSlice(so);
        }
    }
    for (const SliceOverlay& so : m_sliceOverlays) {
        if (so.isActive) {
            appendSlice(so);
        }
    }
    return geometry;
}

void SpectrumWidget::drawDssDepthGeometry(
    QPainter& painter, const DssDepthGeometry& geometry) const
{
    painter.save();

    // AA OFF for the band tiles. The band is a grid of abutting translucent
    // polygons, and an antialiased shared edge is blended twice — once by each
    // neighbour — leaving a visible seam lattice across the whole shadow.
    // DssRenderer::rebuild disables AA on its tiled trapezoids for exactly this
    // reason; the marker lines below re-enable it for a crisp stroke.
    painter.setRenderHint(QPainter::Antialiasing, false);

    for (const DssDepthBand& band : geometry.bands) {
        painter.setPen(Qt::NoPen);
        const QPointF frontCenter =
            (band.polygon.at(0) + band.polygon.at(1)) * 0.5;
        const QPointF backCenter =
            (band.polygon.at(2) + band.polygon.at(3)) * 0.5;
        QLinearGradient gradient(frontCenter, backCenter);
        gradient.setColorAt(0.0, band.frontColor);
        gradient.setColorAt(1.0, band.backColor);
        painter.setBrush(gradient);
        painter.drawPolygon(band.polygon);
    }
    painter.setRenderHint(QPainter::Antialiasing, true);
    for (const DssDepthLine& line : geometry.lines) {
        QLinearGradient gradient(line.line.p1(), line.line.p2());
        gradient.setColorAt(0.0, line.frontColor);
        gradient.setColorAt(1.0, line.backColor);
        QPen pen(QBrush(gradient), line.width);
        pen.setCosmetic(true);
        pen.setCapStyle(Qt::RoundCap);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        painter.drawLine(line.line);
    }
    painter.restore();
}

void SpectrumWidget::drawSliceMarkers(QPainter& p, const QRect& specRect, const QRect& wfRect)
{
    const double startMhz = m_centerMhz - effectiveBandwidthMhz() / 2.0;
    const double endMhz   = m_centerMhz + effectiveBandwidthMhz() / 2.0;

    // The flags are see-through glass. A passband under one would tint it and
    // look painted on top, so passbands stop at the flags. Not during a
    // frequency preview, which moves this layer without the flags.
    m_passbandCutByFlag = false;
    QPainterPath passbandArea;
    passbandArea.addRect(QRectF(rect()));
    if (!m_frequencyPreviewActive) {
        const double radius = VfoDisplayDefaults::flagStyle()
            == VfoDisplayDefaults::FlagStyle::ChromePrism ? 9.0 : 6.0;
        for (const QRect& flag : std::as_const(m_vfoFlagAreas)) {
            QPainterPath area;
            area.addRoundedRect(QRectF(flag), radius, radius);
            passbandArea -= area;
        }
    }

    // Draw inactive slices first, then active slice on top
    auto drawOne = [&](const SliceOverlay& so) {
        if (so.freqMhz < startMhz || so.freqMhz > endMhz) return;

        const QColor col = so.inCapture ? sliceColorForOverlay(so)
            : AetherSDR::ThemeManager::instance().color("color.accent.warning");
        // Bandwidth affordances (passband fill + filter edges) render at full
        // brightness so they stay visible on non-active slices (#3484) — but an
        // inactive slice uses the neutral secondary colour instead of the
        // slice's own colour, so it is COLOUR (not brightness) that signals
        // inactive. That keeps the panadapter from making an inactive slice look
        // TX-selectable (the #2389 confusion concern) while fixing the
        // near-invisible passband. The VFO centre line, triangle, and RIT/XIT
        // lines keep `col` (dimmed when inactive) to preserve the focus cue.
        const int colourIdx = SliceLabel::displayColorIndex(so.sliceId, so.perClientLetter);
        const QColor bandCol = so.isActive && so.inCapture
            ? SliceColorManager::instance().activeColor(colourIdx)
            : AetherSDR::ThemeManager::instance().color("color.text.secondary");
        const double fLoMhz = so.freqMhz + so.filterLowHz / 1.0e6;
        const double fHiMhz = so.freqMhz + so.filterHighHz / 1.0e6;

        const int vfoX = mhzToX(so.freqMhz);
        const int fX1  = mhzToX(fLoMhz);
        const int fX2  = mhzToX(fHiMhz);
        const int fW   = fX2 - fX1;

        auto drawFrequencyLine = [&](int x) {
            p.drawLine(x, specRect.top(), x, specRect.bottom());
            if (m_extendedFrequencyLine && !wfRect.isEmpty()) {
                p.drawLine(x, wfRect.top(), x, wfRect.bottom());
            }
        };

        // Passive target marker: Center Lock is a controller state, so its
        // visible affordance stays attached to the locked slice rather than
        // adding another mouse control to the pan chrome.
        if (so.sliceId == m_centerLockSliceId) {
            const QPoint targetCenter(vfoX, specRect.top() + flagTopPad() + 18);
            p.setBrush(AetherSDR::theme::withAlpha("color.background.0", 190));
            p.setPen(QPen(QColor(col.red(), col.green(), col.blue(), 240), 2));
            p.drawEllipse(targetCenter, 6, 6);
            p.setPen(QPen(QColor(col.red(), col.green(), col.blue(), 240), 1));
            p.drawLine(targetCenter.x() - 9, targetCenter.y(),
                       targetCenter.x() + 9, targetCenter.y());
            p.drawLine(targetCenter.x(), targetCenter.y() - 9,
                       targetCenter.x(), targetCenter.y() + 9);
        }

        // Slice Link member marker: name the peer beside each linked VFO so
        // multiple independent pairs remain legible without opening a menu.
        // Passive affordance like the Center Lock target above — the control
        // lives in the right-click menu, not on the pan chrome.
        const SliceLinkPair* sliceLink = nullptr;
        for (const SliceLinkPair& pair : std::as_const(m_sliceLinkPairs)) {
            if (pair.aSliceId == so.sliceId || pair.bSliceId == so.sliceId) {
                sliceLink = &pair;
                break;
            }
        }
        if (sliceLink) {
            const int peerId = (sliceLink->aSliceId == so.sliceId)
                ? sliceLink->bSliceId : sliceLink->aSliceId;
            QString peerName = QString::number(peerId);
            for (const SliceLinkCandidate& candidate :
                 std::as_const(m_sliceLinkCandidates)) {
                if (candidate.sliceId == peerId) {
                    peerName = candidate.display;
                    break;
                }
            }
            QFont linkFont = p.font();
            linkFont.setPixelSize(12);
            linkFont.setBold(true);
            p.setFont(linkFont);
            p.setPen(sliceLink->suspended
                         ? QColor(0x80, 0x80, 0x80, 220)
                         : QColor(col.red(), col.green(), col.blue(), 220));
            p.drawText(vfoX + 12, specRect.top() + flagTopPad() + 24,
                       QStringLiteral("⇄ %1").arg(peerName));
        }

        // ── Filter passband shading ──────────────────────────────────────
        // Default stays spectrum-only because the waterfall is a historical
        // record of received signals (#1270). The waterfall fill is opt-in.
        const QColor passbandFill(bandCol.red(), bandCol.green(), bandCol.blue(), 35);
        for (const QRect& flag : std::as_const(m_vfoFlagAreas)) {
            if (!m_frequencyPreviewActive
                && flag.right() >= fX1 && flag.left() <= fX1 + fW) {
                m_passbandCutByFlag = true;
            }
        }
        p.save();
        p.setClipPath(passbandArea, Qt::IntersectClip);
        p.fillRect(QRect(fX1, specRect.top(), fW, specRect.height()), passbandFill);
        if (m_extendedPassband && !wfRect.isEmpty()) {
            p.fillRect(QRect(fX1, wfRect.top(), fW, wfRect.height()), passbandFill);
        }

        // Filter edge lines — user-hidden via per-slice VFO flag toggle (#1526)
        if (!so.filterEdgesHidden) {
            p.setPen(QPen(QColor(bandCol.red(), bandCol.green(), bandCol.blue(), 130), 1));
            p.drawLine(fX1, specRect.top(), fX1, specRect.bottom());
            p.drawLine(fX2, specRect.top(), fX2, specRect.bottom());
        }
        p.restore();

        // ── RTTY: mark/space lines replace the VFO center line ───────────
        // For RTTY the RF frequency IS the mark (the radio applies the IF
        // shift), so the mark cue already marks the tuned frequency — a
        // separate carrier line would sit at the identical x. RTTY rendering
        // is therefore left exactly as it was.
        //
        // DIGL used to be routed here too, which cost it the carrier marker
        // and gave it two meaningless FSK cues; it now falls through to the
        // standard centre line below. See drawsRttyToneCues() (#5097).
        if (drawsRttyToneCues(so.mode, so.rttyMarkRelative)) {
            // In RTTY mode, RF_frequency IS the mark (radio applies IF shift).
            const double markMhz  = so.freqMhz;
            const double spaceMhz = so.freqMhz - so.rttyShift / 1.0e6;
            // REV swaps the letters and colors, not the lines (#7408).
            const bool swapped = so.isActive && m_rttyToneCuesSwapped;
            const int markX  = mhzToX(swapped ? spaceMhz : markMhz);
            const int spaceX = mhzToX(swapped ? markMhz : spaceMhz);

            // Mark line — green, dashed
            p.setPen(QPen(AetherSDR::theme::withAlpha("color.accent.success", 200), 1, Qt::DashLine));
            drawFrequencyLine(markX);

            // Space line — red, dashed
            p.setPen(QPen(AetherSDR::theme::withAlpha("color.accent.danger", 200), 1, Qt::DashLine));
            drawFrequencyLine(spaceX);

            // Labels at top
            QFont f = p.font();
            f.setPixelSize(10);
            f.setBold(true);
            p.setFont(f);
            p.setPen(AetherSDR::theme::withAlpha("color.accent.success", 240));
            p.drawText(markX + 2, specRect.top() + m_topInset + 12, "M");
            p.setPen(AetherSDR::theme::withAlpha("color.accent.danger", 240));
            p.drawText(spaceX + 2, specRect.top() + m_topInset + 12, "S");
        } else if (so.markerWidth > 0) {
            // ── Standard VFO center line ─────────────────────────────────
            // Skipped entirely when markerWidth == 0 (user chose
            // "Marker: Off") — passband bracket only.
            int markerX = vfoX;

            // Per-slice VFO marker thickness — user-toggled via VFO flag (#1526)
            const qreal vfoLineW = static_cast<qreal>(so.markerWidth);
            p.setPen(QPen(QColor(col.red(), col.green(), col.blue(), 220), vfoLineW));
            drawFrequencyLine(markerX);

            // ── Triangle marker at top ───────────────────────────────────
            const int triHalf = 6;
            const int triH = 10;
            p.setPen(Qt::NoPen);
            p.setBrush(col);
            QPolygon tri;
            tri << QPoint(markerX - triHalf, specRect.top() + flagTopPad())
                << QPoint(markerX + triHalf, specRect.top() + flagTopPad())
                << QPoint(markerX, specRect.top() + flagTopPad() + triH);
            p.drawPolygon(tri);
        }

        // ── RIT/XIT offset lines ──────────────────────────────────────
        if (so.ritOn && so.ritFreq != 0) {
            const int ritX = mhzToX(so.freqMhz + so.ritFreq / 1.0e6);
            QPen ritPen(QColor(col.red(), col.green(), col.blue(), 160), 1, Qt::DashLine);
            p.setPen(ritPen);
            p.drawLine(ritX, specRect.top(), ritX, wfRect.bottom());
            QFont f = p.font();
            f.setPixelSize(10);
            f.setBold(true);
            p.setFont(f);
            p.setPen(QColor(col.red(), col.green(), col.blue(), 200));
            p.drawText(ritX + 2, specRect.top() + m_topInset + 12, "R");
        }
        if (so.xitOn && so.xitFreq != 0) {
            const int xitX = mhzToX(so.freqMhz + so.xitFreq / 1.0e6);
            QPen xitPen(AetherSDR::theme::withAlpha("color.accent.danger", 180), 1, Qt::DashLine);
            p.setPen(xitPen);
            p.drawLine(xitX, specRect.top(), xitX, wfRect.bottom());
            QFont f = p.font();
            f.setPixelSize(10);
            f.setBold(true);
            p.setFont(f);
            p.setPen(AetherSDR::theme::withAlpha("color.accent.danger", 220));
            p.drawText(xitX + 2, specRect.top() + m_topInset + 12, "X");
        }

        // ── Adaptive RX filter edge markers (RFC #3878) ──────────────────
        // Floor-level triangles whose apex sticks to each filter edge and
        // points inward, with the audio cut value labelled just outside the
        // body. Shown whenever the feature is enabled (even at the baseline
        // width); hidden only when the passband is too narrow to read two
        // markers. White (#ffffff) to match the SmartMTR extreme triangles.
        if (hasAdaptiveFilterMarkers(so) && fW >= 14) {
            float floorDbm = m_measuredNoiseFloorDbm;
            float norm;
            if (floorDbm > -500.0f && m_dynamicRange > 0.0f) {
                norm = (m_refLevel - floorDbm) / m_dynamicRange;
            } else {
                norm = 0.85f;  // floor not measured yet — sit low in the pane
            }
            const int floorY = specRect.top()
                + static_cast<int>(std::clamp(norm, 0.0f, 1.0f) * specRect.height());

            const int triLen  = 7;   // apex (on edge) -> base (outside)
            const int triHalf = 5;   // half base height
            const QColor mk(255, 255, 255);

            p.setPen(Qt::NoPen);
            p.setBrush(mk);
            QPolygon triL;  // left (low-freq) edge: apex on fX1, body to the left
            triL << QPoint(fX1, floorY)
                 << QPoint(fX1 - triLen, floorY - triHalf)
                 << QPoint(fX1 - triLen, floorY + triHalf);
            p.drawPolygon(triL);
            QPolygon triR;  // right (high-freq) edge: apex on fX2, body to the right
            triR << QPoint(fX2, floorY)
                 << QPoint(fX2 + triLen, floorY - triHalf)
                 << QPoint(fX2 + triLen, floorY + triHalf);
            p.drawPolygon(triR);

            // Labels: audio cut magnitudes, just beyond each triangle base.
            QFont lf = p.font();
            lf.setPixelSize(11);              // match SmartMTR extreme labels
            lf.setWeight(QFont::Light);       // (~11 px, Light weight)
            p.setFont(lf);
            const QFontMetrics fm(lf);
            const QString lblL = QString::number(qAbs(so.filterLowHz));
            const QString lblR = QString::number(qAbs(so.filterHighHz));
            const int ty  = floorY + fm.ascent() / 2 - 1;
            const int gap = 3;
            const int lxR = fX2 + triLen + gap;                                  // left-aligned
            const int lxL = fX1 - triLen - gap - fm.horizontalAdvance(lblL);     // right-aligned
            const auto haloText = [&](int x, const QString& s) {
                p.setPen(QColor(0, 0, 0, 200));
                p.drawText(x - 1, ty, s); p.drawText(x + 1, ty, s);
                p.drawText(x, ty - 1, s); p.drawText(x, ty + 1, s);
                p.setPen(mk);
                p.drawText(x, ty, s);
            };
            haloText(lxL, lblL);
            haloText(lxR, lblR);

            // Status ball just outside the HIGH-CUT label (RFC #3878):
            // green = AUTO fit applied, gray = enabled but idle (no signal to
            // fit right now — e.g. weak signal or holding). Idle is a normal
            // waiting state, not an error, so it reads neutral rather than red.
            // The high-cut is the edge farthest from the carrier — the larger
            // |offset| — which is the right edge for USB and the left edge for LSB.
            const bool hiOnRight = qAbs(so.filterHighHz) >= qAbs(so.filterLowHz);
            const int  ballR = 4;
            const int  bgap  = 5;
            const int  ballCx = hiOnRight
                ? lxR + fm.horizontalAdvance(lblR) + bgap + ballR   // outward (right)
                : lxL - bgap - ballR;                               // outward (left)
            const QColor ballCol = so.adaptiveActive
                ? AetherSDR::theme::withAlpha("color.accent.success", 255)
                : AetherSDR::theme::withAlpha("color.text.disabled", 255);
            p.setPen(QPen(QColor(0, 0, 0, 160), 1));   // dark outline for contrast
            p.setBrush(ballCol);
            p.drawEllipse(QPoint(ballCx, floorY), ballR, ballR);
        }

        // Slice letter badge and TX badge are now rendered by each
        // slice's VfoWidget — no need to draw them on the spectrum.
    };

    // Draw all slices (active last so its marker is on top)
    for (const auto& so : m_sliceOverlays)
        if (!so.isActive) drawOne(so);
    for (const auto& so : m_sliceOverlays)
        if (so.isActive) drawOne(so);
}

// ─── WSJT-X Rx/Tx frequency overlay (#4526) ───────────────────────────────────
//
// Deliberately its own draw path rather than routed through drawSpotMarkers():
// this is the digital-mode program's live Rx/Tx position (persistent lines,
// like a slice VFO marker), not a fading DX spot, and the issue calls out
// that the two must stay visually distinct so operators don't confuse a
// bandmap tick with "this is where WSJT-X is right now". Decoded-station
// markers are unaffected — those already exist via SpotHub's WSJT-X feed and
// drawSpotMarkers(), per the triage on #4526.
// Occupied-bandwidth widths per WSJT-X mode, used to render each Rx/Tx cue as
// a double line (two edges) instead of a single center line. These are fixed
// protocol values (not derived from tone/symbol-rate math) per operator
// direction, 2026-09-16.
constexpr double kWsjtxFt8WidthHz = 50.0;
constexpr double kWsjtxFt4WidthHz = 90.0;
constexpr double kWsjtxFt2WidthHz = 150.0;

namespace {
double wsjtxModeWidthHz(const QString& mode)
{
    if (mode.compare(QStringLiteral("FT4"), Qt::CaseInsensitive) == 0) {
        return kWsjtxFt4WidthHz;
    }
    if (mode.compare(QStringLiteral("FT2"), Qt::CaseInsensitive) == 0) {
        return kWsjtxFt2WidthHz;
    }
    // FT8 and any unrecognized/empty mode string both fall back to the FT8
    // width rather than a single line, so an unknown mode still renders a
    // sensible bracket instead of silently changing shape.
    return kWsjtxFt8WidthHz;
}
} // namespace

void SpectrumWidget::drawWsjtxMarkers(QPainter& p, const QRect& specRect, const QRect& wfRect)
{
    if (!m_showWsjtxFreq || m_wsjtxMarkers.isEmpty() ||
            (specRect.isEmpty() && wfRect.isEmpty())) {
        return;
    }

    const double startMhz = m_centerMhz - effectiveBandwidthMhz() / 2.0;
    const double endMhz   = m_centerMhz + effectiveBandwidthMhz() / 2.0;

    // docs/style/theme-style-guide.md names these roles explicitly:
    // Receive / RX marker → color.highlight.rx
    // Transmit-active / TX marker → color.highlight.tx
    const QColor rxColor = AetherSDR::ThemeManager::instance().color("color.highlight.rx");
    const QColor txColor = AetherSDR::ThemeManager::instance().color("color.highlight.tx");

    // Draw on both the panadapter (specRect) and the waterfall (wfRect) as
    // approved in RFC #5586: same per-pan toggle, same color tokens.
    // Maintainer ruling (RFC #6999, 2026-11-14): omit markers on the 3D (DSS)
    // panadapter entirely; the waterfall always keeps them.
    const bool is3D = (m_spectrumRenderMode == SpectrumRenderMode::Mode3D);
    auto drawFrequencyLine = [&](int x, const QColor& col) {
        p.setPen(QPen(col, 1));
        if (!specRect.isEmpty() && !is3D && x >= specRect.left() && x <= specRect.right()) {
            p.drawLine(x, specRect.top(), x, specRect.bottom());
        }
        if (!wfRect.isEmpty() && x >= wfRect.left() && x <= wfRect.right()) {
            p.drawLine(x, wfRect.top(), x, wfRect.bottom());
        }
    };

    // Double line: one at each edge of the mode's occupied bandwidth,
    // freqMhz is the lower audio edge of the signal (WSJT-X "Rx DF" convention
    // reports the start of the decode subband, not the center). Draw one line
    // at the lower edge and one at the upper edge so the signal occupies the
    // space between them.
    auto drawModeWidthLines = [&](double freqMhz, const QColor& col, const QString& mode) {
        const double widthHz = wsjtxModeWidthHz(mode);
        drawFrequencyLine(mhzToX(freqMhz), col);
        drawFrequencyLine(mhzToX(freqMhz + widthHz / 1.0e6), col);
    };

    p.save();
    QFont labelFont = p.font();
    labelFont.setPixelSize(10);
    labelFont.setBold(true);
    p.setFont(labelFont);
    const QFontMetrics fm(labelFont);
    // Keep the spectrum label below the VFO flags, whose height follows the
    // current page and display scale. The waterfall label stays at its top.
    int flagHeight = 0;
    for (const VfoWidget* flag : std::as_const(m_vfoWidgets)) {
        if (flag->isVisible()) {
            flagHeight = std::max(flagHeight, flag->height());
        }
    }
    const int specLabelTop = specRect.top() + flagTopPad() + flagHeight + 3;
    auto drawLabel = [&](const QRect& rect, int x, int top, const QString& text) {
        if (rect.isEmpty() || top + fm.height() > rect.bottom()) {
            return;
        }
        p.save();
        p.setClipRect(rect, Qt::IntersectClip);
        const int rightmostX = std::max(rect.left(), rect.right() - fm.horizontalAdvance(text));
        p.drawText(std::clamp(x, rect.left(), rightmostX), top + fm.ascent(), text);
        p.restore();
    };

    for (const auto& marker : std::as_const(m_wsjtxMarkers)) {
        // No dial-frequency gate here: WSJT-X Rx DF is an audio offset above
        // the dial, so an operator zoomed into the passband will have the dial
        // off-screen while the Rx/Tx brackets are on-screen. Filtering on the
        // dial would hide the markers exactly when the operator is most zoomed
        // in. Each line is already span-checked individually below.
        const double rxMhz = marker.rxFreqHz / 1.0e6;
        const double modeWidthMhz = wsjtxModeWidthHz(marker.mode) / 1.0e6;
        // Interval intersection: draw if any part of [lower, upper] is visible.
        // A lower-edge-only check hides the whole bracket when zoomed so that
        // only the upper edge is on screen.
        if (rxMhz <= endMhz && rxMhz + modeWidthMhz >= startMhz) {
            drawModeWidthLines(rxMhz, rxColor, marker.mode);
            p.setPen(rxColor);
            // Keep the text clear of the bracket's upper edge.
            const int labelX = mhzToX(rxMhz + modeWidthMhz) + 3;
            const QString label = QString::number(marker.rxFreqHz - marker.dialFreqHz, 'f', 0) + " Hz";
            drawLabel(wfRect, labelX, wfRect.top() + 3, label);
            if (!is3D) {
                drawLabel(specRect, labelX, specLabelTop, label);
            }
        }

        // Tx marker only when it means something: actively transmitting, or
        // split (Tx differs from Rx) so a QSY-in-progress Reply doesn't read
        // as a permanent second marker sitting on top of Rx (issue: "a
        // distinct marker at Tx frequency when it differs").
        const bool txDiffersFromRx = std::abs(marker.txFreqHz - marker.rxFreqHz) > 1.0;
        if (marker.transmitting || txDiffersFromRx) {
            const double txMhz = marker.txFreqHz / 1.0e6;
            if (txMhz <= endMhz && txMhz + modeWidthMhz >= startMhz) {
                drawModeWidthLines(txMhz, txColor, marker.mode);
            }
        }
    }
    p.restore();
}

// ─── Frequency scale bar ──────────────────────────────────────────────────────

int SpectrumWidget::freqScaleH() const
{
    if (m_freqScaleFontPt <= 8)
        return FREQ_SCALE_H;
    QFont f = font();
    f.setPointSize(m_freqScaleFontPt);
    return std::max(FREQ_SCALE_H, QFontMetrics(f).height() + 6);
}

void SpectrumWidget::drawFreqScale(QPainter& p, const QRect& r)
{
    p.fillRect(r, AetherSDR::ThemeManager::instance().color("color.background.0"));

    const double startMhz = m_centerMhz - effectiveBandwidthMhz() / 2.0;
    const double endMhz   = m_centerMhz + effectiveBandwidthMhz() / 2.0;

    // Grid step — honours user spacing override (#1390)
    const double stepMhz = effectiveGridStepMhz(width());
    const double firstLine = std::ceil(startMhz / stepMhz) * stepMhz;

    QFont f = p.font();
    f.setPointSize(m_freqScaleFontPt);
    p.setFont(f);
    const QFontMetrics fm(f);

    // Decimal places: enough to distinguish labels at this step size
    int decimals;
    if      (stepMhz < 0.0001) decimals = 6;
    else if (stepMhz < 0.001)  decimals = 5;
    else if (stepMhz < 1.0)    decimals = 3;
    else                        decimals = 2;

    // Compute label thinning: draw a tick on every grid line but only label
    // every Nth line so labels don't overlap (~60px minimum between labels).
    int labelEvery = 1;
    if (m_freqGridSpacingKhz > 0 && width() > 0) {
        double pxPerStep = (stepMhz / effectiveBandwidthMhz()) * contentWidth();  // label spacing in mapped px (#3482)
        if (pxPerStep < 60.0)
            labelEvery = static_cast<int>(std::ceil(60.0 / pxPerStep));
    }

    int stepIdx = 0;
    for (double freq = firstLine; freq <= endMhz; freq += stepMhz, ++stepIdx) {
        const int x = mhzToX(freq);

        // Tick mark on every grid line
        p.setPen(AetherSDR::ThemeManager::instance().color("color.background.3"));
        p.drawLine(x, r.top(), x, r.top() + 4);

        // Label only every Nth line to prevent overlap
        if (stepIdx % labelEvery != 0) continue;

        const QString label = formatFreqScaleLabel(freq, decimals);
        const int tw = fm.horizontalAdvance(label);
        // Keep labels clear of the right-edge dBm / waterfall-time scale
        // column — at larger label sizes (#3501) a label clamped to the
        // widget edge collides with those figures.
        const int labelMaxRight = width() - DBM_STRIP_W - 2;
        if (x > labelMaxRight) continue;
        const int lx = qBound(0, x - tw / 2, labelMaxRight - tw);

        p.setPen(AetherSDR::ThemeManager::instance().color("color.text.secondary"));
        p.drawText(lx, r.bottom() - 2, label);
    }
}

// ─── dBm scale strip (right edge of FFT area) ────────────────────────────────

void SpectrumWidget::setTopInset(int px)
{
    px = std::max(0, px);
    if (px == m_topInset) {
        return;
    }
    m_topInset = px;
    if (m_overlayMenu) {
        m_overlayMenu->move(m_overlayMenu->x(), px);
        m_overlayMenu->setTopLimit(px);
    }
    markOverlayDirty("topInset");
    update();
}

void SpectrumWidget::setTopRightReserve(int px)
{
    px = std::max(0, px);
    if (px == m_topRightReserve) {
        return;
    }
    m_topRightReserve = px;
    markOverlayDirty("topRightReserve");
    update();
}

void SpectrumWidget::drawDbmScaleChrome(QPainter& p, const QRect& specRect)
{
    const int stripX = specRect.right() - DBM_STRIP_W + 1;
    const QRect strip(stripX, specRect.top(), DBM_STRIP_W, specRect.height());

    // Opaque background: since #3482 the FFT trace/waterfall end at the strip's
    // left edge, so nothing meaningful renders beneath it — a solid fill gives a
    // crisp right edge instead of letting the bg/grid bleed through and read as
    // right-side asymmetry against the hard left window border.
    p.fillRect(strip, AetherSDR::ThemeManager::instance().color("color.background.0"));

    // Left border line
    p.setPen(AetherSDR::ThemeManager::instance().color("color.background.2"));
    p.drawLine(stripX, specRect.top(), stripX, specRect.bottom());

    // ── Up/Down arrows side by side at top ─────────────────────────────
    const int halfW = DBM_STRIP_W / 2;
    const int upCx  = stripX + halfW / 2;       // left half center
    const int dnCx  = stripX + halfW + halfW / 2; // right half center
    const int arrowRowTop =
        specRect.top() + dbmArrowRowTop(m_topInset, specRect.height(), DBM_ARROW_H);
    const int arrowTop = arrowRowTop + 2;
    const int arrowBot = arrowRowTop + DBM_ARROW_H - 2;

    p.setPen(Qt::NoPen);
    p.setBrush(AetherSDR::ThemeManager::instance().color("color.text.secondary"));

    // Up arrow (▲) — left side
    QPolygon upTri;
    upTri << QPoint(upCx - 5, arrowBot)
          << QPoint(upCx + 5, arrowBot)
          << QPoint(upCx,     arrowTop);
    p.drawPolygon(upTri);

    // Down arrow (▼) — right side
    QPolygon dnTri;
    dnTri << QPoint(dnCx - 5, arrowTop)
          << QPoint(dnCx + 5, arrowTop)
          << QPoint(dnCx,     arrowBot);
    p.drawPolygon(dnTri);
}

void SpectrumWidget::drawDbmScaleLabels(QPainter& p, const QRect& specRect,
                                        float topDbm, float rangeDb)
{
    if (rangeDb <= 0.0f) {
        return;
    }
    const int stripX = specRect.right() - DBM_STRIP_W + 1;

    // ── dBm labels — full-height LINEAR axis: topDbm at the top, topDbm-rangeDb
    //    at the baseline, evenly spaced across specRect.height(). ──────────
    QFont f = p.font();
    f.setBold(false); // Match the strip repaint even after bold indicators.
    f.setPointSize(7);
    p.setFont(f);
    const QFontMetrics fm(f);

    const int labelTop = specRect.top()
        + dbmArrowRowTop(m_topInset, specRect.height(), DBM_ARROW_H) + DBM_ARROW_H + 4;

    // Use adaptive step: aim for ~4-6 labels
    float rawStep = rangeDb / 5.0f;
    float stepDb;
    if      (rawStep >= 20.0f) stepDb = 20.0f;
    else if (rawStep >= 10.0f) stepDb = 10.0f;
    else if (rawStep >= 5.0f)  stepDb = 5.0f;
    else                        stepDb = 2.0f;

    const float bottomDbm = topDbm - rangeDb;
    const float firstLabel = std::ceil(bottomDbm / stepDb) * stepDb;

    auto drawTickLabel = [&](float dbm, int y, int textBaseline) {
        p.setPen(AetherSDR::ThemeManager::instance().color("color.background.3"));
        p.drawLine(stripX, y, stripX + 4, y);

        const QString label = QString::number(static_cast<int>(std::lround(dbm)));
        p.setPen(AetherSDR::ThemeManager::instance().color("color.text.secondary"));
        p.drawText(stripX + 6, textBaseline, label);
    };

    for (float dbm = firstLabel; dbm <= topDbm; dbm += stepDb) {
        const float frac = (topDbm - dbm) / rangeDb;
        const int y = specRect.top() + static_cast<int>(frac * specRect.height());
        if (y < labelTop || y > specRect.bottom() - 5) continue;

        drawTickLabel(dbm, y, y + fm.ascent() / 2);
    }

    const int bottomY = specRect.bottom();
    if (bottomY >= labelTop) {
        drawTickLabel(bottomDbm, bottomY, bottomY - 2);
    }
}

void SpectrumWidget::drawDbmScale(QPainter& p, const QRect& specRect)
{
    drawDbmScaleChrome(p, specRect);
    drawDbmScaleLabels(p, specRect, m_refLevel, m_dynamicRange);
}

// ─── dBm scale strip for 3D stacked-trace mode ───────────────────────────────
//
// In 3D mode, a single right-side axis cannot be pixel-exact for every
// perspective row. Keep it as a full-height amplitude reference anchored to the
// 3D floor, so plain drag visibly shifts the dBm numbers and Ctrl/Meta-drag
// changes the span.
void SpectrumWidget::drawDbmScale3D(QPainter& p, const QRect& specRect,
                                    float floorDbm)
{
    drawDbmScaleChrome(p, specRect);
    // Round the span the same way the mesh/CPU surface do (buildDssImage /
    // renderGpuFrame use std::round(span*2)/2) so labels and surface agree to
    // the pixel instead of a sub-dB top/bottom skew (#3937).
    const float span = std::round(dssSpanDb() * 2.0f) / 2.0f;
    drawDbmScaleLabels(p, specRect, floorDbm + span, span);
}

// ─── Time scale (right edge of waterfall) ─────────────────────────────────────

void SpectrumWidget::drawTimeScale(QPainter& p, const QRect& wfRect)
{
    const QRect strip = waterfallTimeScaleRect(wfRect);
    const int stripX = strip.x();

    // Background. The frequency mapping reserves exactly DBM_STRIP_W (#3482),
    // so only the rightmost DBM_STRIP_W of the strip sits over dead canvas —
    // that part is opaque, matching the dBm strip, for a crisp right edge. In
    // history mode (LIVE off) the strip widens to 72 px and its LEFT half lies
    // on top of *mapped* waterfall content: keep that overlap translucent so
    // scrubbed history stays readable beneath the extra timestamps rather than
    // being blacked out by an opaque fill.
    const QColor bg0 = AetherSDR::ThemeManager::instance().color("color.background.0");
    if (strip.width() > DBM_STRIP_W) {
        const QRect overlap(stripX, strip.top(),
                            strip.width() - DBM_STRIP_W, strip.height());
        const QRect reserved(stripX + overlap.width(), strip.top(),
                             DBM_STRIP_W, strip.height());
        p.fillRect(overlap, AetherSDR::theme::withAlpha("color.background.0", 220));
        p.fillRect(reserved, bg0);
    } else {
        p.fillRect(strip, bg0);
    }

    // Left border line
    p.setPen(AetherSDR::ThemeManager::instance().color("color.background.2"));
    p.drawLine(stripX, wfRect.top(), stripX, wfRect.bottom());

    const QRect liveRect = waterfallLiveButtonRect(wfRect);
    if (!liveRect.isEmpty()) {
        p.setPen(AetherSDR::ThemeManager::instance().color("color.meter.bar.fill"));
        // Dedicated, independently-themable tokens for the waterfall LIVE chip
        // (decoupled from the shared accent.danger / text.label semantics, #3744).
        // Red while live, grey while viewing history; recolor either via the theme
        // editor's color.waterfall.live / color.waterfall.history tokens.
        p.setBrush(m_wfLive
            ? AetherSDR::ThemeManager::instance().color("color.waterfall.live")
            : AetherSDR::ThemeManager::instance().color("color.waterfall.history"));
        p.drawRoundedRect(liveRect, 3, 3);

        QFont liveFont = p.font();
        liveFont.setPointSize(7);
        liveFont.setBold(true);
        p.setFont(liveFont);
        p.setPen(m_wfLive ? AetherSDR::ThemeManager::instance().color("color.text.primary") : Qt::white);
        p.drawText(liveRect, Qt::AlignCenter, "LIVE");
    }

    const float msPerRow =
        std::max(1.0f, waterfallTimeScaleMsPerRow());
    const QRect labelRect = strip.adjusted(0, 4, 0, 0);
    const float totalSec = labelRect.height() * msPerRow / 1000.0f;
    if (totalSec <= 0) return;

    QFont f = p.font();
    f.setPointSize(7);
    f.setBold(false);
    p.setFont(f);
    const QFontMetrics fm(f);

    const int minLabelSpacingPx = std::max(18, fm.height() + 4);
    const int maxVisibleLabels =
        std::max(1, labelRect.height() / minLabelSpacingPx);
    const float rawStepSec = totalSec / static_cast<float>(maxVisibleLabels);
    static constexpr float kNiceStepsSec[] = {
        1.0f, 2.0f, 5.0f, 10.0f, 15.0f, 30.0f,
        60.0f, 120.0f, 300.0f, 600.0f, 900.0f, 1800.0f,
        3600.0f, 7200.0f, 14400.0f, 28800.0f
    };
    float stepSec = kNiceStepsSec[sizeof(kNiceStepsSec) / sizeof(kNiceStepsSec[0]) - 1];
    for (const float candidate : kNiceStepsSec) {
        if (candidate >= rawStepSec) {
            stepSec = candidate;
            break;
        }
    }

    const auto liveLabelForSeconds = [](float seconds) {
        const int roundedSec = static_cast<int>(std::lround(seconds));
        if (roundedSec < 60) {
            return QString("%1s").arg(roundedSec);
        }
        if (roundedSec < 3600) {
            return QString("%1m").arg(static_cast<int>(std::lround(roundedSec / 60.0)));
        }
        const double hours = roundedSec / 3600.0;
        if (hours < 10.0 && roundedSec % 3600 != 0) {
            return QString("%1h").arg(QString::number(hours, 'f', 1));
        }
        return QString("%1h").arg(static_cast<int>(std::lround(hours)));
    };

    for (float sec = 0; sec <= totalSec; sec += stepSec) {
        const float frac = sec / totalSec;
        const int y = labelRect.top() + static_cast<int>(frac * labelRect.height());
        if (y > wfRect.bottom() - 5) continue;

        // Tick mark
        p.setPen(AetherSDR::ThemeManager::instance().color("color.background.3"));
        p.drawLine(stripX, y, stripX + 4, y);

        const QString label = m_wfLive
            ? liveLabelForSeconds(sec)
            : pausedTimeLabelForAge(m_wfHistoryOffsetRows
                                    + static_cast<int>(std::round(sec * 1000.0f / msPerRow)));

        p.setPen(AetherSDR::ThemeManager::instance().color("color.text.secondary"));
        const QRect textRect(stripX + 6, y - fm.height() / 2,
                             strip.width() - 10, fm.height());
        if (m_wfLive) {
            p.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, label);
        } else {
            p.drawText(textRect, Qt::AlignRight | Qt::AlignVCenter, label);
        }
    }
}

// ─── Off-screen VFO indicator ─────────────────────────────────────────────────

void SpectrumWidget::drawOffScreenSlices(QPainter& p, const QRect& specRect)
{
    const double startMhz = m_centerMhz - effectiveBandwidthMhz() / 2.0;
    const double endMhz   = m_centerMhz + effectiveBandwidthMhz() / 2.0;

    m_offScreenRects.resize(m_sliceOverlays.size());
    int leftNextY = specRect.top() + m_topInset + 20;
    int rightNextY = leftNextY;

    for (int oi = 0; oi < m_sliceOverlays.size(); ++oi) {
        const auto& so = m_sliceOverlays[oi];
        m_offScreenRects[oi] = QRect();

        if (so.freqMhz >= startMhz && so.freqMhz <= endMhz) continue;

        const bool isRight = (so.freqMhz > endMhz);
        const QColor col = so.inCapture ? sliceColorForOverlay(so)
            : AetherSDR::ThemeManager::instance().color("color.accent.warning");
        // Letter on the off-screen pill follows the same display mode as
        // the marker colour: per-client letter (with Unicode subscript)
        // in RadioIndexed mode, global letter in Global mode (#2606).
        QString letter = SliceLabel::unicodeForm(so.sliceId, so.perClientLetter);
        if (letter.isEmpty())
            letter = QString(QChar('A' + (so.sliceId % kSliceColorCount)));

        long long hz = static_cast<long long>(std::round(so.freqMhz * 1e6));
        int mhzPart = static_cast<int>(hz / 1000000);
        int khzPart = static_cast<int>((hz / 1000) % 1000);
        const QString freqStr = QString("%1.%2").arg(mhzPart).arg(khzPart, 3, 10, QChar('0'));

        const int hovAlpha = (oi == m_hoveringOffScreenIdx) ? 230 : (so.isActive ? 180 : 100);
        const int padH = 4;

        QFont bigFont = p.font(); bigFont.setPointSize(16); bigFont.setBold(true);
        QFont smallFont = p.font(); smallFont.setPointSize(10); smallFont.setBold(true);
        const QFontMetrics bigFm(bigFont);
        const QFontMetrics smallFm(smallFont);

        const QString chevron = isRight ? " >" : "< ";
        const QString sliceAndChevron = isRight ? QString(letter) + chevron : chevron + letter;

        int topLineW = bigFm.horizontalAdvance(sliceAndChevron);
        int txW = 0;
        if (so.isTxSlice) { txW = smallFm.horizontalAdvance("TX "); topLineW += txW; }
        const QString detail = so.inCapture ? freqStr
            : freqStr + tr("  OUT OF CAPTURE");
        const int freqW = smallFm.horizontalAdvance(detail);
        const int boxW = std::max(topLineW, freqW) + 2 * padH;
        const int boxH = bigFm.height() + smallFm.height() + 4;

        int& nextY = isRight ? rightNextY : leftNextY;
        int boxY = nextY;

        int boxX;
        if (isRight) {
            boxX = specRect.right() - DBM_STRIP_W - boxW - 4;
        } else {
            int leftMargin = 4;
            const QRect occluded = leftOccludedRect();
            if (!occluded.isNull())
                leftMargin = occluded.width() + 2;
            boxX = specRect.left() + leftMargin;
        }

        // The VFO is a child widget above this painted marker. When an
        // off-screen slice pins that card to an edge, keep the whole pill
        // clear of it, including the parked-slice status line.
        for (VfoWidget* vfo : m_vfoWidgets) {
            if (!vfo || !vfo->isVisible()
                || !QRect(boxX, boxY, boxW, boxH).intersects(vfo->geometry())) {
                continue;
            }
            const int belowY = vfo->geometry().bottom() + 5;
            if (belowY + boxH <= specRect.bottom() + 1) {
                boxY = belowY;
            } else {
                // Short panels can have no room beneath an expanded flag.
                // Its external buttons extend up to 22 px past the card.
                const int besideX = isRight
                    ? vfo->geometry().left() - boxW - 26
                    : vfo->geometry().right() + 26;
                if (besideX >= specRect.left() + 4
                    && besideX + boxW <= specRect.right() - DBM_STRIP_W - 3) {
                    boxX = besideX;
                }
            }
        }
        nextY = boxY + boxH + 4;

        m_offScreenRects[oi] = QRect(boxX, boxY, boxW, boxH);

        // Draw with slice color
        p.setPen(QColor(col.red(), col.green(), col.blue(), hovAlpha));
        int tx = boxX + padH;
        const int topBaseline = boxY + bigFm.ascent();

        if (isRight) {
            if (so.isTxSlice) { p.setFont(smallFont); p.drawText(tx, boxY + smallFm.ascent(), "TX "); tx += txW; }
            p.setFont(bigFont); p.drawText(tx, topBaseline, sliceAndChevron);
        } else {
            p.setFont(bigFont); p.drawText(tx, topBaseline, sliceAndChevron);
            tx += bigFm.horizontalAdvance(sliceAndChevron);
            if (so.isTxSlice) { p.setFont(smallFont); p.drawText(tx, boxY + smallFm.ascent(), " TX"); }
        }

        p.setFont(smallFont);
        p.setPen(QColor(col.red(), col.green(), col.blue(), hovAlpha));
        const int freqY = topBaseline + smallFm.height() + 2;
        if (isRight) p.drawText(boxX + boxW - padH - freqW, freqY, detail);
        else         p.drawText(boxX + padH, freqY, detail);
    }
}

} // namespace AetherSDR
