#pragma once

#include "core/PlasmaThemePackage.h"

#include <QCache>
#include <QHash>
#include <QMarginsF>
#include <QPixmap>
#include <QRect>
#include <QSizeF>
#include <QString>

#include <memory>

class QPainter;
class QSvgRenderer;

namespace AetherSDR {

// Draws a KDE theme's SVG artwork (RFC #8394). Each image holds many elements
// by name; a frame is nine of them: a center, four sides and four corners,
// named "<prefix>-center", "<prefix>-topleft" and so on.
//
// SVG is rendered once per element, size and display scale, then reused as a
// pixmap. GUI thread only. Never use this in the spectrum or meter paint path.
class PlasmaArtwork {
public:
    explicit PlasmaArtwork(PlasmaThemePackage theme);
    ~PlasmaArtwork();

    const PlasmaThemePackage& theme() const { return m_theme; }

    bool hasElement(const QString& image, const QString& element) const;
    bool hasFrame(const QString& image, const QString& prefix) const;
    QSizeF elementSize(const QString& image, const QString& element) const;
    QMarginsF frameMargins(const QString& image, const QString& prefix) const;

    // Both return false, drawing nothing, when the theme has no such artwork.
    bool drawFrame(QPainter* painter, const QString& image, const QString& prefix,
                   const QRect& rect);
    bool drawElement(QPainter* painter, const QString& image, const QString& element,
                     const QRect& rect);

    // The outline of a frame, or of a single element, filled with `fill` and edged
    // with `edge`. Either may be an invalid color, for none. For a state that the
    // theme's own artwork can't show, such as transmit.
    void drawShape(QPainter* painter, const QString& image, const QString& name, bool isFrame,
                   const QRect& rect, const QColor& fill, const QColor& edge);

    // The theme's window panel with its shadow. `behind` covers the painter's
    // whole area; the panel shows it blurred, the way Plasma's blur effect does.
    // `transparency` runs from 0, solid, to 1, clear. At panelTransparency() the
    // panel looks as the theme made it. Too slow for every frame: keep the result.
    void drawPanel(QPainter* painter, const QRect& rect, const QPixmap& behind,
                   qreal transparency);

    // `behind` may be null: the panel then stays see-through.
    bool hasPanel() const;
    // Opaque where a panel of this size is, clear outside its corners.
    QPixmap panelShape(const QSize& size, qreal scale);

    // The theme's own choice: how much its panel lets through, 0 to 1.
    qreal panelTransparency() const;

    // A bar along the window's top or bottom edge, drawn as the theme's taskbar:
    // with a border only where it meets the rest of the window. `transparency` is
    // on the panel's scale, so at panelTransparency() the bar looks as the theme
    // made it.
    bool hasBar(Qt::Edge edge) const;
    void drawBar(QPainter* painter, const QRect& rect, Qt::Edge edge, qreal transparency);

    // For the prototype's speed readout.
    int renderedCount() const { return m_rendered; }
    qint64 renderNanoseconds() const { return m_renderNs; }

private:
    QString panelImage(const QString& variant) const;
    QString variantOf(const QString& plain, const QString& variant) const;
    // The bar's image for `variant`, or an empty string, and the prefix to draw it with.
    QString barImage(const QString& variant, Qt::Edge edge) const;
    QString barPrefix(const QString& image, Qt::Edge edge) const;
    qreal transparencyOf(const QString& image, const QString& prefix) const;
    QSvgRenderer* renderer(const QString& image) const;
    QByteArray recolored(const QByteArray& svg) const;
    QPixmap render(const QString& image, const QString& element, const QSize& pixels) const;

    PlasmaThemePackage m_theme;
    mutable QHash<QString, std::shared_ptr<QSvgRenderer>> m_renderers;
    QCache<QString, QPixmap> m_cache;
    int m_rendered{0};
    qint64 m_renderNs{0};
};

} // namespace AetherSDR
