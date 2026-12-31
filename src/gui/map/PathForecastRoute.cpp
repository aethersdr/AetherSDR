#include "PathForecastRoute.h"

#include "core/ThemeManager.h"

#include <QFont>
#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>
#include <QtMath>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {
constexpr double kDotWidth = 3.0;
constexpr double kDotGap = 2.4;  // in dot widths
constexpr double kRingRadius = 8.0;
constexpr double kHaloWidth = 3.5;

QColor token(const char* name)
{
    return ThemeManager::instance().color(QString::fromLatin1(name));
}

void paintLabel(QPainter& painter, const QPointF& point, const QString& label, bool left)
{
    if (label.isEmpty()) {
        return;
    }
    QFont font = ThemeManager::instance().font(QStringLiteral("font.family.ui"));
    font.setPixelSize(15);
    font.setBold(true);
    const double gap = kRingRadius + 6.0;
    const double x = left ? -gap - QFontMetricsF(font).horizontalAdvance(label) : gap;
    QPainterPath text;
    text.addText(point + QPointF(x, 5.0), font, label);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.strokePath(text, QPen(token("color.background.0"), kHaloWidth, Qt::SolidLine,
                                  Qt::RoundCap, Qt::RoundJoin));
    painter.fillPath(text, token("color.text.primary"));
}
} // namespace

PathForecastPosition PathForecastRoute::at(int step) const
{
    const PathForecastPosition to = destination.value_or(station);
    const double lat1 = qDegreesToRadians(station.lat);
    const double lon1 = qDegreesToRadians(station.lon);
    const double lat2 = qDegreesToRadians(to.lat);
    const double lon2 = qDegreesToRadians(to.lon);
    const double cosine = std::sin(lat1) * std::sin(lat2)
        + std::cos(lat1) * std::cos(lat2) * std::cos(lon2 - lon1);
    const double angle = std::acos(std::clamp(cosine, -1.0, 1.0));
    const double t = static_cast<double>(step) / kSegments;
    // A point and its opposite have no single great circle; any is right.
    const double sine = std::max(std::sin(angle), 1e-9);
    const double a = std::sin((1.0 - t) * angle) / sine;
    const double b = std::sin(t * angle) / sine;
    const double x = a * std::cos(lat1) * std::cos(lon1) + b * std::cos(lat2) * std::cos(lon2);
    const double y = a * std::cos(lat1) * std::sin(lon1) + b * std::cos(lat2) * std::sin(lon2);
    const double z = a * std::sin(lat1) + b * std::sin(lat2);
    return {qRadiansToDegrees(std::atan2(z, std::hypot(x, y))),
            qRadiansToDegrees(std::atan2(y, x))};
}

void PathForecastRoute::paintLine(QPainter& painter, const QPainterPath& line)
{
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(Qt::NoBrush);
    QPen pen(token("color.background.0"), kDotWidth + 2.0, Qt::CustomDashLine, Qt::RoundCap);
    pen.setDashPattern({0.01, kDotGap * kDotWidth / (kDotWidth + 2.0)});
    painter.setPen(pen);
    painter.drawPath(line);
    pen.setColor(token("color.map.forecast.route"));
    pen.setWidthF(kDotWidth);
    pen.setDashPattern({0.01, kDotGap});
    painter.setPen(pen);
    painter.drawPath(line);
}

void PathForecastRoute::paintEnds(QPainter& painter, const std::optional<QPointF>& station,
                                  const std::optional<QPointF>& destination,
                                  const PathForecastRoute& route)
{
    const bool destinationLeft = station && destination && destination->x() < station->x();
    if (station) {
        paintLabel(painter, *station, route.stationLabel, false);
    }
    if (!destination) {
        return;
    }
    const QPointF& point = *destination;
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(token("color.map.forecast.destination"), 3.0));
    painter.setBrush(token("color.map.forecast.route"));
    painter.drawEllipse(point, kRingRadius, kRingRadius);
    painter.setPen(QPen(token("color.background.0"), 1.5));
    painter.drawEllipse(point, kRingRadius - 3.5, kRingRadius - 3.5);
    paintLabel(painter, point, route.destinationLabel, destinationLeft);
}

} // namespace AetherSDR
