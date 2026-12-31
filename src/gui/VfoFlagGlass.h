#pragma once

#include <QColor>
#include <QFont>
#include <QRectF>
#include <QString>

class QPainter;
class QWidget;

// The VFO flag as a pane of dark glass in a chrome rim, lit from below by the
// signal it receives. Drawn only by themes whose `style.chrome` is "2027".
namespace AetherSDR::vfoglass {

struct Palette {
    QColor glassTop, glassMid, glassBottom;
    QColor chromeHigh, chromeMid, chromeLow, chromeHorizon;
    QColor light, lightHot;    // what is received
    QColor over;               // above S9
    QColor tx, txHot;          // on the air
    QColor wellTop, wellBottom;
    QColor digitTop, digitMid, digitBottom, digitGhost;
    QColor txGem, txGemHot, inkHot;
    QColor glint, shade;       // reflections, and the dark under them
};

[[nodiscard]] bool isEnabled(const QWidget* widget);
[[nodiscard]] Palette paletteFor(const QWidget* widget);
[[nodiscard]] QColor withAlpha(QColor color, double alpha);

// The slice's color runs down the edge that touches the VFO line.
enum class Edge { Left, Right, None };

// Low-cost obsidian glass flag variants (baked once into the cached backdrop
// pixmap — zero runtime blur passes).
enum class ObsidianVariant { Clear, Frosted, AnchoredEdge };

// What changes only with size, theme, slice color or side: keep it in a pixmap.
// Below the light, and above it.
void paintGlass(QPainter& p, const QRectF& rect, const Palette& c);
void paintRim(QPainter& p, const QRectF& rect, const Palette& c, const QColor& slice, Edge edge);
void paintObsidianCard(QPainter& p, const QRectF& rect, const Palette& c,
                       ObsidianVariant variant, const QColor& slice, Edge edge,
                       bool onAir, bool collapsed);

// The light in the glass, `level` 0..1.
void paintLight(QPainter& p, const QRectF& rect, const Palette& c, double level, bool onAir);

// The recess the frequency sits in.
void paintWell(QPainter& p, const QRectF& rect, const Palette& c, bool onAir);

// `text` right-aligned in `rect`, over its unlit segments where `ghost`.
void paintDigits(QPainter& p, const QRectF& rect, const QString& text, const QFont& font,
                 const Palette& c, bool onAir, bool ghost);

// A glass tube filled with light to `fraction`; past `overAt` it runs hot.
void paintTube(QPainter& p, const QRectF& rect, const Palette& c, double fraction, double overAt);

// A gem behind a badge's letter.
void paintGem(QPainter& p, const Palette& c, const QRectF& rect, const QColor& color, double glow,
              double radius);

enum class Glyph { Close, Unlocked, Locked, Record, Play };
void paintBead(QPainter& p, const QRectF& rect, const Palette& c, Glyph glyph,
               bool hovered, bool lit, bool enabled);

}  // namespace AetherSDR::vfoglass
