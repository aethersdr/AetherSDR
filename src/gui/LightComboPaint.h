#pragma once

#include "StageLight.h"

#include <QColor>
#include <QFont>
#include <QGradient>
#include <QIcon>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QString>

class QComboBox;
class QModelIndex;
class QPainter;
class QStyleOptionViewItem;

// How an AetherTX drop-down looks: its field, the list that opens from it and
// the lines in that list. LightCombo draws itself with this, and GlassControls
// draws every other drop-down of the app with it on a theme with glass.
namespace AetherSDR::lightcombo {

constexpr int kHalo = 12;           // around the list, for its glow
constexpr int kInside = 5;          // from the list's edge to its rows
constexpr int kRowHeight = 26;
constexpr int kMaxRows = 10;
constexpr int kOpenMs = 140;

struct Field {
    QFont          font;
    QString        text;
    QColor         ink;             // the text's, if the sheet means something by it
    QIcon          icon;
    QGradientStops key;             // the glass; empty without
    bool           enabled{true};
    bool           open{false};
    bool           pointed{false};
    bool           focused{false};
    bool           quiet{false};    // a placeholder
    bool           snug{false};     // tighter margins rather than cut text
};
void drawField(QPainter& p, const stagelight::Palette& c, const QSize& size, const Field& field);

// The list's panel in a window of `size`, as far as it has unrolled.
[[nodiscard]] QRectF panel(const QSize& size, double progress);
void drawPanel(QPainter& p, const stagelight::Palette& c, const QRectF& box, double progress);

struct Row {
    QFont  font;
    double arrived{1.0};            // 0 to 1: the rows follow each other
    double bottom{0.0};             // the panel's, in the view's coordinates
    bool   chosen{false};
};
[[nodiscard]] double arrived(double progress, int row);
void drawRow(QPainter& p, const stagelight::Palette& c, const QStyleOptionViewItem& option,
             const QModelIndex& index, const Row& row);

[[nodiscard]] QFont rowFont(QFont field, bool chosen);
// Where the list's window goes: below the field, or above it if there is no
// room. With too little on both sides it is cut to the larger and scrolls.
[[nodiscard]] QRect listGeometry(const QComboBox* combo, const QSize& content, bool scrolls);

} // namespace AetherSDR::lightcombo
