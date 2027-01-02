#pragma once

#include <QProxyStyle>

#include <memory>

class QPalette;

namespace AetherSDR {

class PlasmaArtwork;

// A Qt style that draws standard controls from a KDE theme's artwork
// (RFC #8394): push buttons, text fields, drop-downs, sliders, checkboxes and
// radio buttons. Fusion draws anything the theme has no artwork for.
//
// A widget with its own stylesheet ignores this for the parts it styles.
// QWidget::setStyle() does not reach child widgets; use apply().
class PlasmaStyle final : public QProxyStyle {
public:
    explicit PlasmaStyle(std::shared_ptr<PlasmaArtwork> artwork);

    // Gives `root` and everything in it this style and the theme's palette.
    void apply(QWidget* root);

    QPalette themePalette() const;

    void drawPrimitive(PrimitiveElement element, const QStyleOption* option,
                       QPainter* painter, const QWidget* widget) const override;
    void drawControl(ControlElement element, const QStyleOption* option,
                     QPainter* painter, const QWidget* widget) const override;
    void drawComplexControl(ComplexControl control, const QStyleOptionComplex* option,
                            QPainter* painter, const QWidget* widget) const override;
    int pixelMetric(PixelMetric metric, const QStyleOption* option,
                    const QWidget* widget) const override;
    int styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget,
                  QStyleHintReturn* result) const override;

private:
    bool drawButtonFrame(const QStyleOption* option, QPainter* painter,
                         const QRect& rect) const;
    bool drawFieldFrame(const QStyleOption* option, QPainter* painter) const;
    bool drawSlider(const QStyleOptionComplex* option, QPainter* painter,
                    const QWidget* widget) const;
    void drawCentered(QPainter* painter, const QString& image, const QString& element,
                      const QPoint& center, int maxSide = 0) const;

    std::shared_ptr<PlasmaArtwork> m_artwork;
};

} // namespace AetherSDR
