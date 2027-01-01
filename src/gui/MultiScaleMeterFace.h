#pragma once

#include <QFont>
#include <QRectF>
#include <QSizeF>
#include <QString>

class QPainter;

namespace AetherSDR {

// What the connected radio reports for the transmit scales that are not on
// every radio, and the full scale each reads to. The defaults are what a meter
// with no radio attached shows.
struct MeterScaleSupport {
    bool compression{true};
    bool alc{true};
    bool current{true};
    bool voltage{true};
    float currentFullScaleAmps{20.0f};
    float voltageLow{10.0f};
    float voltageHigh{15.0f};
    bool alcInDbfs{false};      // else percent

    bool operator==(const MeterScaleSupport&) const = default;
};

// The S-Meter's multi-scale option, on any face theme: S, PO, SWR, Id, COMP, ALC and Vd printed
// together. Either one needle reads one scale at a time, or every scale with a
// reading has its own, in its own colour, ending at its arc. A scale being read
// is drawn bright, the others subdued, and one the radio lacks is dimmer still.
//
// Every arc shares the needle's own pivot, which lies below the face, so a
// fraction of the sweep is the same needle angle on all of them. Drawn in a
// 280x140 design space, scaled to fit and centred.
class MultiScaleMeterFace {
public:
    enum class Scale { S, Power, Swr, Current, Compression, Alc, Voltage };

    // Everything the printed face depends on; the caller caches by it.
    struct State {
        Scale active{Scale::S};     // the one needle's scale
        bool allNeedles{false};
        bool transmitting{false};
        bool lightFace{false};      // print in dark colours
        bool darkCorners{false};    // a light face too dark in its corners for that
        float powerMax{120.0f};
        float powerRedStart{100.0f};
        bool relativeRf{false};     // the S scale reads dBFS, not S-units
        MeterScaleSupport support;

        bool operator==(const State&) const = default;
    };

    // The needle's position, 0 (left) to 1 (right). ALC takes 0..1 of its range.
    static double fraction(Scale scale, double value, const State& state);

    // The scales only: the caller paints the background.
    static void drawFace(QPainter& painter, const QSizeF& size, const State& state);
    static void drawNeedle(QPainter& painter, const QSizeF& size, const State& state,
                           double fraction);
    // One of several needles.
    static void drawScaleNeedle(QPainter& painter, const QSizeF& size, const State& state,
                                Scale scale, double fraction);
    // The held-peak line, across the S arc.
    static void drawPeakLine(QPainter& painter, const QSizeF& size, const State& state,
                             double fraction);
    // The two values in the top corners: plain, or on transmit with several
    // needles, the selected scale's colour. `leftMark`, when given, follows the
    // left value in the power needle's colour.
    static void drawReadout(QPainter& painter, const QSizeF& size,
                            const State& state,
                            const QString& left, const QString& right,
                            const QString& leftMark = QString());

    // Where drawReadout puts `text`: the box of its font in widget
    // coordinates, the font in design pixels, and the design-to-widget scale.
    // Left: `text` follows `before` and a space. Right: it ends the row.
    struct ReadoutText {
        QRectF box;
        QFont font;
        double scale{1.0};
    };
    static ReadoutText readoutText(const QFont& base, const QSizeF& size, bool right,
                                   const QString& before, const QString& text);
};

} // namespace AetherSDR
