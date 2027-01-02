#pragma once

#include <QBrush>
#include <QColor>
#include <QFont>
#include <QPolygonF>

class QPainter;
class QWidget;

// What AetherTX's stage pages are drawn with: one set of colors and one line
// of light, for the pictures (StageView) and the controls (StageControls.h).
namespace AetherSDR::stagelight {

struct Palette {
    QColor ground, control, accent, bright, hot, peak, danger, ink, soft, muted, line, lineHi;
    QColor glint;               // the light on a glass edge; invalid where the theme draws none
};

[[nodiscard]] Palette paletteFor(const QWidget* widget);
// The colors of a named theme scope.
[[nodiscard]] Palette paletteAt(const QString& scope);

// The widget's own font at a size and weight.
[[nodiscard]] QFont sized(const QWidget* w, int px, QFont::Weight weight = QFont::Normal);

[[nodiscard]] QColor withAlpha(QColor color, double alpha);
// `share` of `color` over `ground`, opaque.
[[nodiscard]] QColor mixed(const QColor& ground, const QColor& color, double share);

// `brush` for the core, `halo` around it.
void drawLight(QPainter& p, const QPolygonF& line, const QBrush& brush, const QColor& halo,
               double width, double strength = 1.0);

// The same for an upright line, at a fraction of the cost.
void drawLightBar(QPainter& p, const QPointF& foot, const QPointF& top, const QColor& color,
                  double width, double strength = 1.0);

// A recess in a glass window: dark lip above, light caught below. Nothing
// without a `glint`.
void drawGlassLip(QPainter& p, const Palette& c, const QRectF& rect, double radius);

// A line through a spectrum's many points, segment by segment: one stroke along
// them costs several times as much. With an opaque color the joints don't show.
void drawTrace(QPainter& p, const QPolygonF& line, const QColor& color, double width);

}  // namespace AetherSDR::stagelight
