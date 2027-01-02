#pragma once

#include "PlasmaSheet.h"

#include <QColor>
#include <QHash>
#include <QList>
#include <QProxyStyle>
#include <QRect>

#include <functional>
#include <memory>

class QPalette;

namespace AetherSDR {

class PlasmaArtwork;

// A Qt style that draws standard controls from a KDE theme's artwork
// (RFC #8394): buttons, text and number fields, drop-downs, sliders, checkboxes,
// radio buttons, scroll bars, tabs and progress bars. Fusion draws anything the
// theme has no artwork for.
//
// Themes are not drawn with docs/a11y.md in mind. Where an edge, a state or a
// label can't be told apart from the artwork behind it, this adds an outline or
// changes the label's color. It measures the artwork as it is drawn.
//
// The application uses it through PlasmaControls. A single window can use it
// through apply(): QWidget::setStyle() does not reach child widgets.
class PlasmaStyle final : public QProxyStyle {
public:
    // Without artwork this is plain Fusion.
    explicit PlasmaStyle(std::shared_ptr<PlasmaArtwork> artwork = nullptr);

    // Widgets still need a new stylesheet, or a repaint, to show the change.
    // A new style object instead would make Qt restyle every widget twice.
    // `backdrop`: colors controls may sit on besides the theme's own.
    void setArtwork(std::shared_ptr<PlasmaArtwork> artwork, const QList<QColor>& backdrop = {});
    PlasmaArtwork* artwork() const { return m_artwork.get(); }

    // Gives `root` and everything in it this style and the theme's palette.
    void apply(QWidget* root);

    QPalette themePalette() const;

    bool hasArtwork(PlasmaControl control) const;

    // `ink`, or the nearest color to it that can be read on a text field.
    QColor fieldInk(const QColor& ink) const;

    void drawPrimitive(PrimitiveElement element, const QStyleOption* option,
                       QPainter* painter, const QWidget* widget) const override;
    void drawControl(ControlElement element, const QStyleOption* option,
                     QPainter* painter, const QWidget* widget) const override;
    void drawComplexControl(ComplexControl control, const QStyleOptionComplex* option,
                            QPainter* painter, const QWidget* widget) const override;
    int pixelMetric(PixelMetric metric, const QStyleOption* option,
                    const QWidget* widget) const override;
    QRect subControlRect(ComplexControl control, const QStyleOptionComplex* option,
                         SubControl part, const QWidget* widget) const override;
    QSize sizeFromContents(ContentsType type, const QStyleOption* option, const QSize& size,
                           const QWidget* widget) const override;
    void drawItemText(QPainter* painter, const QRect& rect, int flags, const QPalette& palette,
                      bool enabled, const QString& text,
                      QPalette::ColorRole role) const override;
    int styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget,
                  QStyleHintReturn* result) const override;

private:
    using Draw = std::function<void(QPainter*, const QRect&)>;

    QColor window() const;
    const QList<QColor>& grounds() const;
    QColor text() const;
    QColor accent() const;
    QColor edge() const;
    QColor themeColor(const char* set, const char* role) const;

    // How far `after` stands out from `before`, as a contrast ratio. Both are
    // drawn over each of the grounds, and the clearest pixels count.
    double difference(const QString& key, const QSize& size, const Draw& before,
                      const Draw& after) const;
    bool standsOut(const QString& key, const QSize& size, const Draw& before,
                   const Draw& after) const;
    // The darkest and the lightest color in the middle of `draw`.
    QList<QColor> surfaces(const QString& key, const Draw& draw) const;

    Draw frame(const QString& image, const QString& prefix) const;
    // A button's `face` with the hover and focus overlays `option` asks for.
    // overlayKey() names those, for a measurement that depends on them.
    Draw buttonFace(const QString& face, const QStyleOption* option) const;
    static QString overlayKey(const QStyleOption* option);
    bool drawButtonFrame(const QStyleOption* option, QPainter* painter, const QRect& rect) const;
    bool drawFieldFrame(const QStyleOption* option, QPainter* painter) const;
    bool drawSlider(const QStyleOptionComplex* option, QPainter* painter,
                    const QWidget* widget) const;
    bool drawSpinBox(const QStyleOptionComplex* option, QPainter* painter,
                     const QWidget* widget) const;
    bool drawToolButton(const QStyleOptionComplex* option, QPainter* painter,
                        const QWidget* widget) const;
    bool drawScrollPart(ControlElement element, const QStyleOption* option,
                        QPainter* painter) const;
    bool drawTab(const QStyleOption* option, QPainter* painter) const;
    bool drawProgress(ControlElement element, const QStyleOption* option,
                      QPainter* painter) const;
    void drawArrow(QPainter* painter, const QString& direction, const QPoint& center,
                   const QColor& color, int side) const;
    void drawCentered(QPainter* painter, const QString& image, const QString& element,
                      const QPoint& center, int maxSide = 0) const;
    static QColor veilFor(const QList<QColor>& ground);
    // Remembers what a label is about to be drawn on.
    void setGround(const QRect& rect, const QList<QColor>& colors) const;

    std::shared_ptr<PlasmaArtwork> m_artwork;
    QList<QColor> m_backdrop;
    mutable QHash<QString, double> m_differences;
    mutable QHash<QString, QList<QColor>> m_surfaces;
    mutable QList<QColor> m_grounds;
    mutable QRect m_groundRect;
    mutable QList<QColor> m_ground;
};

} // namespace AetherSDR
