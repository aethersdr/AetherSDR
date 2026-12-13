// Deterministic construction and mechanics regression test for the PWR
// applet's cross-needle Forward/Reflected power and SWR face.

#include "TestSettingsProfile.h"
#include "gui/CrossNeedleMeterGeometry.h"
#include "gui/CrossNeedleMeterWidget.h"
#include "gui/CrossNeedleRangeSelector.h"

#include <QAccessible>
#include <QApplication>
#include <QColor>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFontMetricsF>
#include <QImage>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace AetherSDR;

namespace {

int g_failed = 0;

void report(const char *name, bool ok, const std::string &detail = {}) {
    std::printf("%s %-58s %s\n", ok ? "[ OK ]" : "[FAIL]", name, detail.c_str());
    if (!ok) {
        ++g_failed;
    }
}

bool near(double actual, double expected, double tolerance) {
    return std::abs(actual - expected) <= tolerance;
}

int darkestPixelSumNear(const QImage &image, const QPointF &point, int radius) {
    int darkest = 255 * 3;
    const int centerX = qRound(point.x());
    const int centerY = qRound(point.y());
    for (int y = centerY - radius; y <= centerY + radius; ++y) {
        for (int x = centerX - radius; x <= centerX + radius; ++x) {
            if (!image.rect().contains(x, y)) {
                continue;
            }
            const QColor color = image.pixelColor(x, y);
            darkest = std::min(darkest, color.red() + color.green() + color.blue());
        }
    }
    return darkest;
}

QImage renderWidget(QWidget &widget) {
    QImage image(widget.size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    widget.render(&image);
    return image;
}

void processEventsFor(int milliseconds) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < milliseconds) {
        QApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    // A stalled runner can pass the deadline inside the sleep; dispatch any
    // timer that fell due meanwhile so the caller sees it as fired.
    QApplication::processEvents(QEventLoop::AllEvents, 5);
}

// #7749: the widget tests run the real hold timer on a shortened hold, so each
// wait costs a fraction of the production 1.5 s. 400 ms still spans four
// samples at the 10 Hz meter cadence (production spans 15), so samples arrive
// while a hold is pending.
constexpr int kTestHoldMs = 400;
// Room for a late QTimer on Windows (15.6 ms tick, 5% coarse-timer slack). A
// stalled runner only lengthens a wait, and processEventsFor() dispatches any
// timer that fell due inside it.
constexpr int kTestHoldMarginMs = 150;
constexpr int kPastTestHoldMs = kTestHoldMs + kTestHoldMarginMs;
// The radio's meter cadence the widget tests model.
constexpr int kMeterTickMs = 100;

int differingPixels(const QImage &first, const QImage &second) {
    if (first.size() != second.size()) {
        return -1;
    }
    int count = 0;
    for (int y = 0; y < first.height(); ++y) {
        for (int x = 0; x < first.width(); ++x) {
            if (first.pixel(x, y) != second.pixel(x, y)) {
                ++count;
            }
        }
    }
    return count;
}

int differingPixels(const QImage &first, const QImage &second, const QRect &area) {
    if (first.size() != second.size()) {
        return -1;
    }
    const QRect clipped = area.intersected(first.rect());
    int count = 0;
    for (int y = clipped.top(); y <= clipped.bottom(); ++y) {
        for (int x = clipped.left(); x <= clipped.right(); ++x) {
            if (first.pixel(x, y) != second.pixel(x, y)) {
                ++count;
            }
        }
    }
    return count;
}

double meanLuminance(const QImage &image, const QRect &area) {
    const QRect clipped = area.intersected(image.rect());
    if (clipped.isEmpty()) {
        return 0.0;
    }
    double total = 0.0;
    int count = 0;
    for (int y = clipped.top(); y <= clipped.bottom(); ++y) {
        for (int x = clipped.left(); x <= clipped.right(); ++x) {
            const QColor color = image.pixelColor(x, y);
            total += 0.2126 * color.red() + 0.7152 * color.green() + 0.0722 * color.blue();
            ++count;
        }
    }
    return count > 0 ? total / count : 0.0;
}

double distanceToSegment(const QPointF &point, const QPointF &start, const QPointF &end) {
    const QPointF segment = end - start;
    const double lengthSquared = QPointF::dotProduct(segment, segment);
    if (lengthSquared <= 0.0) {
        return std::hypot(point.x() - start.x(), point.y() - start.y());
    }
    const double fraction = std::clamp(
        QPointF::dotProduct(point - start, segment) / lengthSquared, 0.0, 1.0);
    const QPointF nearest = start + segment * fraction;
    return std::hypot(point.x() - nearest.x(), point.y() - nearest.y());
}

double distanceToPathOrUpperContinuation(const QPointF &point, const QPainterPath &path) {
    if (path.isEmpty()) {
        return std::numeric_limits<double>::infinity();
    }
    double distance = std::numeric_limits<double>::infinity();
    for (int element = 1; element < path.elementCount(); ++element) {
        distance = std::min(distance,
                            distanceToSegment(point, path.elementAt(element - 1),
                                              path.elementAt(element)));
    }
    if (path.elementCount() >= 2) {
        const QPointF end = path.currentPosition();
        QPointF direction = end - QPointF(path.elementAt(path.elementCount() - 2));
        const double length = std::hypot(direction.x(), direction.y());
        if (length > 1e-12) {
            direction /= length;
            const double projection = std::max(0.0, QPointF::dotProduct(point - end, direction));
            const QPointF nearest = end + direction * projection;
            distance = std::min(distance,
                                std::hypot(point.x() - nearest.x(), point.y() - nearest.y()));
        }
    }
    return distance;
}

QPointF pointOnScale(const CrossNeedleMeterGeometry::Scale &scale, double angle) {
    return scale.center + QPointF(std::cos(angle), std::sin(angle)) * scale.radius;
}

double targetPowerRatio(const CrossNeedleMeterGeometry::SwrGuide &guide) {
    if (std::isinf(guide.swr)) {
        return 1.0;
    }
    const double reflectionCoefficient = (guide.swr - 1.0) / (guide.swr + 1.0);
    return reflectionCoefficient * reflectionCoefficient;
}

QPointF pointOnPathAtY(const QPainterPath &path, double y) {
    if (path.isEmpty()) {
        return {};
    }
    QPointF closest = path.elementAt(0);
    double closestDistance = std::abs(closest.y() - y);
    for (int index = 1; index < path.elementCount(); ++index) {
        const QPointF first = path.elementAt(index - 1);
        const QPointF second = path.elementAt(index);
        const double firstOffset = first.y() - y;
        const double secondOffset = second.y() - y;
        if (firstOffset * secondOffset <= 0.0 && first.y() != second.y()) {
            const double fraction = (y - first.y()) / (second.y() - first.y());
            return first + (second - first) * fraction;
        }
        if (std::abs(secondOffset) < closestDistance) {
            closest = second;
            closestDistance = std::abs(secondOffset);
        }
    }
    return closest;
}

double maskBoundaryYAtX(const CrossNeedleMeterGeometry &geometry, double x) {
    const QVector<QPointF> &boundary = geometry.mask.boundary;
    if (boundary.isEmpty()) {
        return geometry.mask.bottomY;
    }
    if (x <= boundary.first().x()) {
        return boundary.first().y();
    }
    for (int index = 1; index < boundary.size(); ++index) {
        const QPointF first = boundary[index - 1];
        const QPointF second = boundary[index];
        if (x <= second.x()) {
            const double span = second.x() - first.x();
            const double fraction = span > 0.0 ? (x - first.x()) / span : 0.0;
            return first.y() + (second.y() - first.y()) * fraction;
        }
    }
    return boundary.last().y();
}

void testResourceAndConstruction() {
    QString error;
    const CrossNeedleMeterGeometry geometry = CrossNeedleMeterGeometry::loadResource(&error);
    report("semantic cross-needle JSON resource validates", geometry.isValid(),
           error.toStdString());
    report("compiled degraded fallback remains mechanically valid",
           CrossNeedleMeterGeometry::fallback().isValid());
    if (!geometry.isValid()) {
        return;
    }

    CrossNeedleMeterGeometry impossibleLabelGeometry = geometry;
    impossibleLabelGeometry.swrGuides = {geometry.swrGuides.first()};
    impossibleLabelGeometry.typography.swrNumberPixels = 2000;
    QString impossibleLabelError;
    report("resource validation rejects an unsatisfiable SWR label layout",
           !impossibleLabelGeometry.isValid(&impossibleLabelError) &&
               impossibleLabelError.contains(QStringLiteral("label")),
           impossibleLabelError.toStdString());

    const auto rejectsMask = [&geometry](CrossNeedleMeterGeometry candidate,
                                         const char *description) {
        QString maskError;
        report(description,
               !candidate.isValid(&maskError) &&
                   maskError.contains(QStringLiteral("lower mask")),
               maskError.toStdString());
    };
    CrossNeedleMeterGeometry unsortedMask = geometry;
    std::swap(unsortedMask.mask.boundary[1], unsortedMask.mask.boundary[2]);
    rejectsMask(unsortedMask, "resource validation rejects an unsorted lower mask");
    CrossNeedleMeterGeometry duplicateMaskX = geometry;
    duplicateMaskX.mask.boundary[1].setX(duplicateMaskX.mask.boundary[0].x());
    rejectsMask(duplicateMaskX, "resource validation rejects duplicate mask x coordinates");
    CrossNeedleMeterGeometry outOfBoundsMask = geometry;
    outOfBoundsMask.mask.boundary[0].setX(-1.0);
    rejectsMask(outOfBoundsMask, "resource validation rejects an out-of-bounds lower mask");
    CrossNeedleMeterGeometry asymmetricMask = geometry;
    asymmetricMask.mask.boundary[0].setY(
        asymmetricMask.mask.boundary[0].y() - 1.0);
    rejectsMask(asymmetricMask, "resource validation rejects an asymmetric lower mask");
    CrossNeedleMeterGeometry nonFiniteMask = geometry;
    nonFiniteMask.mask.boundary[0].setY(
        std::numeric_limits<double>::infinity());
    rejectsMask(nonFiniteMask, "resource validation rejects a non-finite lower mask");

    report("semantic geometry format is versioned", geometry.formatVersion == 6);
    report("angled-rest concave response design revision is retained",
           geometry.designVersion == 20);
    report("face material keeps editable deterministic gradient layers",
           geometry.faceGradient.middleStop > 0.0 && geometry.faceGradient.middleStop < 1.0 &&
               geometry.faceGradient.glowRadius > 0.0 &&
               geometry.faceGradient.vignetteRadius > 0.0 &&
               geometry.faceGradient.vignetteClearStop > 0.0);
    report("dark-room uplight keeps editable deterministic lamp layers",
           geometry.uplightGradient.haloRadius > geometry.uplightGradient.hotspotRadius &&
               geometry.uplightGradient.hotspotRadius > geometry.uplightGradient.bloomRadius &&
               geometry.uplightGradient.haloCenter.x() == geometry.canvasWidth / 2.0 &&
               geometry.uplightGradient.hotspotCenter.x() == geometry.canvasWidth / 2.0 &&
               geometry.uplightGradient.bloomCenter.x() == geometry.canvasWidth / 2.0 &&
               geometry.uplightGradient.hotspotCenter.y() >
                   geometry.uplightGradient.haloCenter.y() &&
               geometry.uplightGradient.bloomInner.alpha() >
                   geometry.uplightGradient.haloInner.alpha() &&
               geometry.uplightGradient.haloShoulderStop >
                   geometry.uplightGradient.haloMiddleStop &&
               geometry.uplightGradient.paperGrainOpacity >= 0.09 &&
               geometry.uplightGradient.scaleSeparator.alpha() < 255 &&
               geometry.uplightGradient.scaleSeparator.red() < 160);
    report("graphite dark keeps editable deterministic material layers",
           geometry.darkTheme.ambientRadius > geometry.darkTheme.glowRadius &&
               geometry.darkTheme.ambientCenter.x() == geometry.canvasWidth / 2.0 &&
               geometry.darkTheme.glowCenter.x() == geometry.canvasWidth / 2.0 &&
               geometry.darkTheme.paperGrainOpacity >= 0.20 &&
               geometry.darkTheme.text.red() + geometry.darkTheme.text.green() +
                       geometry.darkTheme.text.blue() >
                   geometry.darkTheme.middle.red() + geometry.darkTheme.middle.green() +
                           geometry.darkTheme.middle.blue() +
                       400 &&
               geometry.darkTheme.scaleInner.blue() > geometry.darkTheme.scaleInner.red());
    report("needles keep an editable restrained physical material stack",
           geometry.needleStyle.edgeWidth < geometry.needleStyle.lineWidth &&
               geometry.needleStyle.highlightWidth < geometry.needleStyle.lineWidth &&
               geometry.needleStyle.edgeOffset > geometry.needleStyle.highlightOffset &&
               geometry.needleStyle.softShadowWidth > geometry.needleStyle.shadowWidth &&
               geometry.needleStyle.softShadowOffset.x() >
                   geometry.needleStyle.shadowOffset.x() &&
               geometry.needleStyle.softShadowOffset.y() >
                   geometry.needleStyle.shadowOffset.y() &&
               geometry.needleStyle.softShadow.alpha() < geometry.needleStyle.shadow.alpha() &&
               geometry.darkTheme.needleHighlight.lightness() >
                   geometry.darkTheme.needle.lightness() &&
               geometry.darkTheme.needleEdge.lightness() <
                   geometry.darkTheme.needle.lightness());
    report("power scales retain editable code-drawn vintage ink layers",
           geometry.scaleStyle.ribbonWidth >= 24.0 && geometry.scaleStyle.outerWidth >= 7.0 &&
               geometry.scaleStyle.separatorWidth >= 3.0 &&
               geometry.scaleStyle.calibrationWidth >= 3.0 &&
               geometry.scaleStyle.innerWidth >= 4.0 &&
               geometry.scaleStyle.majorTickWidth > geometry.scaleStyle.minorTickWidth &&
               geometry.scaleStyle.calibration.red() > geometry.scaleStyle.calibration.green() &&
               geometry.scaleStyle.inner.blue() > geometry.scaleStyle.inner.red());
    report("two concealed movement pivots are level",
           near(geometry.forwardScale.center.y(), geometry.reflectedScale.center.y(), 0.001));
    report("concealed movement pivots mirror about face center",
           near(geometry.forwardScale.center.x() + geometry.reflectedScale.center.x(),
                geometry.canvasWidth, 0.001));
    report("both pivots remain below the visible face",
           geometry.forwardScale.center.y() > geometry.canvasHeight &&
               geometry.reflectedScale.center.y() > geometry.canvasHeight);

    const QPointF forwardStart =
        pointOnScale(geometry.forwardScale, geometry.forwardScale.startRadians);
    const QPointF reflectedStart =
        pointOnScale(geometry.reflectedScale, geometry.reflectedScale.startRadians);
    report("left and right graph starts are level",
           near(forwardStart.y(), reflectedStart.y(), 0.01));
    report("left and right graph starts are horizontally mirrored",
           near(forwardStart.x() + reflectedStart.x(), geometry.canvasWidth, 0.01));

    const QPointF forwardEnd =
        pointOnScale(geometry.forwardScale, geometry.forwardScale.endRadians);
    const QPointF reflectedEnd =
        pointOnScale(geometry.reflectedScale, geometry.reflectedScale.endRadians);
    report("top graph endpoints are visually symmetric",
           near(forwardEnd.x() + reflectedEnd.x(), geometry.canvasWidth, 8.0) &&
               near(forwardEnd.y(), reflectedEnd.y(), 8.0));

    report("forward graph retains 16 calibrated major ticks",
           geometry.forwardScale.values.size() == 16);
    report("reflected graph retains 16 calibrated major ticks",
           geometry.reflectedScale.values.size() == 16);
    double maximumRuntimeTickErrorPixels = 0.0;
    double maximumReferenceFitErrorPixels = 0.0;
    bool referenceFitsWithinDeclaredBudget = true;
    for (int index = 0; index < geometry.forwardScale.values.size(); ++index) {
        const double angle =
            geometry.forwardAngle(geometry.forwardScale.values[index], 1.0);
        maximumRuntimeTickErrorPixels =
            std::max(maximumRuntimeTickErrorPixels,
                     std::abs(angle - geometry.forwardScale.anglesRadians[index]) *
                         geometry.forwardScale.radius);
        if (index > 0) {
            const double referenceError =
                std::abs(angle - geometry.forwardScale.referenceAnglesRadians[index]) *
                geometry.forwardScale.radius;
            maximumReferenceFitErrorPixels =
                std::max(maximumReferenceFitErrorPixels, referenceError);
            referenceFitsWithinDeclaredBudget =
                referenceFitsWithinDeclaredBudget &&
                referenceError <= geometry.forwardScale.maximumReferenceErrorPixels;
        }
    }
    for (int index = 0; index < geometry.reflectedScale.values.size(); ++index) {
        const double angle =
            geometry.reflectedAngle(geometry.reflectedScale.values[index], 1.0);
        maximumRuntimeTickErrorPixels =
            std::max(maximumRuntimeTickErrorPixels,
                     std::abs(angle - geometry.reflectedScale.anglesRadians[index]) *
                         geometry.reflectedScale.radius);
        if (index > 0) {
            const double referenceError =
                std::abs(angle - geometry.reflectedScale.referenceAnglesRadians[index]) *
                geometry.reflectedScale.radius;
            maximumReferenceFitErrorPixels =
                std::max(maximumReferenceFitErrorPixels, referenceError);
            referenceFitsWithinDeclaredBudget =
                referenceFitsWithinDeclaredBudget &&
                referenceError <= geometry.reflectedScale.maximumReferenceErrorPixels;
        }
    }
    const auto responseIsMonotone = [](const CrossNeedleMeterGeometry::Scale &scale) {
        for (int index = 1; index < scale.responseCoefficients.size(); ++index) {
            if (scale.responseCoefficients[index] + 1e-12 <
                scale.responseCoefficients[index - 1]) {
                return false;
            }
        }
        return true;
    };
    const auto responseIsConcave = [](const CrossNeedleMeterGeometry::Scale &scale) {
        for (int index = 0; index + 2 < scale.responseCoefficients.size(); ++index) {
            if (scale.responseCoefficients[index + 2] -
                    2.0 * scale.responseCoefficients[index + 1] +
                    scale.responseCoefficients[index] >
                1e-12) {
                return false;
            }
        }
        return true;
    };
    report("both movements use a smooth monotonic concave response",
           geometry.forwardScale.responseModel == QStringLiteral("concave_bernstein_v1") &&
               geometry.reflectedScale.responseModel == QStringLiteral("concave_bernstein_v1") &&
               geometry.forwardScale.responseCoefficients.size() == 6 &&
               geometry.reflectedScale.responseCoefficients.size() == 6 &&
               responseIsMonotone(geometry.forwardScale) &&
               responseIsMonotone(geometry.reflectedScale) &&
               responseIsConcave(geometry.forwardScale) &&
               responseIsConcave(geometry.reflectedScale));
    report("calibrated positive-power ticks use the exact live movement response",
           maximumRuntimeTickErrorPixels <= 1e-8,
           "max_error_px=" + std::to_string(maximumRuntimeTickErrorPixels));
    report("needles park on their printed zero mark (angled rest on the dial)",
           near(CrossNeedleMeterGeometry::printedAngleForIndex(geometry.forwardScale, 0),
                geometry.forwardScale.anglesRadians[0], 1e-12) &&
               near(geometry.forwardScale.anglesRadians[0],
                    geometry.forwardScale.responseStartRadians, 1e-12) &&
               near(CrossNeedleMeterGeometry::printedAngleForIndex(geometry.reflectedScale, 0),
                    geometry.reflectedScale.anglesRadians[0], 1e-12) &&
               near(geometry.reflectedScale.anglesRadians[0],
                    geometry.reflectedScale.responseStartRadians, 1e-12));
    report("constrained movement fits retain the photographed scale observations",
           referenceFitsWithinDeclaredBudget,
           "max_reference_error_px=" +
               std::to_string(maximumReferenceFitErrorPixels));

    double maximumSecondDerivativeJump = 0.0;
    const auto measureSecondDerivativeJumps =
        [&maximumSecondDerivativeJump](const CrossNeedleMeterGeometry::Scale &scale,
                                       const auto &angleAt) {
            const double step = scale.values.last() * 1e-4;
            for (int index = 1; index + 1 < scale.values.size(); ++index) {
                const double value = scale.values[index];
                const double atKnot = angleAt(value);
                const double leftSecond =
                    (atKnot - 2.0 * angleAt(value - step) +
                     angleAt(value - 2.0 * step)) /
                    (step * step);
                const double rightSecond =
                    (angleAt(value + 2.0 * step) -
                     2.0 * angleAt(value + step) + atKnot) /
                    (step * step);
                maximumSecondDerivativeJump =
                    std::max(maximumSecondDerivativeJump,
                             std::abs(rightSecond - leftSecond));
            }
        };
    measureSecondDerivativeJumps(
        geometry.forwardScale,
        [&geometry](double value) { return geometry.forwardAngle(value, 1.0); });
    measureSecondDerivativeJumps(
        geometry.reflectedScale,
        [&geometry](double value) { return geometry.reflectedAngle(value, 1.0); });
    report("movement second derivatives stay continuous across calibration knots",
           maximumSecondDerivativeJump <= 0.01,
           "max_jump=" + std::to_string(maximumSecondDerivativeJump));
    report("forward graph retains five-way minor subdivision",
           geometry.forwardScale.minorSubdivisions == 5);
    report("reflected graph retains two-way minor subdivision",
           geometry.reflectedScale.minorSubdivisions == 2);
    report("reflected graph is continuously painted behind Forward graph",
           geometry.scaleOverlap.reflectedBehindForward);
    report("reflected underpass mask remains deliberately narrow",
           geometry.scaleOverlap.reflectedGapHalfSpanRadians > 0.0 &&
               geometry.scaleOverlap.reflectedGapHalfSpanRadians <= 0.015);
    report("side labels use readable mirrored rotations",
           near(geometry.forwardTitle.rotationDegrees, -geometry.reflectedTitle.rotationDegrees,
                0.001) &&
               geometry.forwardTitle.rotationDegrees < 0.0 &&
               geometry.reflectedTitle.rotationDegrees > 0.0);
    report("power-unit labels remain mirrored outside the top arcs",
           near(geometry.forwardUnitCenter.x() + geometry.reflectedUnitCenter.x(),
                geometry.canvasWidth, 0.001) &&
               near(geometry.forwardUnitCenter.y(), geometry.reflectedUnitCenter.y(), 0.001) &&
               geometry.forwardUnitCenter.x() < 400.0 && geometry.reflectedUnitCenter.x() > 1100.0);
    report("power numbers clear the graph ticks", geometry.forwardScale.labelOffset >= 50.0 &&
                                                      geometry.reflectedScale.labelOffset >= 50.0);
    report("side titles move outward symmetrically with scale numbers",
           near(geometry.forwardTitle.center.x() + geometry.reflectedTitle.center.x(),
                geometry.canvasWidth, 0.001) &&
               geometry.forwardTitle.center.x() <= 145.0 &&
               geometry.reflectedTitle.center.x() >= 1355.0);
    report("range legend names the active range's forward and reflected full scale",
           geometry.rangeLegendText(1.0) == QStringLiteral("RANGE\n20 W\n4 W") &&
               geometry.rangeLegendText(10.0) == QStringLiteral("RANGE\n200 W\n40 W") &&
               geometry.rangeLegendText(50.0) == QStringLiteral("RANGE\n1 kW\n200 W") &&
               geometry.rangeLegendText(100.0) == QStringLiteral("RANGE\n2 kW\n400 W") &&
               geometry.rangeLabelCenter.x() >= 1300.0 && geometry.rangeLabelCenter.y() <= 125.0);
    report("range ladder is 1-2-5 plus 600 W, from 20 W to 2 kW forward full scale",
           geometry.rangeMultipliers ==
               QVector<double>({1.0, 2.0, 5.0, 10.0, 20.0, 30.0, 50.0, 100.0}) &&
               near(geometry.forwardFullScaleWatts(1.0), 20.0, 1e-9) &&
               near(geometry.reflectedFullScaleWatts(1.0), 4.0, 1e-9));
    report("face typography retains enlarged readable design sizes",
           geometry.typography.scaleNumberPixels >= 42 &&
               geometry.typography.sideTitlePixels >= 50 &&
               geometry.typography.swrNumberPixels >= 36 && geometry.typography.rangePixels >= 26 &&
               geometry.typography.unitPixels >= 40 && geometry.typography.maskLabelPixels >= 46);
    const QStringList expectedGuideOrder = {
        QStringLiteral("infinity"), QStringLiteral("8"),   QStringLiteral("4"),
        QStringLiteral("3"),        QStringLiteral("2.5"), QStringLiteral("2"),
        QStringLiteral("1.7"),      QStringLiteral("1.5"), QStringLiteral("1.4"),
        QStringLiteral("1.3"),      QStringLiteral("1.2"), QStringLiteral("1.1")};
    report("SWR fan retains all 12 semantic constant-ratio guides",
           geometry.swrGuides.size() == expectedGuideOrder.size());
    report("SWR construction exposes editable clearance, gap, and sampling",
           geometry.swrStyle.graphClearance > 0.0 &&
               geometry.swrStyle.graphClearance <
                   std::min(geometry.forwardScale.radius, geometry.reflectedScale.radius) &&
               geometry.swrStyle.maskGap >= 0.0 && geometry.swrStyle.curveSamples >= 96);

    bool guideOrderCorrect = geometry.swrGuides.size() == expectedGuideOrder.size();
    bool everyLabelVisible = true;
    bool sampledPaths = true;
    bool contoursShareConvergence = true;
    QPointF convergencePoint;
    double maximumConvergenceSpread = 0.0;
    QVector<double> visibleLowerAngleDeg(geometry.swrGuides.size(), -1.0);
    QVector<int> visibleSampleCount(geometry.swrGuides.size(), 0);
    bool mechanicallyCalibrated = true;
    bool labelsNearestOwnGuide = true;
    QStringList misassociatedLabels;
    bool orderedAboveMask = true;
    double maximumEnvelopeGapError = 0.0;
    double maximumRatioError = 0.0;
    double maximumSegmentRatioError = 0.0;
    double maximumPathApproximationError = 0.0;
    double maximumTurnRadians = 0.0;
    double maximumCurvatureStep = 0.0;
    int totalCurvatureReversals = 0;
    int maximumGuideCurvatureReversals = 0;
    double maximumCurveBow = 0.0;
    double minimumLabelSpacing = std::numeric_limits<double>::infinity();
    double minimumOwnGuideMargin = std::numeric_limits<double>::infinity();
    double previousConstructionX = -std::numeric_limits<double>::infinity();
    QVector<QPointF> labelCenters;
    QVector<QRectF> labelRects;
    QFont swrLabelFont = QApplication::font();
    swrLabelFont.setPixelSize(geometry.typography.swrNumberPixels);
    swrLabelFont.setBold(true);
    const QFontMetricsF swrLabelMetrics(swrLabelFont);

    for (int guideIndex = 0; guideIndex < geometry.swrGuides.size(); ++guideIndex) {
        const CrossNeedleMeterGeometry::SwrGuide &guide = geometry.swrGuides[guideIndex];
        guideOrderCorrect = guideOrderCorrect && guide.label == expectedGuideOrder[guideIndex];
        everyLabelVisible = everyLabelVisible && !guide.displayLabel.isEmpty();

        const QPainterPath path = geometry.swrGuidePath(guide);
        sampledPaths = sampledPaths &&
                       path.elementCount() == geometry.swrStyle.curveSamples + 1;
        if (path.isEmpty()) {
            mechanicallyCalibrated = false;
            continue;
        }
        // Angled-rest model: at zero power both needles park on their printed
        // zeros, so every contour begins at the SAME hidden crossing just below
        // the mask (the physical rest crossing the whole family fans from).
        const QPointF first = path.elementAt(0);
        if (guideIndex == 0) {
            convergencePoint = first;
        } else {
            maximumConvergenceSpread =
                std::max(maximumConvergenceSpread,
                         std::hypot(first.x() - convergencePoint.x(),
                                    first.y() - convergencePoint.y()));
        }

        // First visible segment above the mask: its angle from the horizontal
        // baseline characterizes how shallow the low-SWR lines emerge. Also
        // count visible samples so 1.1/1.2 are confirmed to reach the face.
        QPointF firstVisible;
        bool haveFirstVisible = false;
        for (int element = 0; element < path.elementCount(); ++element) {
            const QPointF point = path.elementAt(element);
            if (point.y() < maskBoundaryYAtX(geometry, point.x())) {
                ++visibleSampleCount[guideIndex];
                if (!haveFirstVisible) {
                    firstVisible = point;
                    haveFirstVisible = true;
                }
            }
        }
        if (haveFirstVisible) {
            const QPointF top = path.currentPosition();
            const double dx = std::abs(top.x() - firstVisible.x());
            const double dy = std::abs(top.y() - firstVisible.y());
            visibleLowerAngleDeg[guideIndex] =
                std::atan2(dy, std::max(dx, 1e-9)) * 180.0 / M_PI;
        }

        const double targetRatio = targetPowerRatio(guide);
        // The contour is an exact constant-ratio locus only within the readable
        // range; past full scale it is extended as face art to the common
        // termination boundary (see docs D1). Verify the ratio only where both
        // movements read strictly inside their calibrated maxima.
        const double forwardReadMax = geometry.forwardScale.values.last() - 1e-3;
        const double reflectedReadMax = geometry.reflectedScale.values.last() - 1e-3;
        const auto readable = [&](const QPointF &p) {
            return p.x() > 1e-6 && p.x() < forwardReadMax && p.y() < reflectedReadMax;
        };
        QVector<double> visibleCurvatures;
        for (int element = 1; element < path.elementCount(); ++element) {
            const QPointF point = path.elementAt(element);
            const QPointF powers = geometry.powerReadingsAtIntersection(point);
            if (readable(powers)) {
                const double ratio = powers.y() / powers.x();
                const double relativeError = std::abs(ratio - targetRatio) / targetRatio;
                maximumRatioError = std::max(maximumRatioError, relativeError);
                mechanicallyCalibrated = mechanicallyCalibrated && relativeError <= 1e-6;
            }

            const QPointF previous = path.elementAt(element - 1);
            const QPointF midpoint = (previous + point) * 0.5;
            const bool midpointVisible =
                midpoint.y() < maskBoundaryYAtX(geometry, midpoint.x());
            const QPointF midpointPowers = geometry.powerReadingsAtIntersection(midpoint);
            const QPointF previousPowers = geometry.powerReadingsAtIntersection(previous);
            // Only verify the exact-locus approximation on segments wholly
            // inside the readable range; the extended art tip is exempt.
            if (midpointVisible && readable(midpointPowers) && readable(powers) &&
                readable(previousPowers)) {
                const double midpointRatio = midpointPowers.y() / midpointPowers.x();
                maximumSegmentRatioError =
                    std::max(maximumSegmentRatioError,
                             std::abs(midpointRatio - targetRatio) / targetRatio);
                const double previousVoltage =
                    std::sqrt(previousPowers.x() / geometry.forwardScale.values.last());
                const double currentVoltage =
                    std::sqrt(powers.x() / geometry.forwardScale.values.last());
                const double middleVoltage = (previousVoltage + currentVoltage) * 0.5;
                const double exactForward =
                    geometry.forwardScale.values.last() * middleVoltage * middleVoltage;
                const QPointF exactMidpoint =
                    geometry.needleIntersection(exactForward, exactForward * targetRatio, 1.0);
                maximumPathApproximationError =
                    std::max(maximumPathApproximationError,
                             std::hypot(exactMidpoint.x() - midpoint.x(),
                                        exactMidpoint.y() - midpoint.y()));
            }

            if (midpointVisible && element >= 2) {
                const QPointF before = path.elementAt(element - 2);
                const QPointF firstVector = previous - before;
                const QPointF secondVector = point - previous;
                const double firstLength = std::hypot(firstVector.x(), firstVector.y());
                const double secondLength = std::hypot(secondVector.x(), secondVector.y());
                if (firstLength > 1e-9 && secondLength > 1e-9) {
                    const double cosine = std::clamp(
                        QPointF::dotProduct(firstVector, secondVector) /
                            (firstLength * secondLength),
                        -1.0, 1.0);
                    maximumTurnRadians =
                        std::max(maximumTurnRadians, std::acos(cosine));
                    const double signedCross = firstVector.x() * secondVector.y() -
                                               firstVector.y() * secondVector.x();
                    const double signedTurn = std::atan2(
                        signedCross, QPointF::dotProduct(firstVector, secondVector));
                    visibleCurvatures.append(signedTurn / ((firstLength + secondLength) * 0.5));
                }
            }
            maximumCurveBow =
                std::max(maximumCurveBow,
                         distanceToSegment(point, first, path.currentPosition()));
        }

        QVector<double> smoothedCurvatures;
        smoothedCurvatures.reserve(visibleCurvatures.size());
        for (int index = 0; index < visibleCurvatures.size(); ++index) {
            double sum = 0.0;
            int count = 0;
            for (int offset = -2; offset <= 2; ++offset) {
                const int sample = std::clamp(index + offset, 0,
                                              static_cast<int>(visibleCurvatures.size()) - 1);
                sum += visibleCurvatures[sample];
                ++count;
            }
            smoothedCurvatures.append(sum / count);
        }
        double maximumGuideCurvature = 0.0;
        for (double curvature : smoothedCurvatures) {
            maximumGuideCurvature = std::max(maximumGuideCurvature, std::abs(curvature));
        }
        const double curvatureThreshold = maximumGuideCurvature * 0.025;
        int previousCurvatureSign = 0;
        int guideCurvatureReversals = 0;
        for (int index = 0; index < smoothedCurvatures.size(); ++index) {
            const double curvature = smoothedCurvatures[index];
            if (index > 0) {
                maximumCurvatureStep =
                    std::max(maximumCurvatureStep,
                             std::abs(curvature - smoothedCurvatures[index - 1]));
            }
            if (std::abs(curvature) <= curvatureThreshold) {
                continue;
            }
            const int sign = curvature > 0.0 ? 1 : -1;
            if (previousCurvatureSign != 0 && sign != previousCurvatureSign) {
                ++guideCurvatureReversals;
            }
            previousCurvatureSign = sign;
        }
        totalCurvatureReversals += guideCurvatureReversals;
        maximumGuideCurvatureReversals =
            std::max(maximumGuideCurvatureReversals, guideCurvatureReversals);

        // Design 19: EVERY contour terminates on one common boundary a fixed
        // graph_clearance short of whichever power arc is nearer. Measure the
        // endpoint's gap to the nearer arc directly (geometric distance, which
        // is not fooled by the past-full-scale power clamp) and require all 12
        // to sit at that clearance. This also guards swrGuidePath's fallback:
        // if a contour ever failed to reach the envelope it would terminate
        // elsewhere and this deviation would flag it.
        const QPointF endpoint = geometry.swrGuideUpperEndpoint(guide);
        const double forwardGap = geometry.forwardScale.radius -
                                  std::hypot(endpoint.x() - geometry.forwardScale.center.x(),
                                             endpoint.y() - geometry.forwardScale.center.y());
        const double reflectedGap = geometry.reflectedScale.radius -
                                    std::hypot(endpoint.x() - geometry.reflectedScale.center.x(),
                                               endpoint.y() - geometry.reflectedScale.center.y());
        const double graphGap = std::min(forwardGap, reflectedGap);
        maximumEnvelopeGapError =
            std::max(maximumEnvelopeGapError,
                     std::abs(graphGap - geometry.swrStyle.graphClearance));

        const QPointF constructionPoint = pointOnPathAtY(path, 900.0);
        orderedAboveMask = orderedAboveMask && constructionPoint.x() > previousConstructionX;
        previousConstructionX = constructionPoint.x();

        const QPointF labelCenter =
            geometry.swrGuideLabelCenter(guide, swrLabelFont);
        labelCenters.append(labelCenter);
        const QString display = guide.displayLabel == QStringLiteral("infinity")
                                    ? QString::fromUtf8("\xe2\x88\x9e")
                                    : guide.displayLabel;
        QRectF labelRect =
            swrLabelMetrics.boundingRect(display).adjusted(-3.0, -2.0, 3.0, 2.0);
        labelRect.moveCenter(labelCenter);
        labelRects.append(labelRect);
        const double ownDistance = distanceToPathOrUpperContinuation(labelCenter, path);
        double nearestOtherDistance = std::numeric_limits<double>::infinity();
        QString nearestLabel = guide.label;
        for (int candidateIndex = 0; candidateIndex < geometry.swrGuides.size();
             ++candidateIndex) {
            if (candidateIndex == guideIndex) {
                continue;
            }
            const double candidateDistance = distanceToPathOrUpperContinuation(
                labelCenter, geometry.swrGuidePath(geometry.swrGuides[candidateIndex]));
            if (candidateDistance < nearestOtherDistance) {
                nearestOtherDistance = candidateDistance;
                if (candidateDistance < ownDistance) {
                    nearestLabel = geometry.swrGuides[candidateIndex].label;
                }
            }
        }
        labelsNearestOwnGuide = labelsNearestOwnGuide && nearestLabel == guide.label;
        if (nearestLabel != guide.label) {
            misassociatedLabels.append(guide.label + QStringLiteral("/") + nearestLabel);
        }
        minimumOwnGuideMargin =
            std::min(minimumOwnGuideMargin, nearestOtherDistance - ownDistance);
    }
    bool labelBoxesSeparated = true;
    QStringList overlappingLabelBoxes;
    for (int first = 0; first < labelCenters.size(); ++first) {
        for (int second = first + 1; second < labelCenters.size(); ++second) {
            minimumLabelSpacing =
                std::min(minimumLabelSpacing,
                         std::hypot(labelCenters[first].x() - labelCenters[second].x(),
                                    labelCenters[first].y() - labelCenters[second].y()));
            if (labelRects[first].intersects(labelRects[second])) {
                labelBoxesSeparated = false;
                overlappingLabelBoxes.append(
                    geometry.swrGuides[first].label + QLatin1Char('/') +
                    geometry.swrGuides[second].label);
            }
        }
    }

    bool labelBoxesClearOtherGuides = true;
    QStringList labelsCrossingOtherGuides;
    bool labelBoxesClearMask = true;
    QStringList labelsCrossingMask;
    for (int labelIndex = 0; labelIndex < labelRects.size(); ++labelIndex) {
        const QRectF &labelRect = labelRects[labelIndex];
        const bool labelClearsMask =
            labelRect.bottom() + 3.0 < maskBoundaryYAtX(geometry, labelRect.left()) &&
            labelRect.bottom() + 3.0 < maskBoundaryYAtX(geometry, labelRect.center().x()) &&
            labelRect.bottom() + 3.0 < maskBoundaryYAtX(geometry, labelRect.right());
        labelBoxesClearMask = labelBoxesClearMask && labelClearsMask;
        if (!labelClearsMask) {
            labelsCrossingMask.append(geometry.swrGuides[labelIndex].label);
        }
        for (int guideIndex = 0; guideIndex < geometry.swrGuides.size(); ++guideIndex) {
            if (labelIndex == guideIndex) {
                continue;
            }
            if (geometry.swrGuidePath(geometry.swrGuides[guideIndex])
                    .intersects(labelRects[labelIndex])) {
                labelBoxesClearOtherGuides = false;
                labelsCrossingOtherGuides.append(
                    geometry.swrGuides[labelIndex].label + QStringLiteral(" box/") +
                    geometry.swrGuides[guideIndex].label + QStringLiteral(" guide"));
            }
        }
    }

    QFont scaleFont = QApplication::font();
    scaleFont.setPixelSize(geometry.typography.scaleNumberPixels);
    scaleFont.setWeight(QFont::Medium);
    const QFontMetricsF scaleMetrics(scaleFont);
    bool swrLabelsClearReflectedNumbers = true;
    for (int index = 0; index < geometry.reflectedScale.labels.size(); ++index) {
        const QString &display = geometry.reflectedScale.labels[index];
        if (display.isEmpty()) {
            continue;
        }
        const double angle =
            CrossNeedleMeterGeometry::printedAngleForIndex(geometry.reflectedScale, index);
        const QPointF radial(std::cos(angle), std::sin(angle));
        const QPointF center = pointOnScale(geometry.reflectedScale, angle) +
                               radial * geometry.reflectedScale.labelOffset;
        QRectF reflectedRect = scaleMetrics.boundingRect(display);
        reflectedRect.moveCenter(center);
        for (const QRectF &swrRect : labelRects) {
            swrLabelsClearReflectedNumbers =
                swrLabelsClearReflectedNumbers && !swrRect.intersects(reflectedRect);
        }
    }

    report("SWR guide order and every printed label are retained",
           guideOrderCorrect && everyLabelVisible);
    report("all contours share one convergence concealed below the lower mask",
           contoursShareConvergence && maximumConvergenceSpread <= 1e-6 &&
               convergencePoint.y() >= geometry.mask.bottomY,
           "spread_px=" + std::to_string(maximumConvergenceSpread) + " convergence=(" +
               std::to_string(convergencePoint.x()) + "," +
               std::to_string(convergencePoint.y()) + ")");
    // Guide order: infinity, 8, 4, 3, 2.5, 2, 1.7, 1.5, 1.4, 1.3, 1.2, 1.1.
    report("low-SWR contours (1.1, 1.2) reach the visible face",
           visibleSampleCount[10] >= 5 && visibleSampleCount[11] >= 5,
           "visible_samples_1.2=" + std::to_string(visibleSampleCount[10]) +
               " visible_samples_1.1=" + std::to_string(visibleSampleCount[11]));
    bool lowSwrShallowSteepening =
        visibleLowerAngleDeg[11] > 0.0 && visibleLowerAngleDeg[11] < 35.0 &&
        visibleLowerAngleDeg[10] < 45.0;
    for (int i = 11; i > 7; --i) {  // 1.1 < 1.2 < 1.3 < 1.4 < 1.5
        lowSwrShallowSteepening = lowSwrShallowSteepening &&
                                  visibleLowerAngleDeg[i] > 0.0 &&
                                  visibleLowerAngleDeg[i - 1] > visibleLowerAngleDeg[i];
    }
    report("low-SWR lines emerge shallow and steepen toward higher SWR",
           lowSwrShallowSteepening,
           "angle_1.1=" + std::to_string(visibleLowerAngleDeg[11]) +
               " angle_1.2=" + std::to_string(visibleLowerAngleDeg[10]) +
               " angle_1.5=" + std::to_string(visibleLowerAngleDeg[7]));
    report("every sampled contour point preserves its printed power ratio",
           sampledPaths && mechanicallyCalibrated && maximumRatioError <= 1e-6,
           "max_relative_error=" + std::to_string(maximumRatioError));
    report("drawn line segments preserve ratio between exact samples",
           maximumSegmentRatioError <= 0.001,
           "max_relative_error=" + std::to_string(maximumSegmentRatioError));
    report("sampled path stays within the exact constant-ratio locus",
           maximumPathApproximationError <= 0.03,
           "max_error_px=" + std::to_string(maximumPathApproximationError));
    report("mechanical contours are smooth rather than traced squiggles",
           maximumTurnRadians <= 0.025 && maximumCurveBow >= 1.0,
           "max_turn_rad=" + std::to_string(maximumTurnRadians) +
               " max_bow_px=" + std::to_string(maximumCurveBow));
    report("visible contour curvature has no tick-by-tick oscillation",
           maximumGuideCurvatureReversals <= 1,
           "total_reversals=" + std::to_string(totalCurvatureReversals) +
               " max_per_guide=" + std::to_string(maximumGuideCurvatureReversals) +
               " max_curvature_step=" + std::to_string(maximumCurvatureStep));
    report("every contour terminates on the common graph-clearance envelope",
           maximumEnvelopeGapError <= 1.0,
           "max_envelope_gap_error_px=" + std::to_string(maximumEnvelopeGapError));
    report("SWR contours remain ordered above the lower mask", orderedAboveMask);
    report("every SWR number is associated with its own contour",
           labelsNearestOwnGuide && minimumOwnGuideMargin >= 1.0,
           "minimum_margin_px=" + std::to_string(minimumOwnGuideMargin) +
               " mismatches=" + misassociatedLabels.join(QStringLiteral(", ")).toStdString());
    report("SWR number anchors retain readable separation",
           minimumLabelSpacing >= 38.0,
           "minimum_spacing_px=" + std::to_string(minimumLabelSpacing));
    report("SWR number boxes do not overlap one another", labelBoxesSeparated,
           overlappingLabelBoxes.join(QStringLiteral(", ")).toStdString());
    report("SWR number backgrounds cannot erase a neighboring contour",
           labelBoxesClearOtherGuides,
           labelsCrossingOtherGuides.join(QStringLiteral(", ")).toStdString());
    report("SWR number boxes remain above the lower mask", labelBoxesClearMask,
           labelsCrossingMask.join(QStringLiteral(", ")).toStdString());
    report("SWR numbers remain clear of Reflected-scale numbers",
           swrLabelsClearReflectedNumbers);
    report("SWR contour ink survives applet-size downsampling",
           geometry.swrStyle.guideWidth >= 3.0);

    // #4274 regression guard, reformulated (#4559). The design promises that
    // the rendered font PARTICIPATES in placement: the font sizes the label
    // box, the box decides collisions, and a collision forces a reposition.
    // It does NOT promise that a particular font tweak moves a label — on
    // this face every 175%-stretched box still cleared at its base anchor,
    // so the old fixed-stretch "something must move" assertion tested a
    // coincidence of clearance, not the contract, and failed on a healthy
    // build. Stretch is also the wrong lever for a portable assertion: how
    // far a given stretch widens the box — or whether the host's fallback
    // font honors it at all — is a property of the runner's font stack, not
    // of Qt, so no fixed stretch discriminates the defect everywhere. Grow
    // the SIZE instead (honored by every engine) until a collision must
    // occur. The #4274 bug (placement cache not keyed by the font) can never
    // move a label at ANY size, so this still discriminates the original
    // regression — while a healthy build must eventually reposition, and
    // must stay collision-free when it does.
    double firstMovingScale = 0.0;
    double largestPlaceableScale = 0.0;
    bool movingLayoutSeparated = true;
    bool movingLayoutClearsMask = true;
    bool baselineWideSeparated = true;
    bool baselineWideClearsMask = true;
    bool baselineWideMeasured = false;
    for (double scale : {1.5, 2.0, 3.0, 4.0}) {
        QFont wideSwrLabelFont = swrLabelFont;
        if (wideSwrLabelFont.pixelSize() > 0) {
            wideSwrLabelFont.setPixelSize(
                int(std::lround(wideSwrLabelFont.pixelSize() * scale)));
        } else {
            wideSwrLabelFont.setPointSizeF(wideSwrLabelFont.pointSizeF() * scale);
        }
        const QFontMetricsF wideSwrLabelMetrics(wideSwrLabelFont);
        bool moved = false;
        bool usable = true;
        bool separated = true;
        bool clearsMask = true;
        QVector<QRectF> rects;
        for (int index = 0; index < geometry.swrGuides.size(); ++index) {
            const CrossNeedleMeterGeometry::SwrGuide &guide = geometry.swrGuides[index];
            const QPointF center =
                geometry.swrGuideLabelCenter(guide, wideSwrLabelFont);
            if (std::isnan(center.x()) || std::isnan(center.y())) {
                usable = false;   // no collision-free layout at this width
                break;
            }
            moved = moved ||
                    std::hypot(center.x() - labelCenters[index].x(),
                               center.y() - labelCenters[index].y()) > 0.01;
            const QString display = guide.displayLabel == QStringLiteral("infinity")
                                        ? QString::fromUtf8("\xe2\x88\x9e")
                                        : guide.displayLabel;
            QRectF box = wideSwrLabelMetrics.boundingRect(display)
                             .adjusted(-3.0, -2.0, 3.0, 2.0);
            box.moveCenter(center);
            clearsMask =
                clearsMask &&
                box.bottom() + 3.0 < maskBoundaryYAtX(geometry, box.left()) &&
                box.bottom() + 3.0 < maskBoundaryYAtX(geometry, box.center().x()) &&
                box.bottom() + 3.0 < maskBoundaryYAtX(geometry, box.right());
            rects.append(box);
        }
        for (int first = 0; first < rects.size(); ++first) {
            for (int second = first + 1; second < rects.size(); ++second) {
                separated = separated && !rects[first].intersects(rects[second]);
            }
        }
        if (usable) {
            largestPlaceableScale = scale;
            if (!baselineWideMeasured) {
                // The original companion promise, unchanged in spirit: at a
                // merely-larger font the layout is still collision-free and
                // above the mask. Taken from the first PLACEABLE rung rather
                // than from 1.5x specifically, so a face whose 1.5x ring does
                // not fit still measures this instead of passing vacuously.
                // When that rung is also the one that moves — which is what
                // happens everywhere measured so far (first_moving_scale=1.5)
                // — this is the same layout the moving assertion checks, not
                // an independent second sample; the unscaled ring is pinned
                // by the 1x assertions above.
                baselineWideMeasured = true;
                baselineWideSeparated = separated;
                baselineWideClearsMask = clearsMask;
            }
        }
        if (usable && moved) {
            firstMovingScale = scale;
            // The reposition exists to preserve exactly these properties.
            movingLayoutSeparated = separated;
            movingLayoutClearsMask = clearsMask;
            break;
        }
    }
    // largest_placeable_scale separates the two ways this can go red: a
    // placement that never consulted the font (every rung placeable, none
    // moved) from a face that simply cannot host an enlarged ring at all
    // (nothing placeable) — which would otherwise be misreported as the
    // former.
    report("SWR label placement consults the rendered font once sizes collide",
           firstMovingScale > 0.0,
           "first_moving_scale=" + std::to_string(firstMovingScale) +
               " largest_placeable_scale=" +
               std::to_string(largestPlaceableScale) +
               (largestPlaceableScale > 0.0
                    ? " (0 moving = placement never consulted the font)"
                    : " (nothing placeable above 1x — the ladder never "
                      "exercised the contract)"));
    report("wider rendered-font SWR labels remain collision-free",
           baselineWideMeasured && baselineWideSeparated &&
               baselineWideClearsMask && movingLayoutSeparated &&
               movingLayoutClearsMask,
           "baseline_measured=" + std::to_string(baselineWideMeasured) +
               " baseline_sep=" + std::to_string(baselineWideSeparated) +
               " baseline_mask=" + std::to_string(baselineWideClearsMask) +
               " moving_sep=" + std::to_string(movingLayoutSeparated) +
               " moving_mask=" + std::to_string(movingLayoutClearsMask));

    bool maskSymmetric = true;
    for (int i = 0; i < geometry.mask.boundary.size(); ++i) {
        const QPointF left = geometry.mask.boundary[i];
        const QPointF right = geometry.mask.boundary[geometry.mask.boundary.size() - 1 - i];
        maskSymmetric = maskSymmetric && near(left.x() + right.x(), geometry.canvasWidth, 0.01) &&
                        near(left.y(), right.y(), 0.01);
    }
    report("lower opaque mask is bilaterally symmetric", maskSymmetric);
}

void testMeterMathAndActiveProof() {
    const CrossNeedleMeterGeometry geometry = CrossNeedleMeterGeometry::loadResource();
    const double reflected = CrossNeedleMeterGeometry::reflectedPowerWatts(100.0, 1.5);
    report("100 W at SWR 1.5 derives 4 W reflected", near(reflected, 4.0, 1e-9));
    report("4 W reflected from 100 W reconstructs SWR 1.5",
           near(CrossNeedleMeterGeometry::swrFromPowers(100.0, 4.0), 1.5, 1e-9));
    report("zero forward power reports neutral SWR",
           CrossNeedleMeterGeometry::swrFromPowers(0.0, 0.0) == 1.0);
    report("full reflection reports infinite SWR",
           std::isinf(CrossNeedleMeterGeometry::swrFromPowers(100.0, 100.0)));


    const QPointF documentedIntersection = geometry.needleIntersection(10.0, 0.4, 1.0);
    const QPointF multipliedIntersection = geometry.needleIntersection(100.0, 4.0, 10.0);
    const double documentedRangeError =
        std::hypot(documentedIntersection.x() - multipliedIntersection.x(),
                   documentedIntersection.y() - multipliedIntersection.y());
    double documentedGuideDistance = 0.0;
    const QString documentedGuide =
        geometry.nearestGuideLabel(documentedIntersection, &documentedGuideDistance);
    report("10 W / 0.4 W and 100 W / 4 W produce the same needle intersection",
           documentedRangeError <= 1e-6,
           "error_px=" + std::to_string(documentedRangeError));
    report("documented 10 W / 0.4 W calibration lands on SWR 1.5",
           documentedGuide == QStringLiteral("1.5") && documentedGuideDistance <= 0.1,
           "guide=" + documentedGuide.toStdString() +
               " error_px=" + std::to_string(documentedGuideDistance));

    const QPointF intersection = geometry.needleIntersection(
        geometry.validation.activeForwardWatts, geometry.validation.activeReflectedWatts,
        geometry.validation.rangeMultiplier);
    const double intersectionError =
        std::hypot(intersection.x() - geometry.validation.intersection.x(),
                   intersection.y() - geometry.validation.intersection.y());
    report("active needle intersection matches approved proof", intersectionError < 0.01,
           "actual=(" + std::to_string(intersection.x()) + "," +
               std::to_string(intersection.y()) + ") error_px=" +
               std::to_string(intersectionError));

    double guideDistance = 0.0;
    const QString nearestGuide = geometry.nearestGuideLabel(intersection, &guideDistance);
    report("active intersection lands on printed 1.5 guide",
           nearestGuide == geometry.validation.guide &&
               guideDistance <= geometry.validation.maximumGuideError,
           "guide=" + nearestGuide.toStdString() + " error_px=" + std::to_string(guideDistance));
    report("active proof lies on the generated constant-ratio contour",
           guideDistance <= 0.1,
           "error_px=" + std::to_string(guideDistance));

    bool everyGuideSelectsItself = true;
    bool everyGuideReconstructsSWR = true;
    bool rangeInvariant = true;
    double maximumGuideDistance = 0.0;
    double maximumSWRerror = 0.0;
    double maximumRangeError = 0.0;
    constexpr double kFractions[] = {0.45, 0.70, 0.90};
    for (const CrossNeedleMeterGeometry::SwrGuide &guide : geometry.swrGuides) {
        const double ratio = targetPowerRatio(guide);
        // Sample within the READABLE range (both movements <= full scale) AND
        // within the drawn contour (crossing still inside the termination
        // envelope) — a contour may hit the envelope before full scale.
        const double readableForward =
            std::min(geometry.forwardScale.values.last(),
                     geometry.reflectedScale.values.last() / ratio);
        const double clearance = geometry.swrStyle.graphClearance;
        const auto insideEnvelope = [&](double f) {
            const QPointF p = geometry.needleIntersection(f, f * ratio, 1.0);
            return std::hypot(p.x() - geometry.forwardScale.center.x(),
                              p.y() - geometry.forwardScale.center.y()) <
                       geometry.forwardScale.radius - clearance &&
                   std::hypot(p.x() - geometry.reflectedScale.center.x(),
                              p.y() - geometry.reflectedScale.center.y()) <
                       geometry.reflectedScale.radius - clearance;
        };
        double contourForward = readableForward;
        if (!insideEnvelope(readableForward)) {
            double lower = 0.0;
            double upper = readableForward;
            for (int k = 0; k < 48; ++k) {
                const double middle = (lower + upper) * 0.5;
                if (insideEnvelope(middle)) {
                    lower = middle;
                } else {
                    upper = middle;
                }
            }
            contourForward = lower;
        }
        for (const double fraction : kFractions) {
            const double forwardPower = contourForward * fraction;
            const double reflectedPower = forwardPower * ratio;
            const QPointF point =
                geometry.needleIntersection(forwardPower, reflectedPower, 1.0);
            double distance = 0.0;
            const QString selectedGuide = geometry.nearestGuideLabel(point, &distance);
            everyGuideSelectsItself = everyGuideSelectsItself &&
                                      selectedGuide == guide.label && distance <= 0.1;
            maximumGuideDistance = std::max(maximumGuideDistance, distance);

            const double reconstructed =
                CrossNeedleMeterGeometry::swrFromPowers(forwardPower, reflectedPower);
            if (std::isinf(guide.swr)) {
                everyGuideReconstructsSWR = everyGuideReconstructsSWR &&
                                            std::isinf(reconstructed);
            } else {
                const double error = std::abs(reconstructed - guide.swr);
                maximumSWRerror = std::max(maximumSWRerror, error);
                everyGuideReconstructsSWR = everyGuideReconstructsSWR && error <= 1e-9;
            }

            for (const double multiplier : geometry.rangeMultipliers) {
                const QPointF multiplied = geometry.needleIntersection(
                    forwardPower * multiplier, reflectedPower * multiplier, multiplier);
                const double error =
                    std::hypot(multiplied.x() - point.x(), multiplied.y() - point.y());
                maximumRangeError = std::max(maximumRangeError, error);
                rangeInvariant = rangeInvariant && error <= 1e-6;
            }
        }
    }
    report("every printed SWR guide selects itself at multiple powers",
           everyGuideSelectsItself,
           "maximum_distance_px=" + std::to_string(maximumGuideDistance));
    report("every printed guide reconstructs its declared SWR",
           everyGuideReconstructsSWR,
           "maximum_swr_error=" + std::to_string(maximumSWRerror));
    report("SWR contours are invariant across every range on the ladder",
           rangeInvariant,
           "maximum_position_error_px=" + std::to_string(maximumRangeError));
}

void testWidgetStateAndRender() {
    CrossNeedleMeterWidget meter;
    meter.resize(600, 400);
    report("widget preserves approved 3:2 aspect hint", meter.heightForWidth(600) == 400);
    report("cross-needle face defaults to dark-room uplight lighting",
           meter.faceTheme() == CrossNeedleMeterWidget::FaceTheme::DarkRoomUplight &&
               meter.faceThemeId() == QStringLiteral("dark-room-uplight"));
    meter.setFaceTheme(CrossNeedleMeterWidget::FaceTheme::ClassicWarm);
    report("RX starts with both movements parked",
           !meter.isTransmitting() && meter.forwardWatts() == 0.0 &&
               meter.reflectedWatts() == 0.0 && meter.swr() == 1.0);
    report("Range legend is visible by default", meter.rangeLegendVisible());
    const QImage rangeVisible = renderWidget(meter);
    const double multiplierBeforeHide = meter.rangeMultiplier();
    const double forwardAngleBeforeHide = meter.geometry().forwardAngle(0.0, 1.0);
    const double reflectedAngleBeforeHide = meter.geometry().reflectedAngle(0.0, 1.0);
    meter.setRangeLegendVisible(false);
    const QImage rangeHidden = renderWidget(meter);
    const QRect rangeLegendRegion(480, 16, 90, 70);
    const QRect unaffectedControlRegion(20, 180, 90, 100);
    report("Show Range hides the printed legend",
           !meter.rangeLegendVisible() &&
               differingPixels(rangeVisible, rangeHidden, rangeLegendRegion) > 100);
    report("hiding Range does not change unrelated face ink",
           differingPixels(rangeVisible, rangeHidden, unaffectedControlRegion) == 0);
    report("hiding Range does not change scale calibration",
           near(meter.rangeMultiplier(), multiplierBeforeHide, 1e-12) &&
               near(meter.geometry().forwardAngle(0.0, 1.0),
                    forwardAngleBeforeHide, 1e-12) &&
               near(meter.geometry().reflectedAngle(0.0, 1.0),
                    reflectedAngleBeforeHide, 1e-12));
    meter.setRangeLegendVisible(true);
    const QImage rangeRestored = renderWidget(meter);
    report("re-enabling Range restores the deterministic face exactly",
           differingPixels(rangeVisible, rangeRestored) == 0);
    const QImage swrInkBaseline = renderWidget(meter);

    meter.setPowerScale(100, false);
    meter.setTransmitting(true);
    meter.setTxMeters(100.0f, 1.5f);
    report("widget retains calculated reflected-power fallback",
           meter.isTransmitting() && near(meter.forwardWatts(), 100.0, 1e-6) &&
               near(meter.reflectedWatts(), 4.0, 1e-6) && near(meter.swr(), 1.5, 1e-6) &&
               !meter.reflectedPowerMeasured() && meter.rangeMultiplier() == 10.0);

    meter.setTxPowers(100.0f, 4.0f);
    report("widget consumes independent forward and reflected power",
           near(meter.forwardWatts(), 100.0, 1e-6) && near(meter.reflectedWatts(), 4.0, 1e-6) &&
               near(meter.swr(), 1.5, 1e-6) && meter.reflectedPowerMeasured());

    const QImage animationStart = renderWidget(meter);
    processEventsFor(120);
    const QImage animationSettled = renderWidget(meter);
    const int animationPixels = differingPixels(animationStart, animationSettled);
    report("live smoother timer visibly moves both needle rendering", animationPixels > 250,
           "changed_pixels=" + std::to_string(animationPixels));

    processEventsFor(1800);
    const QImage needleMaterialProof = renderWidget(meter);
    const CrossNeedleMeterGeometry &needleGeometry = meter.geometry();
    const QPointF forwardTip = needleGeometry.forwardTip(100.0, 10.0);
    const QPointF reflectedTip = needleGeometry.reflectedTip(4.0, 10.0);
    const QPointF parkedForwardTip = needleGeometry.forwardTip(0.0, 10.0);
    const QPointF parkedReflectedTip = needleGeometry.reflectedTip(0.0, 10.0);
    const CrossNeedleMeterGeometry::NeedleStyle &needleStyle = needleGeometry.needleStyle;
    const double designScale = static_cast<double>(needleMaterialProof.width()) /
                               needleGeometry.canvasWidth;
    int shadowCrossingPixels = 0;
    int shadowCrossingPixelsChanged = 0;
    int unaffectedSwrPixels = 0;
    int unaffectedSwrPixelsChanged = 0;
    const auto movementDistance = [](const QPointF &point, const QPointF &pivot,
                                     const QPointF &tip, const QPointF &offset) {
        return distanceToSegment(point, pivot + offset, tip + offset);
    };
    const auto nearNeedleBody = [&movementDistance, &needleGeometry, &needleStyle](
                                    const QPointF &point, const QPointF &forward,
                                    const QPointF &reflected) {
        const double clearance = needleStyle.lineWidth / 2.0 +
                                 needleGeometry.swrStyle.guideWidth / 2.0 + 1.0;
        return movementDistance(point, needleGeometry.forwardScale.center, forward, {}) <=
                   clearance ||
               movementDistance(point, needleGeometry.reflectedScale.center, reflected, {}) <=
                   clearance;
    };
    const auto nearNeedleShadow = [&movementDistance, &needleGeometry, &needleStyle](
                                      const QPointF &point, const QPointF &forward,
                                      const QPointF &reflected) {
        const double guideRadius = needleGeometry.swrStyle.guideWidth / 2.0;
        const double contactRadius = needleStyle.shadowWidth / 2.0 + guideRadius;
        const double softRadius = needleStyle.softShadowWidth / 2.0 + guideRadius;
        return movementDistance(point, needleGeometry.forwardScale.center, forward,
                                needleStyle.shadowOffset) <= contactRadius ||
               movementDistance(point, needleGeometry.reflectedScale.center, reflected,
                                needleStyle.shadowOffset) <= contactRadius ||
               movementDistance(point, needleGeometry.forwardScale.center, forward,
                                needleStyle.softShadowOffset) <= softRadius ||
               movementDistance(point, needleGeometry.reflectedScale.center, reflected,
                                needleStyle.softShadowOffset) <= softRadius;
    };
    for (const CrossNeedleMeterGeometry::SwrGuide &guide : needleGeometry.swrGuides) {
        const QPainterPath path = needleGeometry.swrGuidePath(guide);
        constexpr int kGuideSamples = 240;
        for (int i = 0; i <= kGuideSamples; ++i) {
            const QPointF designPoint =
                path.pointAtPercent(static_cast<double>(i) / kGuideSamples);
            if (designPoint.y() >= 850.0) {
                continue;
            }
            const QPoint pixel = (designPoint * designScale).toPoint();
            if (!needleMaterialProof.rect().contains(pixel)) {
                continue;
            }
            const bool changed =
                needleMaterialProof.pixel(pixel) != swrInkBaseline.pixel(pixel);
            const bool activeBody = nearNeedleBody(designPoint, forwardTip, reflectedTip);
            const bool activeShadow = nearNeedleShadow(designPoint, forwardTip, reflectedTip);
            const bool parkedBody =
                nearNeedleBody(designPoint, parkedForwardTip, parkedReflectedTip);
            const bool parkedShadow =
                nearNeedleShadow(designPoint, parkedForwardTip, parkedReflectedTip);
            if (activeShadow && !activeBody && !parkedBody && !parkedShadow) {
                ++shadowCrossingPixels;
                if (changed) {
                    ++shadowCrossingPixelsChanged;
                }
            } else if (!activeBody && !activeShadow && !parkedBody && !parkedShadow) {
                ++unaffectedSwrPixels;
                if (changed) {
                    ++unaffectedSwrPixelsChanged;
                }
            }
        }
    }
    report("needle cast shadows remain continuous across printed SWR guides",
           shadowCrossingPixels > 10 &&
               shadowCrossingPixelsChanged * 2 >= shadowCrossingPixels,
           "crossings=" + std::to_string(shadowCrossingPixels) +
               " changed=" + std::to_string(shadowCrossingPixelsChanged));
    report("needle depth leaves distant SWR guide printing stable",
           unaffectedSwrPixels > 1000 &&
               unaffectedSwrPixelsChanged * 100 < unaffectedSwrPixels,
           "compared=" + std::to_string(unaffectedSwrPixels) +
               " changed=" + std::to_string(unaffectedSwrPixelsChanged));

    QAccessibleInterface *accessible = QAccessible::queryAccessibleInterface(&meter);
    report("custom-painted meter exposes an accessible Indicator role",
           accessible && accessible->role() == QAccessible::Indicator);
    const QString accessibleValue = accessible ? accessible->text(QAccessible::Value) : QString();
    report("accessible value describes both movements and SWR",
           accessibleValue.contains(QStringLiteral("forward 100.0 watts")) &&
               accessibleValue.contains(QStringLiteral("reflected 4.0 watts")) &&
               accessibleValue.contains(QStringLiteral("SWR 1.50")));

    const QString proofPath = qEnvironmentVariable("AETHER_CROSS_NEEDLE_PROOF");
    if (!proofPath.isEmpty()) {
        processEventsFor(1800);
        const QImage activeProof = renderWidget(meter);
        report("optional active-state render proof is writable", activeProof.save(proofPath),
               proofPath.toStdString());
    }
    const QString uplightProofPath = qEnvironmentVariable("AETHER_CROSS_NEEDLE_UPLIGHT_PROOF");
    if (!uplightProofPath.isEmpty()) {
        meter.setFaceTheme(CrossNeedleMeterWidget::FaceTheme::DarkRoomUplight);
        const QImage uplightProof = renderWidget(meter);
        report("optional dark-room uplight render proof is writable",
               uplightProof.save(uplightProofPath), uplightProofPath.toStdString());
        meter.setFaceTheme(CrossNeedleMeterWidget::FaceTheme::ClassicWarm);
    }
    const QString darkProofPath = qEnvironmentVariable("AETHER_CROSS_NEEDLE_DARK_PROOF");
    if (!darkProofPath.isEmpty()) {
        meter.setFaceTheme(CrossNeedleMeterWidget::FaceTheme::GraphiteDark);
        const QImage darkProof = renderWidget(meter);
        report("optional graphite-dark render proof is writable", darkProof.save(darkProofPath),
               darkProofPath.toStdString());
        meter.setFaceTheme(CrossNeedleMeterWidget::FaceTheme::ClassicWarm);
    }

    meter.setTransmitting(false);
    meter.setTxPowers(80.0f, 5.0f); // Deliberately late UDP packet after the RX edge.
    report("late power packet is cached while RX remains authoritative",
           !meter.isTransmitting() && near(meter.forwardWatts(), 80.0, 1e-6) &&
               near(meter.reflectedWatts(), 5.0, 1e-6) &&
               meter.accessibleValueText().contains(QStringLiteral("Receive")) &&
               !meter.property("effectiveActive").toBool());

    processEventsFor(2200);
    const double parkedForward = meter.property("displayedForwardWatts").toDouble();
    const double parkedReflected = meter.property("displayedReflectedWatts").toDouble();
    report("late power packet cannot move parked needles",
           near(parkedForward, 0.0, 0.05) && near(parkedReflected, 0.0, 0.05),
           "forward=" + std::to_string(parkedForward) +
               " reflected=" + std::to_string(parkedReflected));

    meter.setTransmitting(true);
    processEventsFor(1800);
    report("next TX edge reuses the cached meter sample",
           meter.property("effectiveActive").toBool() &&
               near(meter.property("displayedForwardWatts").toDouble(), 80.0, 0.1) &&
               near(meter.property("displayedReflectedWatts").toDouble(), 5.0, 0.1));
    meter.setTransmitting(false);
    processEventsFor(1800);

    processEventsFor(1800);
    const QImage rendered = renderWidget(meter);
    const QColor face = rendered.pixelColor(300, 120);
    const QColor faceCenter = rendered.pixelColor(300, 160);
    const QColor faceUpperLeft = rendered.pixelColor(22, 22);
    const QColor faceUpperRight = rendered.pixelColor(578, 22);
    const QColor mask = rendered.pixelColor(100, 370);
    report("deterministic render keeps warm illuminated face",
           face.red() > 210 && face.green() > 200 && face.blue() > 180, face.name().toStdString());
    report("old-instrument gradient keeps center brighter than edges",
           faceCenter.red() + faceCenter.green() + faceCenter.blue() >
               faceUpperLeft.red() + faceUpperLeft.green() + faceUpperLeft.blue() + 20);
    report("old-instrument edge vignette remains symmetric",
           std::abs(faceUpperLeft.red() - faceUpperRight.red()) <= 3 &&
               std::abs(faceUpperLeft.green() - faceUpperRight.green()) <= 3 &&
               std::abs(faceUpperLeft.blue() - faceUpperRight.blue()) <= 3);
    report("deterministic render keeps dark symmetric lower mask",
           mask.red() < 90 && mask.green() < 90 && mask.blue() < 100, mask.name().toStdString());

    meter.setFaceTheme(CrossNeedleMeterWidget::FaceTheme::DarkRoomUplight);
    const QImage uplightRendered = renderWidget(meter);
    const int themePixels = differingPixels(rendered, uplightRendered);
    const double uplightUpper = meanLuminance(uplightRendered, QRect(250, 24, 100, 34));
    const double uplightMiddle = meanLuminance(uplightRendered, QRect(250, 175, 100, 34));
    const double uplightLower = meanLuminance(uplightRendered, QRect(250, 302, 100, 34));
    const double uplightCore = meanLuminance(uplightRendered, QRect(275, 322, 50, 20));
    const double classicUpper = meanLuminance(rendered, QRect(250, 24, 100, 34));
    report("dark-room uplight is a distinct deterministic face theme", themePixels > 100000,
           "changed_pixels=" + std::to_string(themePixels));
    report("dark-room lamp exposure rises from top toward bottom center",
           uplightLower > uplightUpper + 55.0,
           "top=" + std::to_string(uplightUpper) + " bottom=" + std::to_string(uplightLower));
    report("dark-room broad halo illuminates the middle of the card",
           uplightMiddle > uplightUpper + 35.0 && uplightLower > uplightMiddle + 45.0,
           "top=" + std::to_string(uplightUpper) + " middle=" +
               std::to_string(uplightMiddle) + " bottom=" + std::to_string(uplightLower));
    report("dark-room theme lowers ambient exposure at the top", classicUpper > uplightUpper + 40.0,
           "classic=" + std::to_string(classicUpper) + " uplight=" + std::to_string(uplightUpper));
    report("dark-room lamp has a concentrated paper-diffusion bloom",
           uplightCore > uplightLower + 2.0,
           "core=" + std::to_string(uplightCore) +
               " lower=" + std::to_string(uplightLower));
    report("dark-room selection is reflected by the widget API",
           meter.faceTheme() == CrossNeedleMeterWidget::FaceTheme::DarkRoomUplight &&
               meter.faceThemeId() == QStringLiteral("dark-room-uplight"));
    const CrossNeedleMeterGeometry::Scale &forwardScale = meter.geometry().forwardScale;
    const double graphProbeAngle =
        forwardScale.anglesRadians[4] +
        0.33 * (forwardScale.anglesRadians[5] - forwardScale.anglesRadians[4]);
    const QPointF graphProbeDesign =
        forwardScale.center + QPointF(std::cos(graphProbeAngle), std::sin(graphProbeAngle)) *
                                  (forwardScale.radius - 20.0);
    const QPoint graphProbe = (graphProbeDesign * 0.4).toPoint();
    const QColor classicGraphBackdrop = rendered.pixelColor(graphProbe);
    const QColor uplightGraphBackdrop = uplightRendered.pixelColor(graphProbe);
    report("uplight gradient remains visible between graph ink rules",
           classicGraphBackdrop.red() + classicGraphBackdrop.green() + classicGraphBackdrop.blue() >
               uplightGraphBackdrop.red() + uplightGraphBackdrop.green() +
                   uplightGraphBackdrop.blue() + 120,
           "classic=" + classicGraphBackdrop.name().toStdString() +
               " uplight=" + uplightGraphBackdrop.name().toStdString());
    const QPointF graphProbeRadial(std::cos(graphProbeAngle), std::sin(graphProbeAngle));
    const QPoint separatorProbe =
        ((forwardScale.center +
          graphProbeRadial * (forwardScale.radius - meter.geometry().scaleStyle.separatorInset)) *
         0.4)
            .toPoint();
    // #4246's promise is that the uplight separator has NO white backing.
    // A single antialiased pixel sampled at 0.4x scale sat within +/-26 of
    // the old fixed 120-unit margin and flapped with unrelated theme changes
    // (#4559: failing on 2026-07-28's main, passing after the theme-seed
    // PRs). Probe the brightest pixel of a 3x3 neighborhood instead — the
    // white backing, when present, dominates a local maximum long before it
    // survives single-pixel downsample dilution — and assert both halves of
    // the actual claim: classic's backing is markedly brighter, and
    // uplight's brightest neighbor is nowhere near white.
    const auto brightestSum = [](const QImage &image, const QPoint &at) {
        int best = 0;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const QPoint p(at.x() + dx, at.y() + dy);
                if (!image.rect().contains(p)) {
                    continue;
                }
                const QColor c = image.pixelColor(p);
                best = std::max(best, c.red() + c.green() + c.blue());
            }
        }
        return best;
    };
    const int classicSeparatorPeak = brightestSum(rendered, separatorProbe);
    const int uplightSeparatorPeak = brightestSum(uplightRendered, separatorProbe);
    report("uplight graph separator no longer creates a white backing",
           classicSeparatorPeak > uplightSeparatorPeak + 60 &&
               uplightSeparatorPeak < 600,
           "classic_peak=" + std::to_string(classicSeparatorPeak) +
               " uplight_peak=" + std::to_string(uplightSeparatorPeak) +
               " (needs classic > uplight+60 and uplight < 600)");

    meter.setFaceTheme(CrossNeedleMeterWidget::FaceTheme::GraphiteDark);
    const QImage darkRendered = renderWidget(meter);
    const int darkThemePixels = differingPixels(rendered, darkRendered);
    const double darkUpper = meanLuminance(darkRendered, QRect(250, 24, 100, 34));
    const double darkMiddle = meanLuminance(darkRendered, QRect(250, 175, 100, 34));
    const double darkLower = meanLuminance(darkRendered, QRect(250, 302, 100, 34));
    const QColor darkGraphBackdrop = darkRendered.pixelColor(graphProbe);
    report("graphite dark is a distinct deterministic face theme", darkThemePixels > 100000,
           "changed_pixels=" + std::to_string(darkThemePixels));
    report("graphite dark keeps the complete card at dark-mode exposure",
           darkUpper < 75.0 && darkMiddle < 90.0 && darkLower < 115.0,
           "top=" + std::to_string(darkUpper) + " middle=" + std::to_string(darkMiddle) +
               " bottom=" + std::to_string(darkLower));
    report("graphite dark retains a restrained lower-center amber lift",
           darkLower > darkUpper + 8.0,
           "top=" + std::to_string(darkUpper) + " bottom=" + std::to_string(darkLower));
    report("graphite dark remains visible behind both graph bands",
           darkGraphBackdrop.red() + darkGraphBackdrop.green() + darkGraphBackdrop.blue() < 240,
           darkGraphBackdrop.name().toStdString());
    report("graphite dark selection is reflected by the widget API",
           meter.faceTheme() == CrossNeedleMeterWidget::FaceTheme::GraphiteDark &&
               meter.faceThemeId() == QStringLiteral("graphite-dark"));
    meter.setFaceTheme(CrossNeedleMeterWidget::FaceTheme::ClassicWarm);

    const CrossNeedleMeterGeometry &geometry = meter.geometry();
    const QPointF reflectedGapProbe = pointOnScale(geometry.reflectedScale, -1.10) * 0.4;
    const int reflectedInk = darkestPixelSumNear(rendered, reflectedGapProbe, 3);
    report("reflected graph remains inked through former upper gap", reflectedInk < 500,
           "darkest_rgb_sum=" + std::to_string(reflectedInk));
}

} // namespace

// #6433: the range switch policy, driven with explicit timestamps.
void testRangeSelector() {
    using Selector = CrossNeedleRangeSelector;
    constexpr qint64 kHold = Selector::kDownRangeHoldMs;

    Selector ceilings;
    report("range ceiling: 100 W radio keeps its rated power off the end stop (200 W)",
           ceilings.setCeiling(100, false) && ceilings.multiplier() == 10.0 &&
               ceilings.ceilingMultiplier() == 10.0);
    report("range ceiling: 500 W radio (or KPA500) tops out at 600 W",
           ceilings.setCeiling(500, false) && ceilings.multiplier() == 30.0);
    report("range ceiling: 20 W radio tops out at 40 W",
           ceilings.setCeiling(20, false) && ceilings.multiplier() == 2.0);
    report("range ceiling: an active amplifier opens the 2 kW range",
           ceilings.setCeiling(100, true) && ceilings.multiplier() == 100.0);
    report("range ceiling: power beyond the ladder stays on the top range",
           !ceilings.setCeiling(5000, false) && ceilings.multiplier() == 100.0);

    Selector s;
    s.setCeiling(100, false);
    report("rated power on a steady carrier holds the 200 W range",
           !s.observe(100.0, 0) && !s.observe(100.0, 10 * kHold) && s.multiplier() == 10.0 &&
               !s.holdPending());

    bool earlyChange = false;
    for (qint64 t = 0; t < kHold; t += 100) {
        earlyChange = earlyChange || s.observe(30.0, 20 * kHold + t);
    }
    const bool dueChange = s.observe(30.0, 20 * kHold + kHold);
    report("down-range waits the full hold, then lands on the range that fits (30 W -> 40 W)",
           !earlyChange && dueChange && s.multiplier() == 2.0);

    report("up-range is immediate once forward passes 95% of full scale",
           s.observe(39.0, 100 * kHold) && s.multiplier() == 5.0);
    report("a carrier between the up and down thresholds does not hunt",
           !s.observe(37.0, 200 * kHold) && !s.observe(37.0, 210 * kHold) &&
               s.multiplier() == 5.0 && !s.holdPending());

    Selector reset;
    reset.setCeiling(100, false);
    reset.observe(30.0, 0);
    reset.observe(150.0, kHold / 3); // needs the 200 W range: the hold is void
    reset.observe(30.0, kHold * 2 / 3);
    const bool staleHold = reset.observe(30.0, kHold + kHold / 2);
    const bool restartedHold = reset.observe(30.0, kHold * 2 / 3 + kHold);
    report("a sample needing the current range restarts the down-range hold",
           !staleHold && restartedHold && reset.multiplier() == 2.0);

    Selector largest;
    largest.setCeiling(100, false);
    largest.observe(10.0, 0);
    largest.observe(30.0, kHold / 2);
    report("a hold lands on the range its largest sample fits, not its smallest",
           largest.observe(10.0, kHold) && largest.multiplier() == 2.0);

    Selector floor;
    floor.setCeiling(100, false);
    bool floorChanged = false;
    for (qint64 t = 0; t <= 5 * kHold; t += 100) {
        floorChanged = floorChanged || floor.observe(0.2, t);
    }
    report("samples below the signal floor (SSB pauses, CW gaps) never down-range",
           !floorChanged && floor.multiplier() == 10.0 && !floor.holdPending());

    Selector pinned;
    pinned.setCeiling(100, false);
    report("power above the ceiling pins the needle rather than leaving the radio's range",
           !pinned.observe(500.0, 0) && pinned.multiplier() == 10.0);

    Selector poll;
    poll.setCeiling(100, false);
    poll.observe(30.0, 0);
    report("re-asserting an unchanged ceiling (amplifier status poll) keeps a pending hold",
           poll.holdPending() && !poll.setCeiling(100, false) && poll.holdPending());

    Selector clamp;
    clamp.setCeiling(500, false);
    clamp.observe(150.0, 0);
    clamp.observe(150.0, kHold);
    const bool settledLow = clamp.multiplier() == 10.0;
    const bool lowered = clamp.setCeiling(20, false) && clamp.multiplier() == 2.0;
    const bool raisedKeeps = !clamp.setCeiling(500, false) && clamp.multiplier() == 2.0;
    report("a lower ceiling clamps the range; a higher one keeps the measured range",
           settledLow && lowered && raisedKeeps);

    // Reflected demand (reflected power in forward units, x5 on this face).
    // A 500 W radio at 500 W into SWR 5 reflects 222 W: 1111 W of demand, past
    // the radio's 600 W ceiling. Forward power never leaves the ceiling, but
    // the reflected needle may take the range to the top of the ladder.
    Selector reflected;
    reflected.setCeiling(500, false);
    report("reflected demand above the radio's ceiling reaches the ladder (500 W @ SWR 5 -> 2 kW)",
           reflected.observe(500.0, 5.0 * 222.2, 0) && reflected.multiplier() == 100.0 &&
               reflected.ceilingMultiplier() == 30.0);
    report("forward power alone still pins at the ceiling",
           !pinned.observe(500.0, 0.0, kHold) && pinned.multiplier() == 10.0);
    const bool heldUp = !reflected.observe(500.0, 5.0 * 20.0, kHold / 2) &&
                        reflected.multiplier() == 100.0 && reflected.holdPending();
    report("once the match improves, the range returns to the ceiling after the hold",
           heldUp && reflected.observe(500.0, 5.0 * 20.0, kHold / 2 + kHold) &&
               reflected.multiplier() == 30.0);

    Selector low;
    low.setCeiling(100, false);
    low.observe(30.0, 0.0, 0);
    low.observe(30.0, 0.0, kHold);
    const bool onForty = low.multiplier() == 2.0;
    report("reflected demand up-ranges immediately even when forward fits (30 W @ SWR 4 -> 100 W)",
           onForty && low.observe(30.0, 5.0 * 10.8, kHold * 2) && low.multiplier() == 5.0);
    low.observe(10.0, 0.0, kHold * 3);
    const bool lowHoldStarted = low.holdPending();
    report("reflected demand above the down threshold voids a pending down-range",
           lowHoldStarted && !low.observe(10.0, 5.0 * 8.5, kHold * 3 + 100) &&
               !low.holdPending() && low.multiplier() == 5.0);
    report("a reflected demand alone, with forward below the signal floor, carries nothing",
           !low.observe(0.2, 5.0 * 50.0, kHold * 4) && low.multiplier() == 5.0);

    // #7749: the hold length is settable so the widget tests can shorten it.
    // The default is the production hold, and a change voids a pending hold.
    Selector shortHold;
    shortHold.setCeiling(100, false);
    const bool defaultHold = shortHold.holdMs() == kHold;
    shortHold.observe(30.0, 0);
    const bool heldBeforeChange = shortHold.holdPending();
    shortHold.setHoldMs(200);
    report("a new hold length voids the pending hold, so none runs under two lengths",
           defaultHold && heldBeforeChange && !shortHold.holdPending() &&
               shortHold.holdMs() == 200);
    shortHold.observe(30.0, 1000);
    report("a shortened hold waits its own length, then lands (30 W -> 40 W)",
           !shortHold.observe(30.0, 1199) && shortHold.holdRemainingMs(1199) == 1 &&
               shortHold.observe(30.0, 1200) && shortHold.multiplier() == 2.0);
    Selector zeroHold;
    zeroHold.setHoldMs(0);
    report("a hold length below 1 ms is raised to 1 ms", zeroHold.holdMs() == 1);
    Selector longHold;
    longHold.setCeiling(100, false);
    constexpr qint64 kLongestHold = std::numeric_limits<qint64>::max();
    longHold.setHoldMs(kLongestHold);
    longHold.observe(30.0, 1000);
    report("the maximum hold counts down from a nonzero start time",
           longHold.holdPending() && longHold.holdRemainingMs(1001) == kLongestHold - 1);
}

// #6433: the reason for the range switch. On whatever range the switch settles,
// a forward needle is high enough that the needle crossing clears the mask.
void testRangeReadability() {
    const CrossNeedleMeterGeometry geometry = CrossNeedleMeterGeometry::loadResource();
    constexpr qint64 kHold = CrossNeedleRangeSelector::kDownRangeHoldMs;
    const auto reflectedFor = [](double forward, double swr) {
        return CrossNeedleMeterGeometry::reflectedPowerWatts(forward, swr);
    };
    const auto clearance = [&geometry](double forward, double reflected, double multiplier) {
        const QPointF crossing = geometry.needleIntersection(forward, reflected, multiplier);
        return maskBoundaryYAtX(geometry, crossing.x()) - crossing.y();
    };
    // What the widget passes the selector: reflected power in forward units.
    const double reflectedToForward =
        geometry.forwardFullScaleWatts(1.0) / geometry.reflectedFullScaleWatts(1.0);
    const auto reflectedDemandFor = [&](double forward, double swr) {
        return reflectedFor(forward, swr) * reflectedToForward;
    };

    double worstFraction = 1.0;
    double worst150 = std::numeric_limits<double>::infinity();
    double worst135 = std::numeric_limits<double>::infinity();
    std::string worstAt;
    const double bottomFloor =
        CrossNeedleRangeSelector::kDownRangeHeadroom * geometry.forwardFullScaleWatts(1.0);
    const double topCeiling = CrossNeedleRangeSelector::kUpRangeFraction *
                              geometry.forwardFullScaleWatts(geometry.rangeMultipliers.last());
    for (double forward = bottomFloor; forward <= topCeiling; forward *= 1.03) {
        // Approach each power from above (settling down) and from below
        // (ranging up): the hysteresis band may settle them differently.
        for (const bool fromBelow : {false, true}) {
            CrossNeedleRangeSelector selector(geometry.rangeMultipliers,
                                              geometry.forwardFullScaleWatts(1.0));
            selector.setCeiling(100, true);
            qint64 t = 0;
            if (fromBelow) {
                for (; t <= 2 * kHold; t += 100) {
                    selector.observe(1.0, t);
                }
            }
            for (const qint64 end = t + 3 * kHold; t <= end; t += 100) {
                selector.observe(forward, reflectedDemandFor(forward, 1.5), t);
            }
            const double multiplier = selector.multiplier();
            const double fraction = forward / geometry.forwardFullScaleWatts(multiplier);
            const double c150 = clearance(forward, reflectedFor(forward, 1.5), multiplier);
            const double c135 = clearance(forward, reflectedFor(forward, 1.35), multiplier);
            if (fraction < worstFraction) {
                worstFraction = fraction;
                worstAt = std::to_string(forward) + " W on x" + std::to_string(multiplier);
            }
            worst150 = std::min(worst150, c150);
            worst135 = std::min(worst135, c135);
        }
    }
    report("auto-range never settles a forward needle below 36% of full scale",
           worstFraction >= 0.355,
           "worst_fraction=" + std::to_string(worstFraction) + " at " + worstAt);
    report("auto-range keeps the SWR 1.5 crossing above the mask at every power",
           worst150 > 20.0, "worst_clearance_px=" + std::to_string(worst150));
    report("auto-range keeps the SWR 1.35 crossing above the mask at every power",
           worst135 > 0.0, "worst_clearance_px=" + std::to_string(worst135));

    // The top of the face. Reflected full scale is a fifth of forward, so a
    // range chosen for the forward needle alone pins the reflected needle at
    // high SWR, and the needles then cross on a LOWER SWR than the load has.
    // On every range the switch settles, the reflected needle must stay off
    // its end stop whenever the ladder has a range that holds it.
    std::string pinnedAt;
    double worstPinnedSwr = 0.0;
    // Ranging up for the reflected needle leaves the forward needle lower on
    // its scale than the 36% floor above; the crossing of an SWR that high
    // must still clear the mask.
    const double lowPowerLimit = 0.36 * geometry.forwardFullScaleWatts(1.0);
    double worstHighSwrClearance = std::numeric_limits<double>::infinity();
    std::string worstHighSwrAt;
    for (const int radioWatts : {5, 20, 100, 500}) {
        for (const double swr : {2.0, 3.0, 4.0, 8.0, 20.0}) {
            for (double forward = 1.0; forward <= radioWatts; forward *= 1.1) {
                CrossNeedleRangeSelector selector(geometry.rangeMultipliers,
                                                  geometry.forwardFullScaleWatts(1.0));
                selector.setCeiling(radioWatts, false);
                for (qint64 t = 0; t <= 3 * kHold; t += 100) {
                    selector.observe(forward, reflectedDemandFor(forward, swr), t);
                }
                const double reflected = reflectedFor(forward, swr);
                const double reflectedFullScale =
                    geometry.reflectedFullScaleWatts(selector.multiplier());
                const double topReflected = CrossNeedleRangeSelector::kUpRangeFraction *
                                            geometry.reflectedFullScaleWatts(
                                                geometry.rangeMultipliers.last());
                // Below 36% of the bottom range (about 7 W) the forward needle
                // is low whatever the switch does: D4's known low-power limit.
                if (reflected <= reflectedFullScale && forward >= lowPowerLimit) {
                    const double c = clearance(forward, reflected, selector.multiplier());
                    if (c < worstHighSwrClearance) {
                        worstHighSwrClearance = c;
                        worstHighSwrAt = std::to_string(forward) + " W @ SWR " +
                                         std::to_string(swr) + " on x" +
                                         std::to_string(selector.multiplier());
                    }
                }
                if (reflected > reflectedFullScale && reflected <= topReflected &&
                    swr > worstPinnedSwr) {
                    worstPinnedSwr = swr;
                    pinnedAt = std::to_string(radioWatts) + " W radio, " +
                               std::to_string(forward) + " W @ SWR " + std::to_string(swr) +
                               " on x" + std::to_string(selector.multiplier());
                }
            }
        }
    }
    report("auto-range never pins the reflected needle while a range holds it (SWR 2-20)",
           pinnedAt.empty(), pinnedAt);
    report("an SWR 2-20 crossing stays above the mask on the range the switch settles",
           worstHighSwrClearance > 20.0,
           "worst_clearance_px=" + std::to_string(worstHighSwrClearance) + " at " +
               worstHighSwrAt);

    // The defect itself: 150 W at SWR 1.35 on a 500 W radio. The old fixed
    // 2 kW range hid the crossing; the 200 W range the switch picks shows it.
    report("#6433 case: 150 W at SWR 1.35 was hidden on the fixed 2 kW range",
           clearance(150.0, reflectedFor(150.0, 1.35), 100.0) < 0.0);
    report("#6433 case: 150 W at SWR 1.35 is readable on the 200 W range",
           clearance(150.0, reflectedFor(150.0, 1.35), 10.0) > 50.0);
    // The 600 W step: a 500 W radio at full power fills 83% of its top range,
    // where even SWR 1.2 reads; on a 1 kW top range (50%) it would not.
    report("600 W step: a 500 W radio at full power reads SWR 1.2",
           clearance(500.0, reflectedFor(500.0, 1.2), 30.0) > 0.0 &&
               clearance(500.0, reflectedFor(500.0, 1.2), 50.0) < 0.0,
           "clearance_600W=" + std::to_string(clearance(500.0, reflectedFor(500.0, 1.2), 30.0)) +
               " clearance_1kW=" +
               std::to_string(clearance(500.0, reflectedFor(500.0, 1.2), 50.0)));
}

// #6433: every range prints its own watts, legibly.
void testScaleNumbers() {
    const CrossNeedleMeterGeometry geometry = CrossNeedleMeterGeometry::loadResource();
    QFont font = QApplication::font();
    font.setWeight(QFont::Medium);

    const auto texts = [](const CrossNeedleMeterGeometry::ScaleNumberLayout &layout) {
        QStringList out;
        for (const CrossNeedleMeterGeometry::ScaleNumber &number : layout.numbers) {
            out << number.text;
        }
        return out;
    };
    const auto authored = [](const CrossNeedleMeterGeometry::Scale &scale) {
        QStringList out;
        for (const QString &label : scale.labels) {
            if (!label.isEmpty()) {
                out << label;
            }
        }
        return out;
    };
    // Deepest overlap between any two printed numbers' text boxes. Numbers on
    // an arc sit diagonally, so the approved x1 face itself has corner
    // contacts; no range may crowd its numbers more than that face does.
    const auto deepestOverlap = [&font](const CrossNeedleMeterGeometry::ScaleNumberLayout &layout) {
        QFont sized = font;
        sized.setPixelSize(layout.pixelSize);
        const QFontMetricsF metrics(sized);
        QVector<QRectF> boxes;
        double deepest = 0.0;
        for (const CrossNeedleMeterGeometry::ScaleNumber &number : layout.numbers) {
            QRectF box = metrics.tightBoundingRect(number.text);
            box.moveCenter(number.center);
            for (const QRectF &other : boxes) {
                const QRectF overlap = other.intersected(box);
                if (!overlap.isEmpty()) {
                    deepest = std::max(deepest, std::min(overlap.width(), overlap.height()));
                }
            }
            boxes.append(box);
        }
        return deepest;
    };

    double authoredCrowding = 0.0;
    for (const auto *scale : {&geometry.forwardScale, &geometry.reflectedScale}) {
        const CrossNeedleMeterGeometry::ScaleNumberLayout x1 =
            geometry.scaleNumberLayout(*scale, 1.0, font);
        authoredCrowding = std::max(authoredCrowding, deepestOverlap(x1));
        report("x1 range prints the authored face unchanged (every number, authored size)",
               texts(x1) == authored(*scale) &&
                   x1.pixelSize == geometry.typography.scaleNumberPixels,
               texts(x1).join(QLatin1Char(' ')).toStdString());
    }

    const int minimumPixels = static_cast<int>(
        std::ceil(geometry.typography.scaleNumberPixels *
                  CrossNeedleMeterGeometry::kMinimumScaleNumberFraction));
    bool everyRangeKeepsRoundValues = true;
    double worstCrowding = 0.0;
    bool everyRangeLegible = true;
    std::string missing;
    for (const double multiplier : geometry.rangeMultipliers) {
        for (const auto *scale : {&geometry.forwardScale, &geometry.reflectedScale}) {
            const CrossNeedleMeterGeometry::ScaleNumberLayout layout =
                geometry.scaleNumberLayout(*scale, multiplier, font);
            const QStringList printed = texts(layout);
            const double full = scale->values.last() * multiplier;
            for (const double value : {0.0, full / 2.0, full}) {
                const QString text = CrossNeedleMeterGeometry::formatWatts(value);
                if (!printed.contains(text)) {
                    everyRangeKeepsRoundValues = false;
                    missing += " x" + std::to_string(multiplier) + ":" + text.toStdString();
                }
            }
            worstCrowding = std::max(worstCrowding, deepestOverlap(layout));
            everyRangeLegible = everyRangeLegible && layout.pixelSize >= minimumPixels;
        }
    }
    report("every range prints zero, half and full scale", everyRangeKeepsRoundValues, missing);
    report("no range crowds its numbers more than the approved x1 face does",
           worstCrowding <= authoredCrowding + 0.25,
           "worst_px=" + std::to_string(worstCrowding) +
               " authored_px=" + std::to_string(authoredCrowding));
    report("no range shrinks its numbers below the legibility floor", everyRangeLegible);

    const CrossNeedleMeterGeometry::ScaleNumberLayout aurora =
        geometry.scaleNumberLayout(geometry.forwardScale, 50.0, font);
    report("1 kW range prints the 500 W rated power of a 500 W radio",
           texts(aurora).contains(QStringLiteral("500")),
           texts(aurora).join(QLatin1Char(' ')).toStdString());
    const CrossNeedleMeterGeometry::ScaleNumberLayout hundred =
        geometry.scaleNumberLayout(geometry.forwardScale, 10.0, font);
    report("200 W range prints the 100 W rated power of a 100 W radio",
           texts(hundred).contains(QStringLiteral("100")),
           texts(hundred).join(QLatin1Char(' ')).toStdString());
    const int unnumbered = static_cast<int>(geometry.reflectedScale.labels.indexOf(QString()));
    report("a tick the face leaves unnumbered stays unnumbered on every range",
           unnumbered > 0 &&
               CrossNeedleMeterGeometry::scaleLabelText(geometry.reflectedScale, unnumbered,
                                                        10.0)
                   .isEmpty());

    // Numbers wider than any shipped range prints (x10000, a 200 kW face) force
    // the second stage: once the size floor is reached, the lowest-priority
    // numbers drop, the round ones stay, and nothing crowds beyond the x1 face.
    const CrossNeedleMeterGeometry::ScaleNumberLayout crowded =
        geometry.scaleNumberLayout(geometry.forwardScale, 10000.0, font);
    const QStringList crowdedText = texts(crowded);
    report("numbers too wide to shrink clear: low-priority ones drop, zero/half/full stay",
           crowded.pixelSize == minimumPixels &&
               crowdedText.size() < authored(geometry.forwardScale).size() &&
               crowdedText.contains(QStringLiteral("0")) &&
               crowdedText.contains(QStringLiteral("100000")) &&
               crowdedText.contains(QStringLiteral("200000")) &&
               deepestOverlap(crowded) <= authoredCrowding + 0.25,
           crowdedText.join(QLatin1Char(' ')).toStdString());
}

// #6433: the widget wires live power to the range switch and reprints its face.
void testWidgetAutoRange() {
    CrossNeedleMeterWidget meter;
    meter.resize(600, 400);
    report("a new meter starts on the 200 W range of a 100 W radio",
           meter.rangeMultiplier() == 10.0);
    // The shortened test hold must not hide a change to the production one.
    report("a new meter uses the production down-range hold (1.5 s)",
           meter.downRangeHoldMs() == CrossNeedleRangeSelector::kDownRangeHoldMs &&
               CrossNeedleRangeSelector::kDownRangeHoldMs == 1500,
           "hold_ms=" + std::to_string(meter.downRangeHoldMs()));
    meter.setDownRangeHoldMs(kTestHoldMs);

    meter.setPowerScale(500, false);
    report("a 500 W radio shows its 600 W range before the first transmission",
           meter.rangeMultiplier() == 30.0 && meter.rangeCeilingMultiplier() == 30.0);
    const QImage sixHundredFace = renderWidget(meter);

    meter.setTransmitting(true);
    meter.setTxPowers(150.0f, 3.33f);
    report("150 W on the 600 W range starts a down-range hold, not an instant switch",
           meter.rangeMultiplier() == 30.0 && meter.rangeHoldPending());
    meter.setPowerScale(500, false);
    report("an unchanged power scale (status poll) leaves the hold running",
           meter.rangeHoldPending());

    processEventsFor(kPastTestHoldMs);
    report("with no further samples the hold timer completes the down-range (600 W -> 200 W)",
           meter.rangeMultiplier() == 10.0 && !meter.rangeHoldPending());
    report("the accessible value names the active range in watts",
           meter.accessibleValueText().contains(
               QStringLiteral("range 200 watts forward, 40 watts reflected full scale")),
           meter.accessibleValueText().toStdString());
    meter.setTransmitting(false);
    processEventsFor(400);
    const QImage twoHundredFace = renderWidget(meter);
    const QRect legendRegion(480, 16, 100, 80);
    // Control: the same range rendered twice changes nothing, so any pixel
    // the legend region gains comes from the range change.
    const int legendPixels = differingPixels(sixHundredFace, twoHundredFace, legendRegion);
    const int controlPixels = differingPixels(twoHundredFace, renderWidget(meter), legendRegion);
    report("the face reprints its legend for the new range",
           controlPixels == 0 && legendPixels > 40,
           "changed_pixels=" + std::to_string(legendPixels) +
               " control_pixels=" + std::to_string(controlPixels));

    report("unkey keeps the range for the next over", meter.rangeMultiplier() == 10.0);
    meter.setTransmitting(true);
    meter.setTxPowers(500.0f, 20.0f);
    report("500 W up-ranges immediately to 600 W", meter.rangeMultiplier() == 30.0);
    meter.setTransmitting(false);
    meter.setTxPowers(10.0f, 0.4f);
    processEventsFor(kPastTestHoldMs);
    report("a meter packet arriving after unkey does not move the range",
           meter.rangeMultiplier() == 30.0 && !meter.rangeHoldPending());

    meter.setPowerScale(100, true);
    report("an active amplifier raises the ceiling to 2 kW without jumping the range",
           meter.rangeCeilingMultiplier() == 100.0 && meter.rangeMultiplier() == 30.0);
    meter.setPowerScale(100, false);
    report("dropping the amplifier clamps the range to the radio's 200 W ceiling",
           meter.rangeCeilingMultiplier() == 10.0 && meter.rangeMultiplier() == 10.0);

    // A hold whose deadline passes during an SSB pause or CW gap (last sample
    // below the 0.5 W floor) must not re-arm the timer: an overdue hold used
    // to restart it at 1 ms, every millisecond, on the GUI thread until the
    // next real sample. The hold stays pending; that sample completes it.
    CrossNeedleMeterWidget pause;
    pause.setDownRangeHoldMs(kTestHoldMs);
    pause.setPowerScale(500, false);
    pause.setTransmitting(true);
    pause.setTxPowers(500.0f, 20.0f);
    pause.setTxPowers(150.0f, 3.33f);
    const bool holdStarted = pause.rangeMultiplier() == 30.0 && pause.rangeHoldPending() &&
                             pause.rangeHoldTimerActive();
    pause.setTxPowers(0.1f, 0.0f);
    processEventsFor(kPastTestHoldMs);
    report("an overdue hold during a sub-floor pause leaves the timer idle, not re-armed",
           holdStarted && pause.rangeHoldPending() && !pause.rangeHoldTimerActive() &&
               pause.rangeMultiplier() == 30.0);
    processEventsFor(200);
    report("the idle timer stays idle through the rest of the pause",
           !pause.rangeHoldTimerActive() && pause.rangeHoldPending());
    pause.setTxPowers(150.0f, 3.33f);
    report("the next sample above the floor completes the overdue hold (600 W -> 200 W)",
           pause.rangeMultiplier() == 10.0 && !pause.rangeHoldPending() &&
               !pause.rangeHoldTimerActive());

    // Unkey ends the over's pending down-range. A hold left running would
    // complete on the first sample of the next over, skipping that over's wait.
    CrossNeedleMeterWidget unkey;
    unkey.setDownRangeHoldMs(kTestHoldMs);
    unkey.setPowerScale(500, false);
    unkey.setTransmitting(true);
    unkey.setTxPowers(150.0f, 3.33f);
    const bool heldWhileKeyed = unkey.rangeHoldPending() && unkey.rangeHoldTimerActive();
    unkey.setTransmitting(false);
    report("unkey cancels a pending down-range and stops its timer",
           heldWhileKeyed && !unkey.rangeHoldPending() && !unkey.rangeHoldTimerActive());
    processEventsFor(kPastTestHoldMs);
    unkey.setTransmitting(true);
    unkey.setTxPowers(150.0f, 3.33f);
    report("the next over waits out its own hold before ranging down",
           unkey.rangeMultiplier() == 30.0 && unkey.rangeHoldPending());

    // A meter-source handoff (radio -> KXPA100, both on a 200 W ceiling) must
    // not inherit the previous source's pending down-range. MainWindow zeroes
    // the reading, tells the meter, then re-asserts the (unchanged) ceiling.
    CrossNeedleMeterWidget handoff;
    handoff.setDownRangeHoldMs(kTestHoldMs);
    handoff.setPowerScale(100, false);
    handoff.setTransmitting(true);
    handoff.setTxPowers(30.0f, 0.3f); // 30 W on the radio: a hold toward 40 W
    const bool radioHold = handoff.rangeHoldPending() && handoff.rangeHoldTimerActive();
    // Hand off as soon as the radio's hold starts. No event is processed in
    // between, so however long the runner stalls, the radio's hold cannot
    // complete first (#7749).
    handoff.setTxMeters(0.0f, 1.0f);
    handoff.meterSourceChanged();
    handoff.setPowerScale(100, false);
    report("a meter-source handoff drops the previous source's pending down-range",
           radioHold && !handoff.rangeHoldPending() && !handoff.rangeHoldTimerActive() &&
               handoff.rangeMultiplier() == 10.0);
    // Past the radio's original deadline: had its hold survived the handoff,
    // the amplifier's first sample would now complete it.
    processEventsFor(kPastTestHoldMs);
    handoff.setTxPowers(20.0f, 0.2f); // first sample from the amplifier
    report("the new source waits out its own hold (stays on 200 W)",
           handoff.rangeMultiplier() == 10.0 && handoff.rangeHoldPending());
    processEventsFor(kPastTestHoldMs);
    report("the new source's own hold then completes (200 W -> 40 W)",
           handoff.rangeMultiplier() == 2.0 && !handoff.rangeHoldPending());

    // A real ceiling change that keeps the range cancels the pending hold, and
    // its timer with it.
    CrossNeedleMeterWidget ceilingChange;
    ceilingChange.setPowerScale(500, false);
    ceilingChange.setTransmitting(true);
    ceilingChange.setTxPowers(150.0f, 3.33f);
    const bool ceilingHeld =
        ceilingChange.rangeHoldPending() && ceilingChange.rangeHoldTimerActive();
    ceilingChange.setPowerScale(500, true); // ceiling 600 W -> 2 kW, range stays 600 W
    report("a ceiling change that keeps the range leaves no orphaned hold timer",
           ceilingHeld && ceilingChange.rangeMultiplier() == 30.0 &&
               !ceilingChange.rangeHoldPending() && !ceilingChange.rangeHoldTimerActive());
}

// #6433 is "incorrect low indication for reflected power". The range must
// never put the reflected needle on its end stop, where the needles cross on
// a lower SWR than the load presents. Drives the real widget, with the real
// hold timer, at a 10 Hz meter cadence; all cases run side by side.
void testWidgetHighSwr() {
    const CrossNeedleMeterGeometry geometry = CrossNeedleMeterGeometry::loadResource();
    struct Case {
        int radioWatts;
        float forwardWatts;
        double swr;
    };
    const QVector<Case> cases = {
        {100, 90.0f, 3.0}, {100, 90.0f, 4.0}, {100, 90.0f, 8.0}, {100, 50.0f, 8.0},
        {100, 20.0f, 8.0}, {500, 500.0f, 5.0}, {500, 150.0f, 5.0}, {100, 90.0f, 1.5},
    };
    std::vector<std::unique_ptr<CrossNeedleMeterWidget>> meters;
    for (const Case &c : cases) {
        auto meter = std::make_unique<CrossNeedleMeterWidget>();
        meter->setDownRangeHoldMs(kTestHoldMs);
        meter->setPowerScale(c.radioWatts, false);
        meter->setTransmitting(true);
        meters.push_back(std::move(meter));
    }
    // Each case needs at most one down-range hold, started by its first
    // sample: a down-range goes straight to the range it needs, and the up
    // threshold (0.95) sits above the down one (0.90), so nothing ranges up
    // and then down. One hold plus its margin is enough (#7749).
    constexpr int kTicks = (kPastTestHoldMs + kMeterTickMs - 1) / kMeterTickMs;
    for (int tick = 0; tick < kTicks; ++tick) {
        for (int i = 0; i < cases.size(); ++i) {
            const double reflected =
                CrossNeedleMeterGeometry::reflectedPowerWatts(cases[i].forwardWatts, cases[i].swr);
            meters[i]->setTxPowers(cases[i].forwardWatts, static_cast<float>(reflected));
        }
        processEventsFor(kMeterTickMs);
    }
    for (int i = 0; i < cases.size(); ++i) {
        const Case &c = cases[i];
        const double multiplier = meters[i]->rangeMultiplier();
        // Where the needles' targets cross: each is clamped to its full scale.
        const double reflected = CrossNeedleMeterGeometry::reflectedPowerWatts(c.forwardWatts, c.swr);
        const double drawnForward =
            std::min<double>(c.forwardWatts, geometry.forwardFullScaleWatts(multiplier));
        const double drawnReflected =
            std::min(reflected, geometry.reflectedFullScaleWatts(multiplier));
        const double drawn = CrossNeedleMeterGeometry::swrFromPowers(drawnForward, drawnReflected);
        const std::string name = std::to_string(c.radioWatts) + " W radio, " +
                                 std::to_string(static_cast<int>(c.forwardWatts)) + " W @ SWR " +
                                 std::to_string(c.swr).substr(0, 3) +
                                 ": the needles cross on the load's SWR";
        report(name.c_str(), std::abs(drawn - c.swr) <= 0.1,
               "drawn_swr=" + std::to_string(drawn) + " range_x" + std::to_string(multiplier));
    }
    // Control: at low SWR the forward needle decides (90 W -> 100 W).
    report("at SWR 1.5 a 100 W radio at 90 W still settles on its 100 W range",
           meters.back()->rangeMultiplier() == 5.0,
           "range_x" + std::to_string(meters.back()->rangeMultiplier()));

    // A reflected reading above forward (a stale or glitched REFPWR) ranges no
    // higher than full reflection would.
    CrossNeedleMeterWidget glitch;
    glitch.setPowerScale(100, false);
    glitch.setTransmitting(true);
    glitch.setTxPowers(10.0f, 60.0f);
    report("a reflected reading above forward ranges no higher than full reflection would",
           glitch.rangeMultiplier() == 10.0,
           "range_x" + std::to_string(glitch.rangeMultiplier()));

    // A lower ceiling clamps the range, including one the reflected needle took
    // above the old ceiling; if the reflected needle still needs more, the next
    // sample ranges back up for it.
    CrossNeedleMeterWidget clampHeal;
    clampHeal.setPowerScale(500, false);
    clampHeal.setTransmitting(true);
    const float reflectedAt5 =
        static_cast<float>(CrossNeedleMeterGeometry::reflectedPowerWatts(500.0, 5.0));
    clampHeal.setTxPowers(500.0f, reflectedAt5);
    const bool reflectedRange = clampHeal.rangeMultiplier() == 100.0;
    clampHeal.setPowerScale(100, false); // ceiling 600 W -> 200 W
    const bool clamped = clampHeal.rangeMultiplier() == 10.0;
    clampHeal.setTxPowers(500.0f, reflectedAt5);
    report("a lower ceiling clamps a reflected-chosen range; the next sample restores it",
           reflectedRange && clamped && clampHeal.rangeMultiplier() == 100.0,
           "range_x" + std::to_string(clampHeal.rangeMultiplier()));
}

int main(int argc, char **argv) {
    TestSettingsProfile settingsProfile(QStringLiteral("aether-cross-needle-meter-test"));
    if (!settingsProfile.isValid()) {
        std::fprintf(stderr, "[FAIL] could not create temporary settings profile\n");
        return 1;
    }
    qputenv("AETHER_AUTOMATION", "1");
    QApplication application(argc, argv);
    std::printf("Cross-needle meter construction test harness\n\n");

    testResourceAndConstruction();
    testMeterMathAndActiveProof();
    testWidgetStateAndRender();
    testRangeSelector();
    testRangeReadability();
    testScaleNumbers();
    testWidgetAutoRange();
    testWidgetHighSwr();

    std::printf("\n%s\n", g_failed == 0 ? "All tests passed."
                                        : (std::to_string(g_failed) + " test(s) failed.").c_str());
    return g_failed == 0 ? 0 : 1;
}
