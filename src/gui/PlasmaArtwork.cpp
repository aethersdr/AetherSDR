#include "PlasmaArtwork.h"

#include <QElapsedTimer>
#include <QGraphicsBlurEffect>
#include <QGraphicsPixmapItem>
#include <QGraphicsScene>
#include <QPainter>
#include <QRegularExpression>
#include <QSvgRenderer>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace AetherSDR {
namespace {

constexpr int kCacheKilobytes = 32 * 1024;
constexpr double kMaxElementSide = 4096.0;
constexpr int kMaxPixels = 8192;
constexpr int kBlurShrink = 4;
constexpr qreal kBlurRadius = 8.0;   // in shrunken pixels

QString part(const QString& prefix, const char* name)
{
    const QString suffix = QString::fromLatin1(name);
    return prefix.isEmpty() ? suffix : prefix + QLatin1Char('-') + suffix;
}

// Blurs a quarter-size copy, which costs a sixteenth and looks the same.
QPixmap blurred(const QPixmap& source)
{
    QPixmap small = source.scaled(source.size() / kBlurShrink, Qt::IgnoreAspectRatio,
                                  Qt::SmoothTransformation);
    small.setDevicePixelRatio(1.0);
    QGraphicsScene scene;
    QGraphicsPixmapItem* item = scene.addPixmap(small);
    auto* effect = new QGraphicsBlurEffect;
    effect->setBlurRadius(kBlurRadius);
    effect->setBlurHints(QGraphicsBlurEffect::QualityHint);
    item->setGraphicsEffect(effect);
    QPixmap soft = small;   // the unblurred copy shows where the edges fade
    QPainter painter(&soft);
    scene.render(&painter, QRectF(small.rect()), QRectF(small.rect()));
    painter.end();
    return soft;
}

} // namespace

PlasmaArtwork::PlasmaArtwork(PlasmaThemePackage theme)
    : m_theme(std::move(theme)), m_cache(kCacheKilobytes)
{
}

PlasmaArtwork::~PlasmaArtwork() = default;

// Plasma fills in a theme's own colors by replacing the "current-color-scheme"
// stylesheet inside each image. Without it, buttons drawn for the theme's dark
// background come out in the near-white of the artist's editor.
QByteArray PlasmaArtwork::recolored(const QByteArray& svg) const
{
    struct Class { const char* name; const char* set; const char* role; };
    static constexpr std::array classes{
        Class{"Text", "Window", "ForegroundNormal"},
        Class{"Background", "Window", "BackgroundNormal"},
        Class{"Highlight", "Selection", "BackgroundNormal"},
        Class{"HighlightedText", "Selection", "ForegroundNormal"},
        Class{"PositiveText", "Window", "ForegroundPositive"},
        Class{"NeutralText", "Window", "ForegroundNeutral"},
        Class{"NegativeText", "Window", "ForegroundNegative"},
        Class{"ViewText", "View", "ForegroundNormal"},
        Class{"ViewBackground", "View", "BackgroundNormal"},
        Class{"ViewHover", "View", "DecorationHover"},
        Class{"ViewFocus", "View", "DecorationFocus"},
        Class{"ButtonText", "Button", "ForegroundNormal"},
        Class{"ButtonBackground", "Button", "BackgroundNormal"},
        Class{"ButtonHover", "Button", "DecorationHover"},
        Class{"ButtonFocus", "Button", "DecorationFocus"},
    };
    QString css;
    QStringList translucent;
    for (const Class& c : classes) {
        const QColor color = m_theme.colors().translucentColor(QLatin1String(c.set),
                                                               QLatin1String(c.role));
        if (color.alpha() < 255) {
            translucent.append(QLatin1String(c.name));
        }
        // Qt SVG can't read a color with opacity in it.
        css += QStringLiteral(".ColorScheme-%1{color:%2;stop-color:%2;%3}")
                   .arg(QLatin1String(c.name), color.name(),
                        color.alpha() == 255
                            ? QString()
                            : QStringLiteral("fill-opacity:%1;").arg(color.alphaF()));
    }
    // Editors leave copies of the stylesheet behind, and a later copy would win.
    static const QRegularExpression oldRules(
        QStringLiteral("\\.ColorScheme-[\\w-]+\\s*\\{[^}]*\\}"));
    static const QRegularExpression root(QStringLiteral("<svg\\b[^>]*>"));
    QString text = QString::fromUtf8(svg);
    if (!text.contains(QLatin1String("current-color-scheme"))) {
        return svg;
    }
    text.remove(oldRules);
    for (const QString& name : std::as_const(translucent)) {
        // A shape's own fill-opacity would win over the one in our sheet.
        const QRegularExpression shape(
            QStringLiteral("<[^<>]*\\bclass=\"ColorScheme-%1\"[^<>]*>").arg(name));
        static const QRegularExpression ownOpacity(
            QStringLiteral("(?<![\\w-])fill-opacity\\s*:[^;\"]*;?"));
        qsizetype from = 0;
        for (auto m = shape.match(text); m.hasMatch(); m = shape.match(text, from)) {
            const QString tag = m.captured().remove(ownOpacity);
            text.replace(m.capturedStart(), m.capturedLength(), tag);
            from = m.capturedStart() + tag.size();
        }
    }
    const QRegularExpressionMatch match = root.match(text);
    text.insert(match.capturedEnd(), QLatin1String("<style type=\"text/css\">") + css
                                         + QLatin1String("</style>"));
    return text.toUtf8();
}

QSvgRenderer* PlasmaArtwork::renderer(const QString& image) const
{
    const auto known = m_renderers.constFind(image);
    if (known != m_renderers.constEnd()) {
        return known.value().get();
    }
    std::shared_ptr<QSvgRenderer> made;
    const auto svg = m_theme.artwork().constFind(image);
    if (svg != m_theme.artwork().constEnd()) {
        made = std::make_shared<QSvgRenderer>(recolored(svg.value()));
        if (!made->isValid()) {
            made.reset();
        }
    }
    m_renderers.insert(image, made);
    return made.get();
}

QSizeF PlasmaArtwork::elementSize(const QString& image, const QString& element) const
{
    QSvgRenderer* svg = renderer(image);
    if (!svg || !svg->elementExists(element)) {
        return {};
    }
    const QRectF bounds = svg->transformForElement(element).mapRect(
        svg->boundsOnElement(element));
    if (!std::isfinite(bounds.width()) || !std::isfinite(bounds.height())
        || bounds.width() > kMaxElementSide || bounds.height() > kMaxElementSide) {
        return {};
    }
    return bounds.size();
}

bool PlasmaArtwork::hasElement(const QString& image, const QString& element) const
{
    return !elementSize(image, element).isEmpty();
}

bool PlasmaArtwork::hasFrame(const QString& image, const QString& prefix) const
{
    // A shadow may leave its center out.
    return hasElement(image, part(prefix, "center"))
        || hasElement(image, part(prefix, "topleft"));
}

QMarginsF PlasmaArtwork::frameMargins(const QString& image, const QString& prefix) const
{
    return {elementSize(image, part(prefix, "left")).width(),
            elementSize(image, part(prefix, "top")).height(),
            elementSize(image, part(prefix, "right")).width(),
            elementSize(image, part(prefix, "bottom")).height()};
}

// Each element gets its own pixmap. Drawing several straight onto one painter
// compounds their transforms.
QPixmap PlasmaArtwork::render(const QString& image, const QString& element,
                              const QSize& pixels) const
{
    QPixmap pixmap(pixels);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    renderer(image)->render(&painter, element, QRectF(QPointF(), QSizeF(pixels)));
    return pixmap;
}

bool PlasmaArtwork::drawElement(QPainter* painter, const QString& image,
                                const QString& element, const QRect& rect)
{
    if (rect.isEmpty() || !hasElement(image, element)) {
        return false;
    }
    const qreal scale = painter->device()->devicePixelRatioF();
    const QSize pixels = (QSizeF(rect.size()) * scale).toSize();
    if (pixels.width() > kMaxPixels || pixels.height() > kMaxPixels) {
        return false;
    }
    const QString key = QStringLiteral("e|%1|%2|%3x%4")
        .arg(image, element).arg(pixels.width()).arg(pixels.height());
    if (const QPixmap* hit = m_cache.object(key)) {
        painter->drawPixmap(rect, *hit);
        return true;
    }
    QElapsedTimer timer;
    timer.start();
    const QPixmap pixmap = render(image, element, pixels);
    m_renderNs += timer.nsecsElapsed();
    ++m_rendered;
    painter->drawPixmap(rect, pixmap);
    m_cache.insert(key, new QPixmap(pixmap),
                   qMax(1, pixels.width() * pixels.height() * 4 / 1024));
    return true;
}

bool PlasmaArtwork::drawFrame(QPainter* painter, const QString& image,
                              const QString& prefix, const QRect& rect)
{
    if (rect.isEmpty() || !hasFrame(image, prefix)) {
        return false;
    }
    const qreal scale = painter->device()->devicePixelRatioF();
    const QSize pixels = (QSizeF(rect.size()) * scale).toSize();
    if (pixels.width() > kMaxPixels || pixels.height() > kMaxPixels) {
        return false;
    }
    const QString key = QStringLiteral("f|%1|%2|%3x%4@%5")
        .arg(image, prefix).arg(pixels.width()).arg(pixels.height()).arg(scale);
    if (const QPixmap* hit = m_cache.object(key)) {
        painter->drawPixmap(rect, *hit);
        return true;
    }

    QElapsedTimer timer;
    timer.start();
    // Whole device pixels, so neighbouring pieces meet without a seam. A frame
    // smaller than its own corners shares the space between them.
    const QMarginsF margins = frameMargins(image, prefix) * scale;
    const auto split = [](double first, double last, int length) {
        const double fit = first + last > length ? length / (first + last) : 1.0;
        const int a = qRound(first * fit);
        return std::pair{a, qMin(qRound(last * fit), length - a)};
    };
    const auto [left, right] = split(margins.left(), margins.right(), pixels.width());
    const auto [top, bottom] = split(margins.top(), margins.bottom(), pixels.height());
    const int middleW = pixels.width() - left - right;
    const int middleH = pixels.height() - top - bottom;

    QSvgRenderer* svg = renderer(image);
    const auto hint = [&](const char* name) {
        return svg->elementExists(QString::fromLatin1(name))
            || svg->elementExists(part(prefix, name));
    };
    const bool stretchBorders = hint("hint-stretch-borders");
    const bool tileCenter = hint("hint-tile-center");

    QPixmap frame(pixels);
    frame.fill(Qt::transparent);
    {
        QPainter p(&frame);
        const auto piece = [&](const char* name, const QRect& target, bool tileX, bool tileY) {
            const QString element = part(prefix, name);
            if (target.isEmpty() || !hasElement(image, element)) {
                return;
            }
            QSize size = target.size();
            const QSizeF natural = elementSize(image, element) * scale;
            if (tileX) {
                size.setWidth(std::clamp(qRound(natural.width()), 1, size.width()));
            }
            if (tileY) {
                size.setHeight(std::clamp(qRound(natural.height()), 1, size.height()));
            }
            p.drawTiledPixmap(target, render(image, element, size));
        };
        const int x2 = left + middleW;
        const int y2 = top + middleH;
        piece("center", {left, top, middleW, middleH}, tileCenter, tileCenter);
        piece("top", {left, 0, middleW, top}, !stretchBorders, false);
        piece("bottom", {left, y2, middleW, bottom}, !stretchBorders, false);
        piece("left", {0, top, left, middleH}, false, !stretchBorders);
        piece("right", {x2, top, right, middleH}, false, !stretchBorders);
        piece("topleft", {0, 0, left, top}, false, false);
        piece("topright", {x2, 0, right, top}, false, false);
        piece("bottomleft", {0, y2, left, bottom}, false, false);
        piece("bottomright", {x2, y2, right, bottom}, false, false);
    }
    m_renderNs += timer.nsecsElapsed();
    ++m_rendered;
    painter->drawPixmap(rect, frame);
    m_cache.insert(key, new QPixmap(frame),
                   qMax(1, pixels.width() * pixels.height() * 4 / 1024));
    return true;
}

void PlasmaArtwork::drawShape(QPainter* painter, const QString& image, const QString& name,
                              bool isFrame, const QRect& rect, const QColor& fill,
                              const QColor& edge)
{
    const qreal scale = painter->device()->devicePixelRatioF();
    const QSize pixels = (QSizeF(rect.size()) * scale).toSize();
    if (pixels.isEmpty() || pixels.width() > kMaxPixels || pixels.height() > kMaxPixels
        || (!fill.isValid() && !edge.isValid())) {
        return;
    }
    const QString key = QStringLiteral("s|%1|%2|%3x%4@%5|%6|%7")
        .arg(image, name).arg(pixels.width()).arg(pixels.height()).arg(scale)
        .arg(fill.isValid() ? fill.name(QColor::HexArgb) : QString(),
             edge.isValid() ? edge.name(QColor::HexArgb) : QString());
    if (const QPixmap* hit = m_cache.object(key)) {
        painter->drawPixmap(rect, *hit);
        return;
    }

    QPixmap drawn(pixels);
    drawn.setDevicePixelRatio(scale);
    drawn.fill(Qt::transparent);
    {
        QPainter p(&drawn);
        const QRect local(QPoint(), rect.size());
        isFrame ? drawFrame(&p, image, name, local) : drawElement(&p, image, name, local);
    }
    QImage art = drawn.toImage().convertToFormat(QImage::Format_ARGB32);
    art.setDevicePixelRatio(1.0);
    // Glass is thin everywhere and a shadow is thinner than what casts it, so
    // the shape is whatever is about as solid as the middle, or the solidest part.
    int solid = qAlpha(art.pixel(art.width() / 2, art.height() / 2));
    if (!isFrame) {
        for (int y = 0; y < art.height(); ++y) {
            for (int x = 0; x < art.width(); ++x) {
                solid = qMax(solid, qAlpha(art.pixel(x, y)));
            }
        }
    }
    constexpr int kAlmostClear = 12;
    if (solid < kAlmostClear) {   // only a border: take a plain rounded box
        art.fill(Qt::transparent);
        QPainter p(&art);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(Qt::black);
        p.drawRoundedRect(art.rect(), 4 * scale, 4 * scale);
        p.end();
        solid = 255;
    }
    const auto inside = [&art, solid](int x, int y) {
        if (!art.valid(x, y)) {
            return 0.0;
        }
        return std::clamp((qAlpha(art.pixel(x, y)) / double(solid) - 0.5) * 2.0, 0.0, 1.0);
    };
    const int line = qMax(1, qRound(scale));
    QImage shape(pixels, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < shape.height(); ++y) {
        for (int x = 0; x < shape.width(); ++x) {
            const double whole = inside(x, y);
            const double core = std::min({whole, inside(x - line, y), inside(x + line, y),
                                          inside(x, y - line), inside(x, y + line)});
            const double rim = edge.isValid() ? whole - core : 0.0;
            const double body = fill.isValid() ? (whole - rim) * fill.alphaF() : 0.0;
            const auto mixed = [&](double a, double b) {
                return qRound((b * body + a * rim) * 255.0);
            };
            shape.setPixel(x, y, qRgba(mixed(edge.redF(), fill.redF()),
                                       mixed(edge.greenF(), fill.greenF()),
                                       mixed(edge.blueF(), fill.blueF()), mixed(1.0, 1.0)));
        }
    }
    auto* result = new QPixmap(QPixmap::fromImage(shape));
    painter->drawPixmap(rect, *result);
    m_cache.insert(key, result, qMax(1, pixels.width() * pixels.height() * 4 / 1024));
}

// `variant` is the folder Plasma uses with blur ("translucent") or without
// see-through panels ("solid"). Many themes have only the plain image.
QString PlasmaArtwork::variantOf(const QString& plain, const QString& variant) const
{
    const QString image = variant + QLatin1Char('/') + plain;
    return hasFrame(image, QString()) ? image : plain;
}

QString PlasmaArtwork::panelImage(const QString& variant) const
{
    return variantOf(QStringLiteral("dialogs/background"), variant);
}

bool PlasmaArtwork::hasPanel() const
{
    return hasFrame(panelImage(QStringLiteral("translucent")), QString());
}

QPixmap PlasmaArtwork::panelShape(const QSize& size, qreal scale)
{
    const QString image = panelImage(QStringLiteral("translucent"));
    const QString mask = QStringLiteral("mask");
    const QRect area(QPoint(), size);
    QPixmap shape((QSizeF(size) * scale).toSize());
    shape.setDevicePixelRatio(scale);
    shape.fill(Qt::transparent);
    QPainter painter(&shape);
    if (hasFrame(image, mask)) {
        drawFrame(&painter, image, mask, area);
    } else {
        // Round, as the guide's own windows are.
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(Qt::black);
        painter.drawRoundedRect(area, 16, 16);
    }
    return shape;
}

qreal PlasmaArtwork::transparencyOf(const QString& image, const QString& prefix) const
{
    const QString center = part(prefix, "center");
    if (!hasElement(image, center)) {
        return 0.0;
    }
    const QSize sample(8, 8);
    return 1.0 - render(image, center, sample).toImage().pixelColor(4, 4).alphaF();
}

qreal PlasmaArtwork::panelTransparency() const
{
    return transparencyOf(panelImage(QStringLiteral("translucent")), QString());
}

// A theme may draw the taskbar once, or once for each edge of the screen.
QString PlasmaArtwork::barPrefix(const QString& image, Qt::Edge edge) const
{
    const QString side = edge == Qt::TopEdge ? QStringLiteral("north") : QStringLiteral("south");
    return hasElement(image, part(side, "center")) ? side : QString();
}

QString PlasmaArtwork::barImage(const QString& variant, Qt::Edge edge) const
{
    const QString plain = QStringLiteral("widgets/panel-background");
    for (const QString& image : {variant + QLatin1Char('/') + plain, plain}) {
        if (hasElement(image, part(barPrefix(image, edge), "center"))) {
            return image;
        }
    }
    return {};
}

bool PlasmaArtwork::hasBar(Qt::Edge edge) const
{
    return !barImage(QStringLiteral("translucent"), edge).isEmpty();
}

void PlasmaArtwork::drawBar(QPainter* painter, const QRect& rect, Qt::Edge edge,
                            qreal transparency)
{
    const auto draw = [&](QPainter* on, const QString& image, const QRect& area) {
        const QString prefix = barPrefix(image, edge);
        // The borders along the window's own edges fall outside the bar.
        QMargins outside = frameMargins(image, prefix).toMargins();
        edge == Qt::TopEdge ? outside.setBottom(0) : outside.setTop(0);
        on->save();
        on->setClipRect(area);
        drawFrame(on, image, prefix, area.marginsAdded(outside));
        on->restore();
    };
    const QString glass = barImage(QStringLiteral("translucent"), edge);
    const qreal own = panelTransparency();
    const qreal before = painter->opacity();
    if (transparency >= own) {
        painter->setOpacity(before * (own < 1.0 ? (1.0 - transparency) / (1.0 - own) : 1.0));
        draw(painter, glass, rect);
    } else {
        draw(painter, glass, rect);
        const qreal scale = painter->device()->devicePixelRatioF();
        QPixmap cover((QSizeF(rect.size()) * scale).toSize());
        cover.setDevicePixelRatio(scale);
        cover.fill(m_theme.colors().color(QStringLiteral("Window"),
                                          QStringLiteral("BackgroundNormal")));
        QPainter over(&cover);
        draw(&over, barImage(QStringLiteral("solid"), edge), QRect(QPoint(), rect.size()));
        over.end();
        painter->setOpacity(before * (own - transparency) / own);
        painter->drawPixmap(rect, cover);
    }
    painter->setOpacity(before);
}

void PlasmaArtwork::drawPanel(QPainter* painter, const QRect& rect, const QPixmap& behind,
                              qreal transparency)
{
    const QString glass = panelImage(QStringLiteral("translucent"));
    const QString shadow = QStringLiteral("shadow");
    if (!behind.isNull() && hasFrame(glass, shadow)) {
        const auto reach = [&](const char* side) {
            return elementSize(glass, QStringLiteral("shadow-hint-%1-margin")
                                          .arg(QLatin1String(side)));
        };
        const QMarginsF margins(reach("left").width(), reach("top").height(),
                                reach("right").width(), reach("bottom").height());
        drawFrame(painter, glass, shadow,
                  rect.marginsAdded((margins.isNull() ? frameMargins(glass, shadow)
                                                      : margins).toMargins()));
    }

    const qreal scale = painter->device()->devicePixelRatioF();
    const QRect local(QPoint(), rect.size());
    // What lies under the panel's artwork, cut to the panel's own shape.
    const auto cutOut = [&](const QString& image, const auto& fill) {
        QPixmap base((QSizeF(rect.size()) * scale).toSize());
        base.setDevicePixelRatio(scale);
        base.fill(Qt::transparent);   // gives the pixmap an alpha channel
        QPainter cut(&base);
        fill(&cut);
        cut.setCompositionMode(QPainter::CompositionMode_DestinationIn);
        drawFrame(&cut, image, QStringLiteral("mask"), local);
        return base;
    };

    if (!behind.isNull()) {
        painter->drawPixmap(rect, cutOut(glass, [&](QPainter* cut) {
            cut->setRenderHint(QPainter::SmoothPixmapTransform);
            cut->drawPixmap(QRect(-rect.topLeft(), behind.deviceIndependentSize().toSize()),
                            blurred(behind));
        }));
    }

    const qreal own = panelTransparency();
    const qreal before = painter->opacity();
    if (transparency >= own) {
        // Clearer than the theme made it: fade its artwork.
        painter->setOpacity(before * (own < 1.0 ? (1.0 - transparency) / (1.0 - own) : 1.0));
        drawFrame(painter, glass, QString(), rect);
    } else {
        // More solid: lay the theme's solid panel over its glass.
        drawFrame(painter, glass, QString(), rect);
        const QString solid = panelImage(QStringLiteral("solid"));
        QPixmap cover = cutOut(solid, [&](QPainter* cut) {
            cut->fillRect(local, m_theme.colors().color(QStringLiteral("Window"),
                                                        QStringLiteral("BackgroundNormal")));
        });
        QPainter over(&cover);
        drawFrame(&over, solid, QString(), local);
        over.end();
        painter->setOpacity(before * (own - transparency) / own);
        painter->drawPixmap(rect, cover);
    }
    painter->setOpacity(before);
}

} // namespace AetherSDR
