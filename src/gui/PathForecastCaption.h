#pragma once

#include "core/PathForecastView.h"
#include "map/PathForecastHeat.h"

#include <QWidget>

namespace AetherSDR {

// The headline over the map: two lines that shrink to fit, clear to the mouse.
class PathForecastCaption final : public QWidget {
    Q_OBJECT

public:
    explicit PathForecastCaption(QWidget* parent = nullptr);
    void setHeadline(const PathForecastText::Headline& headline);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    PathForecastText::Headline m_headline;
};

// The colors with their percent, as one picture.
class PathForecastLegend final : public QWidget {
    Q_OBJECT

public:
    explicit PathForecastLegend(QWidget* parent = nullptr);
    void setStops(const QVector<PathForecastHeat::Stop>& stops);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QVector<PathForecastHeat::Stop> m_stops;
};

} // namespace AetherSDR
