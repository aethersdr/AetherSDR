#pragma once

// Mini-pan persistence: one JSON object under AppSettings "MiniPan", holding the
// +/-3 / +/-5 / +/-10 kHz span and the display settings; geometry, open state and always-on-top
// belong to the container framework (ContainerManager /
// FloatingContainerWindow). Nothing radio-owned is persisted: centre, bandwidth
// and dBm range are re-derived from the followed slice on every connect.

#include <QColor>
#include <QJsonObject>
#include <QString>

namespace AetherSDR {

class MiniPanSettings {
public:
    static constexpr int kScaleMaxLowDbm  = -120;
    static constexpr int kScaleMaxHighDbm = 20;

    // The mini-pan's own display settings, independent of any panadapter's.
    // Ranges match the Display panel's controls.
    struct Display {
        bool   heatMap{true};
        bool   grid{true};
        bool   weightedAverage{false};
        int    average{0};          // 0-100, 0 = off
        int    fps{60};             // 5-60, a ceiling: the main pan sets the frame rate
        int    smoothPx{0};         // 0-16 mini-pan pixels, 0 = off
        int    decombHz{0};         // 0-600, 0 = off
        float  lineWidth{1.0f};     // 0-5 px, 0 = off
        QColor lineColor;           // invalid = the theme's trace colour
        int    fillPercent{70};     // 0-100
        QColor fillColor;           // invalid = the theme's trace colour
        bool   floorAuto{false};    // false = the source pan's dBm scale
        int    floorPosition{75};   // 1-99, percent down from the top

        bool   scaleMaxFixed{false}; // false = the source pan's top of scale
        int    scaleMaxDbm{-40};    // kScaleMaxLowDbm..kScaleMaxHighDbm

        bool   peakHold{false};
        QColor peakColor;           // invalid = the theme's peak hold colour
        int    peakDecayDbPerSec{10}; // 0-60, 0 = peaks never fall

        bool operator==(const Display&) const = default;
    };

    static bool hasDisplay();       // false until display settings are first saved
    static Display display();       // every field validated; defaults where absent
    static void setDisplay(const Display& d);

    // The settings window's place, as CanonWindow writes it. Setting it does not
    // write to disk; the window commits when it hides.
    static QString windowGeometry();
    static void setWindowGeometry(const QString& geometry);

    // Total displayed span in kHz: 6.0 (±3 kHz), 10.0 (±5 kHz) or 20.0 (±10 kHz).
    // Anything else in the store falls back to the ±5 kHz default, so a
    // hand-edited value can never reach "display pan set … bandwidth=".
    static double spanKHz();     // default 10.0
    static void setSpanKHz(double kHz);

    // The one legal set of spans, shared by the settings validator and the
    // applet's context menu so they cannot drift apart.
    static constexpr double kSpanCloseKHz  = 6.0;    // ±3 kHz
    static constexpr double kSpanNarrowKHz = 10.0;   // ±5 kHz
    static constexpr double kSpanWideKHz   = 20.0;   // ±10 kHz

private:
    static QJsonObject readObj();
    static void store(const QJsonObject& o);   // in memory
    static void write(const QJsonObject& o);   // and committed
};

} // namespace AetherSDR
