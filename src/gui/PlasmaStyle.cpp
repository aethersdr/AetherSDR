#include "PlasmaStyle.h"

#include "PlasmaArtwork.h"
#include "core/ColorContrast.h"
#include "core/KdeThemeDocument.h"

#include <QImage>
#include <QPainter>
#include <QPalette>
#include <QStyleFactory>
#include <QStyleOption>
#include <QTabBar>
#include <QWidget>

#include <algorithm>
#include <utility>
#include <vector>

namespace AetherSDR {
namespace {

const QString kButton = QStringLiteral("widgets/button");
const QString kField = QStringLiteral("widgets/lineedit");
const QString kSlider = QStringLiteral("widgets/slider");
const QString kCheck = QStringLiteral("widgets/checkmarks");
const QString kRadio = QStringLiteral("widgets/radiobutton");
const QString kArrows = QStringLiteral("widgets/arrows");
const QString kScroll = QStringLiteral("widgets/scrollbar");
const QString kTabs = QStringLiteral("widgets/tabbar");
const QString kBar = QStringLiteral("widgets/bar_meter_horizontal");
const QString kNormal = QStringLiteral("normal");
const QString kPressed = QStringLiteral("pressed");
const QString kHover = QStringLiteral("hover");
const QString kFocus = QStringLiteral("focus");

constexpr int kIndicatorSide = 16;
constexpr int kGrooveThickness = 6;
constexpr int kArrowWidth = 16;
constexpr int kScrollBarWidth = 12;
constexpr int kMinScrollHandle = 34;
constexpr qreal kDisabledOpacity = 0.45;
// docs/a11y.md asks for 4.5 and 3. The rest covers rounding.
constexpr double kTextContrast = 4.55;
constexpr double kShapeContrast = 3.05;

class DisabledFade {
public:
    DisabledFade(QPainter* painter, const QStyleOption* option)
        : m_painter(painter), m_before(painter->opacity())
    {
        if (!(option->state & QStyle::State_Enabled)) {
            painter->setOpacity(m_before * kDisabledOpacity);
        }
    }
    ~DisabledFade() { m_painter->setOpacity(m_before); }
    Q_DISABLE_COPY_MOVE(DisabledFade)

private:
    QPainter* m_painter;
    qreal m_before;
};

bool isHovered(const QStyleOption* option)
{
    return (option->state & QStyle::State_Enabled)
        && (option->state & QStyle::State_MouseOver);
}

// A color with a meaning that a stylesheet of ours asks for (PlasmaSheet.h).
QColor tintOf(const QStyleOption* option)
{
    QColor color = option->palette.color(QPalette::AlternateBase);
    if (color.alpha() != kPlasmaTintAlpha) {
        return {};
    }
    color.setAlpha(255);
    return color;
}

} // namespace

PlasmaStyle::PlasmaStyle(std::shared_ptr<PlasmaArtwork> artwork)
    : QProxyStyle(QStyleFactory::create(QStringLiteral("Fusion"))),
      m_artwork(std::move(artwork))
{
}

void PlasmaStyle::setArtwork(std::shared_ptr<PlasmaArtwork> artwork, const QList<QColor>& backdrop)
{
    m_backdrop = backdrop;
    m_artwork = std::move(artwork);
    m_differences.clear();
    m_surfaces.clear();
    m_grounds.clear();
    m_ground.clear();
}

QPalette PlasmaStyle::themePalette() const
{
    const PlasmaColorScheme& colors = m_artwork->theme().colors();
    const auto color = [&colors](const char* set, const char* role) {
        return colors.color(QString::fromLatin1(set), QString::fromLatin1(role));
    };
    QPalette palette;
    palette.setColor(QPalette::Window, color("Window", "BackgroundNormal"));
    palette.setColor(QPalette::WindowText, color("Window", "ForegroundNormal"));
    palette.setColor(QPalette::Base, color("View", "BackgroundNormal"));
    palette.setColor(QPalette::AlternateBase, color("View", "BackgroundAlternate"));
    palette.setColor(QPalette::Text, color("View", "ForegroundNormal"));
    palette.setColor(QPalette::PlaceholderText, color("View", "ForegroundInactive"));
    palette.setColor(QPalette::Button, color("Button", "BackgroundNormal"));
    palette.setColor(QPalette::ButtonText, color("Button", "ForegroundNormal"));
    palette.setColor(QPalette::Highlight, color("Selection", "BackgroundNormal"));
    palette.setColor(QPalette::HighlightedText, color("Selection", "ForegroundNormal"));
    palette.setColor(QPalette::Link, color("View", "ForegroundLink"));
    palette.setColor(QPalette::ToolTipBase, color("Tooltip", "BackgroundNormal"));
    palette.setColor(QPalette::ToolTipText, color("Tooltip", "ForegroundNormal"));
    for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText}) {
        QColor faded = palette.color(QPalette::Active, role);
        faded.setAlphaF(kDisabledOpacity);
        palette.setColor(QPalette::Disabled, role, faded);
    }
    return palette;
}

void PlasmaStyle::apply(QWidget* root)
{
    const QPalette palette = themePalette();
    root->setPalette(palette);
    root->setStyle(this);
    for (QWidget* child : root->findChildren<QWidget*>()) {
        child->setStyle(this);
    }
}

void PlasmaStyle::drawCentered(QPainter* painter, const QString& image,
                               const QString& element, const QPoint& center,
                               int maxSide) const
{
    QSize size = m_artwork->elementSize(image, element).toSize();
    if (maxSide > 0 && (size.width() > maxSide || size.height() > maxSide)) {
        size.scale(maxSide, maxSide, Qt::KeepAspectRatio);
    }
    QRect rect(QPoint(), size);
    rect.moveCenter(center);
    m_artwork->drawElement(painter, image, element, rect);
}

QColor PlasmaStyle::themeColor(const char* set, const char* role) const
{
    return m_artwork->theme().colors().color(QLatin1String(set), QLatin1String(role));
}

QColor PlasmaStyle::window() const { return themeColor("Window", "BackgroundNormal"); }
QColor PlasmaStyle::text() const { return themeColor("Window", "ForegroundNormal"); }

// What controls sit on: the window, one of our panels, a group in a panel, or
// what shows through a see-through panel.
const QList<QColor>& PlasmaStyle::grounds() const
{
    if (m_grounds.isEmpty()) {
        const QColor panel = kdePanelColor(m_artwork->theme().colors());
        m_grounds = {window(), panel, mix(panel, text(), 0.10)};
        m_grounds += m_backdrop;
    }
    return m_grounds;
}

QColor PlasmaStyle::accent() const
{
    return readable(themeColor("Selection", "BackgroundNormal"), grounds(), kShapeContrast);
}

QColor PlasmaStyle::edge() const
{
    return readable(mix(window(), text(), 0.35), grounds(), kShapeContrast);
}

bool PlasmaStyle::hasArtwork(PlasmaControl control) const
{
    const PlasmaArtwork& art = *m_artwork;
    switch (control) {
    case PlasmaControl::Button:
    case PlasmaControl::Combo:
        return art.hasFrame(kButton, kNormal);
    case PlasmaControl::Field:
        return art.hasFrame(kField, QStringLiteral("base"));
    case PlasmaControl::Slider:
        return art.hasFrame(kSlider, QStringLiteral("groove"))
            && art.hasElement(kSlider, QStringLiteral("horizontal-slider-handle"))
            && art.hasElement(kSlider, QStringLiteral("vertical-slider-handle"));
    case PlasmaControl::Check:
        return art.hasFrame(kButton, kNormal) && art.hasElement(kCheck, QStringLiteral("checkbox"))
            && art.hasElement(kRadio, kNormal);
    case PlasmaControl::ScrollBar:
        return art.hasFrame(kScroll, QStringLiteral("slider"));
    case PlasmaControl::Tab:
        return art.hasFrame(kTabs, QStringLiteral("north-active-tab"));
    case PlasmaControl::Progress:
        return art.hasFrame(kBar, QStringLiteral("bar-inactive"))
            && art.hasFrame(kBar, QStringLiteral("bar-active"));
    case PlasmaControl::None:
        break;
    }
    return false;
}

double PlasmaStyle::difference(const QString& key, const QSize& size, const Draw& before,
                               const Draw& after) const
{
    const auto known = m_differences.constFind(key);
    if (known != m_differences.constEnd()) {
        return known.value();
    }
    const auto drawn = [&](const QColor& ground, const Draw& draw) {
        QImage image(size, QImage::Format_RGB32);
        image.fill(ground);
        QPainter painter(&image);
        if (draw) {
            draw(&painter, image.rect());
        }
        return image;
    };
    double result = 21.0;
    for (const QColor& ground : grounds()) {
        const QImage a = drawn(ground, before);
        const QImage b = drawn(ground, after);
        std::vector<double> ratios;
        ratios.reserve(static_cast<size_t>(size.width()) * static_cast<size_t>(size.height()));
        for (int y = 0; y < size.height(); ++y) {
            for (int x = 0; x < size.width(); ++x) {
                ratios.push_back(contrastRatio(a.pixelColor(x, y), b.pixelColor(x, y)));
            }
        }
        // As many pixels as one long side: a line, not a speck.
        const auto count = static_cast<std::ptrdiff_t>(qMax(size.width(), size.height()));
        std::nth_element(ratios.begin(), ratios.begin() + count, ratios.end(), std::greater<>());
        result = std::min(result, ratios[static_cast<size_t>(count)]);
    }
    m_differences.insert(key, result);
    return result;
}

bool PlasmaStyle::standsOut(const QString& key, const QSize& size, const Draw& before,
                            const Draw& after) const
{
    return difference(key, size, before, after) >= kShapeContrast;
}

QList<QColor> PlasmaStyle::surfaces(const QString& key, const Draw& draw) const
{
    const auto known = m_surfaces.constFind(key);
    if (known != m_surfaces.constEnd()) {
        return known.value();
    }
    QColor darkest;
    QColor lightest;
    for (const QColor& ground : grounds()) {
        QImage image(60, 24, QImage::Format_RGB32);
        image.fill(ground);
        QPainter painter(&image);
        draw(&painter, image.rect());
        painter.end();
        for (int y = 6; y < 18; ++y) {   // where the letters are
            for (int x = 12; x < 48; ++x) {
                const QColor c = image.pixelColor(x, y);
                if (!darkest.isValid() || relativeLuminance(c) < relativeLuminance(darkest)) {
                    darkest = c;
                }
                if (!lightest.isValid() || relativeLuminance(c) > relativeLuminance(lightest)) {
                    lightest = c;
                }
            }
        }
    }
    const QList<QColor> result{darkest, lightest};
    m_surfaces.insert(key, result);
    return result;
}

PlasmaStyle::Draw PlasmaStyle::frame(const QString& image, const QString& prefix) const
{
    return [this, image, prefix](QPainter* painter, const QRect& rect) {
        m_artwork->drawFrame(painter, image, prefix, rect);
    };
}

QString PlasmaStyle::overlayKey(const QStyleOption* option)
{
    return (isHovered(option) ? QStringLiteral("-hover") : QString())
        + (option->state & State_HasFocus ? QStringLiteral("-focus") : QString());
}

PlasmaStyle::Draw PlasmaStyle::buttonFace(const QString& face, const QStyleOption* option) const
{
    const bool hovered = isHovered(option);
    const bool focused = option->state & State_HasFocus;
    return [this, face, hovered, focused](QPainter* painter, const QRect& rect) {
        m_artwork->drawFrame(painter, kButton, face, rect);
        if (hovered) {
            m_artwork->drawFrame(painter, kButton, kHover, rect);
        }
        if (focused) {
            m_artwork->drawFrame(painter, kButton, kFocus, rect);
        }
    };
}

QColor PlasmaStyle::fieldInk(const QColor& ink) const
{
    return readable(ink, surfaces(QStringLiteral("field"), frame(kField, QStringLiteral("base"))),
                    kTextContrast);
}

void PlasmaStyle::setGround(const QRect& rect, const QList<QColor>& colors) const
{
    m_groundRect = rect;
    m_ground = colors;
}

// Qt draws a label right after the control it belongs to. This is the last
// point where the style sees the label's color.
void PlasmaStyle::drawItemText(QPainter* painter, const QRect& rect, int flags,
                               const QPalette& palette, bool enabled, const QString& text,
                               QPalette::ColorRole role) const
{
    if (m_ground.isEmpty() || !m_groundRect.contains(rect.center())) {
        QProxyStyle::drawItemText(painter, rect, flags, palette, enabled, text, role);
        return;
    }
    const QPen before = painter->pen();
    const QColor wanted = role == QPalette::NoRole ? before.color() : palette.color(role);
    // docs/a11y.md asks nothing of a control that is off.
    painter->setPen(enabled ? readable(wanted, m_ground, kTextContrast)
                            : readable(wanted, m_ground, 2.0));
    QProxyStyle::drawItemText(painter, rect, flags, palette, enabled, text, QPalette::NoRole);
    painter->setPen(before);
    m_ground.clear();
}

// Some artwork runs from so light to so dark that no label can be read on all of
// it. The thinnest wash of black or white that helps, or nothing.
QColor PlasmaStyle::veilFor(const QList<QColor>& ground)
{
    const auto reach = [&ground](const QColor& ink, const QColor& veil, double amount) {
        QList<QColor> veiled;
        for (const QColor& color : ground) {
            veiled.append(mix(color, veil, amount));
        }
        return worstContrast(ink, veiled) >= kTextContrast;
    };
    for (int percent = 0; percent <= 60; percent += 4) {
        const double amount = percent / 100.0;
        for (const auto& [ink, over] : {std::pair(Qt::white, Qt::black), std::pair(Qt::black, Qt::white)}) {
            if (reach(ink, over, amount)) {
                QColor veil(over);
                veil.setAlphaF(static_cast<float>(amount));
                return percent == 0 ? QColor() : veil;
            }
        }
    }
    return {};
}

bool PlasmaStyle::drawButtonFrame(const QStyleOption* option, QPainter* painter,
                                  const QRect& rect) const
{
    if (!m_artwork->hasFrame(kButton, kNormal)) {
        return false;
    }
    const DisabledFade fade(painter, option);
    const QSize sample(60, 22);
    const bool on = option->state & State_On;
    const bool down = (on || (option->state & State_Sunken)) && m_artwork->hasFrame(kButton, kPressed);
    const QString face = down ? kPressed : kNormal;
    const QColor tint = tintOf(option);
    m_artwork->drawFrame(painter, kButton, face, rect);
    if (on && !tint.isValid()
               && !standsOut(QStringLiteral("button-on"), sample, frame(kButton, kNormal),
                             frame(kButton, kPressed))) {
        m_artwork->drawShape(painter, kButton, kNormal, true, rect, {}, accent());
    } else if (!down && !tint.isValid() && !standsOut(QStringLiteral("button"), sample, {}, frame(kButton, kNormal))) {
        m_artwork->drawShape(painter, kButton, kNormal, true, rect, {}, edge());
    }
    // Hover and focus are overlays. Some themes draw a border only, so a blank
    // center here is normal. Others fill it, so what follows counts them in.
    const QString overlays = overlayKey(option);
    if (isHovered(option)) {
        m_artwork->drawFrame(painter, kButton, kHover, rect);
    }
    if (option->state & State_HasFocus) {
        m_artwork->drawFrame(painter, kButton, kFocus, rect);
    }
    if (tint.isValid()) {
        // Last, so that no overlay hides a color with a meaning, such as transmit.
        const QColor body = isHovered(option) ? mix(tint, text(), 0.10) : tint;
        QColor line = worstContrast(tint, grounds()) < kShapeContrast
            ? readable(tint, grounds(), kShapeContrast) : QColor();
        if (option->state & State_HasFocus) {
            line = readable(text(), {body}, kShapeContrast);
        }
        m_artwork->drawShape(painter, kButton, kNormal, true, rect, body, line);
        setGround(rect, {body});
        return true;
    }
    if (on && !overlays.isEmpty()
        && !standsOut(QStringLiteral("button-on") + overlays, sample,
                      buttonFace(kNormal, option), buttonFace(face, option))) {
        m_artwork->drawShape(painter, kButton, kNormal, true, rect, {}, accent());
    }
    if (option->state & State_HasFocus) {
        const auto both = [this](QPainter* p, const QRect& r) {
            m_artwork->drawFrame(p, kButton, kNormal, r);
            m_artwork->drawFrame(p, kButton, kFocus, r);
        };
        if (!standsOut(QStringLiteral("button-focus"), sample, frame(kButton, kNormal), both)) {
            m_artwork->drawShape(painter, kButton, kNormal, true, rect, {}, text());
        }
    }
    QList<QColor> ground =
        surfaces(QStringLiteral("button-") + face + overlays, buttonFace(face, option));
    const QColor veil = veilFor(ground);
    if (veil.isValid()) {
        m_artwork->drawShape(painter, kButton, kNormal, true, rect, veil, {});
        for (QColor& color : ground) {
            color = mix(color, veil, veil.alphaF());
        }
    }
    setGround(rect, ground);
    return true;
}

bool PlasmaStyle::drawFieldFrame(const QStyleOption* option, QPainter* painter) const
{
    const QString base = QStringLiteral("base");
    if (!m_artwork->hasFrame(kField, base)) {
        return false;
    }
    const DisabledFade fade(painter, option);
    const QSize sample(60, 24);
    const QRect& rect = option->rect;
    const QColor tint = tintOf(option);
    m_artwork->drawFrame(painter, kField, base, rect);
    if (tint.isValid()
        || !standsOut(QStringLiteral("field"), sample, {}, frame(kField, base))) {
        m_artwork->drawShape(painter, kField, base, true, rect, tint,
                             tint.isValid() ? readable(tint, grounds(), kShapeContrast) : edge());
    }
    // The text keeps the color it was given for a resting field. An overlay that
    // hides it, or a tint, is left out.
    const auto fits = [&](const QString& overlay) {
        return !tint.isValid()
            && worstContrast(fieldInk(option->palette.color(QPalette::Text)),
                             surfaces(QStringLiteral("field-") + overlay,
                                      [this, base, overlay](QPainter* p, const QRect& r) {
                                          m_artwork->drawFrame(p, kField, base, r);
                                          m_artwork->drawFrame(p, kField, overlay, r);
                                      })) >= kTextContrast;
    };
    if (option->state & State_HasFocus) {
        const bool shown = fits(kFocus);
        if (shown) {
            m_artwork->drawFrame(painter, kField, kFocus, rect);
        }
        const auto both = [this, base](QPainter* p, const QRect& r) {
            m_artwork->drawFrame(p, kField, base, r);
            m_artwork->drawFrame(p, kField, kFocus, r);
        };
        if (!shown || !standsOut(QStringLiteral("field-focus"), sample, frame(kField, base), both)) {
            m_artwork->drawShape(painter, kField, base, true, rect, {}, accent());
        }
    } else if (isHovered(option) && fits(kHover)) {
        m_artwork->drawFrame(painter, kField, kHover, rect);
    }
    return true;
}

void PlasmaStyle::drawPrimitive(PrimitiveElement element, const QStyleOption* option,
                                QPainter* painter, const QWidget* widget) const
{
    if (!m_artwork) {
        QProxyStyle::drawPrimitive(element, option, painter, widget);
        return;
    }
    if (option->rect.isEmpty()) {
        return;
    }
    switch (element) {
    case PE_PanelButtonCommand:
        if (drawButtonFrame(option, painter, option->rect)) {
            return;
        }
        break;
    case PE_PanelLineEdit:
        // A field inside a drop-down sits on the drop-down's own frame.
        if (const auto* frame = qstyleoption_cast<const QStyleOptionFrame*>(option);
            frame && frame->lineWidth > 0 && drawFieldFrame(option, painter)) {
            return;
        }
        break;
    case PE_FrameLineEdit:
        if (drawFieldFrame(option, painter)) {
            return;
        }
        break;
    case PE_FrameFocusRect:
        // The focus frames above replace Fusion's rectangle for these controls.
        if (m_artwork->hasFrame(kButton, QStringLiteral("focus")) && widget
            && (widget->inherits("QPushButton") || widget->inherits("QCheckBox")
                || widget->inherits("QRadioButton") || widget->inherits("QComboBox")
                || widget->inherits("QSlider") || widget->inherits("QToolButton"))) {
            return;
        }
        break;
    case PE_IndicatorCheckBox:
        if (m_artwork->hasElement(kCheck, QStringLiteral("checkbox"))) {
            QStyleOption box(*option);
            box.state &= ~(State_Sunken | State_On);
            if (drawButtonFrame(&box, painter, option->rect)) {
                if (option->state & (State_On | State_NoChange)) {
                    const DisabledFade fade(painter, option);
                    const qreal before = painter->opacity();
                    if (option->state & State_NoChange) {
                        painter->setOpacity(before * 0.5);
                    }
                    const QString mark = QStringLiteral("checkbox");
                    const QString overlays = overlayKey(option);
                    const Draw empty = buttonFace(kNormal, option);
                    const auto marked = [this, mark, empty](QPainter* p, const QRect& r) {
                        empty(p, r);
                        m_artwork->drawElement(p, kCheck, mark, r);
                    };
                    const QColor tint = tintOf(option);
                    if (tint.isValid()) {
                        m_artwork->drawShape(painter, kCheck, mark, false, option->rect,
                                             readable(Qt::white, {tint}, kShapeContrast), {});
                    } else if (standsOut(QStringLiteral("check") + overlays,
                                         {kIndicatorSide, kIndicatorSide}, empty, marked)) {
                        m_artwork->drawElement(painter, kCheck, mark, option->rect);
                    } else {
                        m_artwork->drawShape(painter, kCheck, mark, false, option->rect,
                                             readable(text(), surfaces(QStringLiteral("button-normal")
                                                                           + overlays, empty),
                                                      kShapeContrast), {});
                    }
                    painter->setOpacity(before);
                }
                m_ground.clear();   // the label is beside the box, not on it
                return;
            }
        }
        break;
    case PE_IndicatorRadioButton:
        if (m_artwork->hasElement(kRadio, QStringLiteral("normal"))) {
            const DisabledFade fade(painter, option);
            const QPoint center = option->rect.center();
            const QSize sample(kIndicatorSide, kIndicatorSide);
            const auto dot = [this](std::initializer_list<const char*> parts) {
                const QStringList names(parts.begin(), parts.end());
                return [this, names](QPainter* p, const QRect& r) {
                    for (const QString& name : names) {
                        drawCentered(p, kRadio, name, r.center(), kIndicatorSide);
                    }
                };
            };
            const QRect ring = QStyle::alignedRect(option->direction, Qt::AlignCenter, sample,
                                                   option->rect);
            drawCentered(painter, kRadio, QStringLiteral("normal"), center, kIndicatorSide);
            if (!standsOut(QStringLiteral("radio"), sample, {}, dot({"normal"}))) {
                m_artwork->drawShape(painter, kRadio, QStringLiteral("normal"), false, ring, {},
                                     edge());
            }
            // Below the dot: some themes fill these.
            if (isHovered(option)) {
                drawCentered(painter, kRadio, QStringLiteral("hover"), center, kIndicatorSide);
            }
            if (option->state & State_HasFocus) {
                drawCentered(painter, kRadio, QStringLiteral("focus"), center);
            }
            if (option->state & State_On) {
                drawCentered(painter, kRadio, QStringLiteral("checked"), center, kIndicatorSide);
                drawCentered(painter, kRadio, QStringLiteral("symbol"), center, kIndicatorSide);
                if (!standsOut(QStringLiteral("radio-on"), sample, dot({"normal"}),
                               dot({"normal", "checked", "symbol"}))) {
                    m_artwork->drawShape(painter, kRadio, QStringLiteral("normal"), false,
                                         ring.adjusted(4, 4, -4, -4), accent(), {});
                }
            }
            return;
        }
        break;
    default:
        break;
    }
    QProxyStyle::drawPrimitive(element, option, painter, widget);
}

void PlasmaStyle::drawControl(ControlElement element, const QStyleOption* option,
                              QPainter* painter, const QWidget* widget) const
{
    if (!m_artwork) {
        QProxyStyle::drawControl(element, option, painter, widget);
        return;
    }
    if (element == CE_PushButtonBevel) {
        // Fusion adds its own default-button tint and menu arrow around this.
        if (const auto* button = qstyleoption_cast<const QStyleOptionButton*>(option);
            button && m_artwork->hasFrame(kButton, QStringLiteral("normal"))) {
            if (!(button->features & QStyleOptionButton::Flat)
                || (option->state & (State_Sunken | State_On | State_MouseOver))
                || tintOf(option).isValid()) {
                drawButtonFrame(option, painter, option->rect);
            }
            if (button->features & QStyleOptionButton::HasMenu) {
                const QRect& r = option->rect;
                drawArrow(painter, QStringLiteral("down-arrow"),
                          {option->direction == Qt::RightToLeft ? r.left() + 9 : r.right() - 9,
                           r.center().y()},
                          option->palette.color(QPalette::ButtonText), 8);
            }
            return;
        }
    }
    switch (element) {
    case CE_ScrollBarSlider:
    case CE_ScrollBarAddPage:
    case CE_ScrollBarSubPage:
    case CE_ScrollBarAddLine:
    case CE_ScrollBarSubLine:
        if (drawScrollPart(element, option, painter)) {
            return;
        }
        break;
    case CE_TabBarTabShape:
        if (drawTab(option, painter)) {
            return;
        }
        break;
    case CE_ProgressBarGroove:
    case CE_ProgressBarContents:
        if (drawProgress(element, option, painter)) {
            return;
        }
        break;
    default:
        break;
    }
    QProxyStyle::drawControl(element, option, painter, widget);
}

void PlasmaStyle::drawArrow(QPainter* painter, const QString& direction, const QPoint& center,
                            const QColor& color, int side) const
{
    // The theme's arrow shape in a color that shows on what it sits on.
    const QColor ink = readable(color, m_ground.isEmpty() ? grounds() : m_ground,
                                kShapeContrast);
    QRect rect(0, 0, side, side);
    rect.moveCenter(center);
    if (m_artwork->hasElement(kArrows, direction)) {
        QSize size = m_artwork->elementSize(kArrows, direction).toSize();
        size.scale(side, side, Qt::KeepAspectRatio);
        rect = QStyle::alignedRect(Qt::LeftToRight, Qt::AlignCenter, size, rect);
        m_artwork->drawShape(painter, kArrows, direction, false, rect, ink, {});
        return;
    }
    QStyleOption arrow;
    arrow.rect = rect;
    arrow.state = State_Enabled;
    for (const auto role : {QPalette::ButtonText, QPalette::WindowText, QPalette::Text}) {
        arrow.palette.setColor(role, ink);
    }
    QProxyStyle::drawPrimitive(direction == QLatin1String("up-arrow") ? PE_IndicatorArrowUp
                                                                     : PE_IndicatorArrowDown,
                               &arrow, painter, nullptr);
}

bool PlasmaStyle::drawScrollPart(ControlElement element, const QStyleOption* option,
                                 QPainter* painter) const
{
    const QString handle = QStringLiteral("slider");
    if (!m_artwork->hasFrame(kScroll, handle)) {
        return false;
    }
    if (element != CE_ScrollBarSlider) {
        return true;   // the track is drawn once, for the whole bar
    }
    const DisabledFade fade(painter, option);
    QString face = handle;
    if (option->state & State_Sunken) {
        face = QStringLiteral("sunken-slider");
    } else if (isHovered(option)) {
        face = QStringLiteral("mouseover-slider");
    }
    if (!m_artwork->hasFrame(kScroll, face)) {
        face = handle;
    }
    m_artwork->drawFrame(painter, kScroll, face, option->rect);
    if (!standsOut(face, {kScrollBarWidth, kMinScrollHandle}, {}, frame(kScroll, face))) {
        m_artwork->drawShape(painter, kScroll, face, true, option->rect, edge(), {});
    }
    return true;
}

bool PlasmaStyle::drawTab(const QStyleOption* option, QPainter* painter) const
{
    const auto* tab = qstyleoption_cast<const QStyleOptionTab*>(option);
    if (!tab) {
        return false;
    }
    QString side;
    switch (tab->shape) {
    case QTabBar::RoundedNorth:
    case QTabBar::TriangularNorth: side = QStringLiteral("north"); break;
    case QTabBar::RoundedSouth:
    case QTabBar::TriangularSouth: side = QStringLiteral("south"); break;
    case QTabBar::RoundedWest:
    case QTabBar::TriangularWest: side = QStringLiteral("west"); break;
    default: side = QStringLiteral("east"); break;
    }
    const QString active = side + QStringLiteral("-active-tab");
    if (!m_artwork->hasFrame(kTabs, active)) {
        return false;
    }
    const DisabledFade fade(painter, option);
    if (!(option->state & State_Selected)) {
        if (isHovered(option)) {
            painter->fillRect(option->rect.adjusted(2, 2, -2, -2), mix(window(), text(), 0.08));
        }
        setGround(option->rect, {window(), mix(window(), text(), 0.08)});
        return true;
    }
    m_artwork->drawFrame(painter, kTabs, active, option->rect);
    const QSize sample = tab->shape == QTabBar::RoundedWest || tab->shape == QTabBar::RoundedEast
        ? QSize(28, 60) : QSize(60, 28);
    if (!standsOut(active, sample, {}, frame(kTabs, active))) {
        m_artwork->drawShape(painter, kTabs, active, true, option->rect, {}, accent());
    }
    setGround(option->rect, surfaces(active, frame(kTabs, active)));
    return true;
}

bool PlasmaStyle::drawProgress(ControlElement element, const QStyleOption* option,
                               QPainter* painter) const
{
    const auto* bar = qstyleoption_cast<const QStyleOptionProgressBar*>(option);
    const QString empty = QStringLiteral("bar-inactive");
    const QString full = QStringLiteral("bar-active");
    if (!bar || !(bar->state & State_Horizontal) || !m_artwork->hasFrame(kBar, empty)
        || !m_artwork->hasFrame(kBar, full) || (bar->minimum == 0 && bar->maximum == 0)) {
        return false;
    }
    const DisabledFade fade(painter, option);
    const QSize sample(60, 10);
    if (element == CE_ProgressBarGroove) {
        m_artwork->drawFrame(painter, kBar, empty, option->rect);
        if (!standsOut(empty, sample, {}, frame(kBar, empty))) {
            m_artwork->drawShape(painter, kBar, empty, true, option->rect, {}, edge());
        }
        return true;
    }
    const double share = qBound(0.0, (double(bar->progress) - bar->minimum)
                                         / qMax(1.0, double(bar->maximum) - bar->minimum), 1.0);
    QRect filled = option->rect;
    filled.setWidth(qRound(filled.width() * share));
    if (bar->invertedAppearance != (bar->direction == Qt::RightToLeft)) {
        filled.moveRight(option->rect.right());
    }
    if (filled.width() < 2) {
        return true;
    }
    const QColor tint = tintOf(option);
    if (tint.isValid() || !standsOut(full, sample, frame(kBar, empty), frame(kBar, full))) {
        m_artwork->drawShape(painter, kBar, full, true, filled, tint.isValid() ? tint : accent(), {});
    } else {
        m_artwork->drawFrame(painter, kBar, full, filled);
    }
    return true;
}

bool PlasmaStyle::drawSpinBox(const QStyleOptionComplex* option, QPainter* painter,
                              const QWidget* widget) const
{
    const auto* spin = qstyleoption_cast<const QStyleOptionSpinBox*>(option);
    if (!spin || (spin->frame && !drawFieldFrame(option, painter))
        || !m_artwork->hasFrame(kField, QStringLiteral("base"))) {
        return false;
    }
    if (spin->buttonSymbols == QAbstractSpinBox::NoButtons) {
        return true;
    }
    for (const auto& [part, arrow, can] :
         {std::tuple{SC_SpinBoxUp, "up-arrow", QAbstractSpinBox::StepUpEnabled},
          std::tuple{SC_SpinBoxDown, "down-arrow", QAbstractSpinBox::StepDownEnabled}}) {
        if (!(option->subControls & part)) {
            continue;
        }
        const qreal before = painter->opacity();
        if (!(spin->stepEnabled & can) || !(option->state & State_Enabled)) {
            painter->setOpacity(before * kDisabledOpacity);
        }
        m_ground = surfaces(QStringLiteral("field"), frame(kField, QStringLiteral("base")));
        drawArrow(painter, QLatin1String(arrow),
                  proxy()->subControlRect(CC_SpinBox, option, part, widget).center(),
                  option->palette.color(QPalette::Text), 9);
        m_ground.clear();
        painter->setOpacity(before);
    }
    return true;
}

bool PlasmaStyle::drawToolButton(const QStyleOptionComplex* option, QPainter* painter,
                                 const QWidget* widget) const
{
    const auto* button = qstyleoption_cast<const QStyleOptionToolButton*>(option);
    if (!button || !m_artwork->hasFrame(kButton, kNormal)
        || (button->features & QStyleOptionToolButton::MenuButtonPopup)) {
        return false;
    }
    if (!(option->state & State_AutoRaise)
        || (option->state & (State_Sunken | State_On)) || isHovered(option)
        || tintOf(option).isValid()) {
        drawButtonFrame(option, painter, option->rect);
    }
    QStyleOptionToolButton label(*button);
    label.rect = option->rect.adjusted(2, 2, -2, -2);
    if (button->features & QStyleOptionToolButton::HasMenu) {
        drawArrow(painter, QStringLiteral("down-arrow"),
                  {option->rect.right() - 7, option->rect.bottom() - 6},
                  option->palette.color(QPalette::ButtonText), 7);
    }
    proxy()->drawControl(CE_ToolButtonLabel, &label, painter, widget);
    m_ground.clear();
    return true;
}

bool PlasmaStyle::drawSlider(const QStyleOptionComplex* option, QPainter* painter,
                             const QWidget* widget) const
{
    const auto* slider = qstyleoption_cast<const QStyleOptionSlider*>(option);
    if (!slider || !m_artwork->hasFrame(kSlider, QStringLiteral("groove"))) {
        return false;
    }
    const bool horizontal = slider->orientation == Qt::Horizontal;
    const QString handle = horizontal ? QStringLiteral("horizontal-slider-handle")
                                      : QStringLiteral("vertical-slider-handle");
    if (!m_artwork->hasElement(kSlider, handle)) {
        return false;
    }
    if (option->subControls & SC_SliderTickmarks) {
        QStyleOptionSlider ticks(*slider);
        ticks.subControls = SC_SliderTickmarks;
        QProxyStyle::drawComplexControl(CC_Slider, &ticks, painter, widget);
    }
    const DisabledFade fade(painter, option);
    const QPoint at =
        proxy()->subControlRect(CC_Slider, option, SC_SliderHandle, widget).center();
    QRect groove = option->rect;
    if (horizontal) {
        groove.setHeight(kGrooveThickness);
        groove.moveCenter(QPoint(option->rect.center().x(), at.y()));
    } else {
        groove.setWidth(kGrooveThickness);
        groove.moveCenter(QPoint(at.x(), option->rect.center().y()));
    }
    m_artwork->drawFrame(painter, kSlider, QStringLiteral("groove"), groove);
    QRect filled = groove;
    // upsideDown puts the minimum at the right or the bottom. Qt sets it for a
    // plain vertical slider.
    if (horizontal) {
        slider->upsideDown ? filled.setLeft(at.x()) : filled.setRight(at.x());
    } else {
        slider->upsideDown ? filled.setTop(at.y()) : filled.setBottom(at.y());
    }
    const QString full = QStringLiteral("groove-highlight");
    const QString empty = QStringLiteral("groove");
    const QColor tint = tintOf(option);
    if (tint.isValid() || !m_artwork->hasFrame(kSlider, full)
        || !standsOut(QStringLiteral("slider-fill"), {60, kGrooveThickness},
                      frame(kSlider, empty), frame(kSlider, full))) {
        // The empty part's shape: some themes' filled part is a thin line.
        m_artwork->drawShape(painter, kSlider, empty, true, filled,
                             tint.isValid() ? tint : accent(), {});
    } else {
        m_artwork->drawFrame(painter, kSlider, full, filled);
    }

    const int side = pixelMetric(PM_SliderControlThickness, option, widget);
    const QString prefix = horizontal ? QStringLiteral("horizontal-slider-")
                                      : QStringLiteral("vertical-slider-");
    // Plasma draws the shadow, then hover or focus, then the handle.
    drawCentered(painter, kSlider, prefix + QStringLiteral("shadow"), at, side + 4);
    if (option->state & State_HasFocus) {
        drawCentered(painter, kSlider, prefix + QStringLiteral("focus"), at, side + 4);
    } else if (isHovered(option)) {
        drawCentered(painter, kSlider, prefix + QStringLiteral("hover"), at, side + 4);
    }
    drawCentered(painter, kSlider, handle, at, side);
    const auto knob = [this, handle](QPainter* p, const QRect& r) {
        drawCentered(p, kSlider, handle, r.center(), r.width());
    };
    if (!standsOut(handle, {side, side}, {}, knob)) {
        QSize size = m_artwork->elementSize(kSlider, handle).toSize();
        if (size.width() > side || size.height() > side) {
            size.scale(side, side, Qt::KeepAspectRatio);
        }
        QRect rect(QPoint(), size);
        rect.moveCenter(at);
        m_artwork->drawShape(painter, kSlider, handle, false, rect, {}, edge());
    }
    return true;
}

void PlasmaStyle::drawComplexControl(ComplexControl control,
                                     const QStyleOptionComplex* option,
                                     QPainter* painter, const QWidget* widget) const
{
    if (!m_artwork) {
        QProxyStyle::drawComplexControl(control, option, painter, widget);
        return;
    }
    if (control == CC_Slider && drawSlider(option, painter, widget)) {
        return;
    }
    if ((control == CC_SpinBox && drawSpinBox(option, painter, widget))
        || (control == CC_ToolButton && drawToolButton(option, painter, widget))) {
        return;
    }
    if (control == CC_ScrollBar && m_artwork->hasFrame(kScroll, QStringLiteral("slider"))) {
        const auto* bar = qstyleoption_cast<const QStyleOptionSlider*>(option);
        m_artwork->drawFrame(painter, kScroll,
                             bar && bar->orientation == Qt::Horizontal
                                 ? QStringLiteral("background-horizontal")
                                 : QStringLiteral("background-vertical"),
                             option->rect);
        if (bar && bar->maximum > bar->minimum) {
            QStyleOptionSlider handle(*bar);
            handle.rect = proxy()->subControlRect(CC_ScrollBar, option, SC_ScrollBarSlider, widget);
            if (!(option->activeSubControls & SC_ScrollBarSlider)) {
                handle.state &= ~(State_Sunken | State_MouseOver);
            }
            drawScrollPart(CE_ScrollBarSlider, &handle, painter);
        }
        return;
    }
    if (control == CC_ComboBox) {
        const auto* combo = qstyleoption_cast<const QStyleOptionComboBox*>(option);
        if (combo && (combo->editable ? drawFieldFrame(option, painter)
                                      : drawButtonFrame(option, painter, option->rect))) {
            const DisabledFade fade(painter, option);
            const QPoint center =
                proxy()->subControlRect(CC_ComboBox, option, SC_ComboBoxArrow, widget).center();
            if (option->subControls & SC_ComboBoxArrow) {
                drawArrow(painter, QStringLiteral("down-arrow"), center,
                          option->palette.color(QPalette::ButtonText), 9);
            }
            return;
        }
    }
    QProxyStyle::drawComplexControl(control, option, painter, widget);
}

int PlasmaStyle::pixelMetric(PixelMetric metric, const QStyleOption* option,
                             const QWidget* widget) const
{
    if (!m_artwork) {
        return QProxyStyle::pixelMetric(metric, option, widget);
    }
    switch (metric) {
    case PM_SliderThickness:
    case PM_SliderControlThickness:
    case PM_SliderLength:
        // Handles are drawn for a desktop; ours fit a 22 px row.
        return qBound(12,
                      qRound(m_artwork->elementSize(
                          kSlider, QStringLiteral("horizontal-slider-handle")).height()),
                      18);
    case PM_IndicatorWidth:
    case PM_IndicatorHeight:
    case PM_ExclusiveIndicatorWidth:
    case PM_ExclusiveIndicatorHeight:
        return kIndicatorSide;
    case PM_ScrollBarExtent:
        return kScrollBarWidth;
    case PM_ScrollBarSliderMin:
        return kMinScrollHandle;
    case PM_ButtonShiftHorizontal:
    case PM_ButtonShiftVertical:
        return 0;
    default:
        return QProxyStyle::pixelMetric(metric, option, widget);
    }
}

QRect PlasmaStyle::subControlRect(ComplexControl control, const QStyleOptionComplex* option,
                                  SubControl part, const QWidget* widget) const
{
    if (!m_artwork) {
        return QProxyStyle::subControlRect(control, option, part, widget);
    }
    const QRect& r = option->rect;
    if (control == CC_ComboBox && (part == SC_ComboBoxArrow || part == SC_ComboBoxEditField)) {
        const QRect arrow(r.right() - kArrowWidth + 1, r.top(), kArrowWidth, r.height());
        return visualRect(option->direction, r,
                          part == SC_ComboBoxArrow
                              ? arrow
                              : QRect(QPoint(r.left() + 4, r.top() + 2),
                                      QPoint(arrow.left() - 1, r.bottom() - 2)));
    }
    if (control == CC_ScrollBar) {
        // No step arrows, like the scroll bars of our own windows.
        const auto* bar = qstyleoption_cast<const QStyleOptionSlider*>(option);
        if (bar) {
            const bool across = bar->orientation == Qt::Horizontal;
            const int length = across ? r.width() : r.height();
            const double range = double(bar->maximum) - bar->minimum;
            const int handle = range <= 0.0
                ? length
                : qBound(qMin(kMinScrollHandle, length),
                         int(double(bar->pageStep) * length / (range + bar->pageStep)), length);
            const int at = sliderPositionFromValue(bar->minimum, bar->maximum, bar->sliderPosition,
                                                   length - handle, bar->upsideDown);
            int from = 0;
            int size = 0;
            switch (part) {
            case SC_ScrollBarSlider: from = at; size = handle; break;
            case SC_ScrollBarGroove: size = length; break;
            case SC_ScrollBarSubPage: size = at; break;
            case SC_ScrollBarAddPage: from = at + handle; size = length - from; break;
            default: break;
            }
            return visualRect(option->direction, r,
                              across ? QRect(r.left() + from, r.top(), size, r.height())
                                     : QRect(r.left(), r.top() + from, r.width(), size));
        }
    }
    return QProxyStyle::subControlRect(control, option, part, widget);
}

QSize PlasmaStyle::sizeFromContents(ContentsType type, const QStyleOption* option,
                                    const QSize& size, const QWidget* widget) const
{
    if (m_artwork && type == CT_TabBarTab && m_artwork->hasFrame(kTabs, QStringLiteral("north-active-tab"))) {
        return size + QSize(4, 2);
    }
    return QProxyStyle::sizeFromContents(type, option, size, widget);
}

int PlasmaStyle::styleHint(StyleHint hint, const QStyleOption* option,
                           const QWidget* widget, QStyleHintReturn* result) const
{
    return m_artwork && hint == SH_ComboBox_Popup ? 0
                                     : QProxyStyle::styleHint(hint, option, widget, result);
}

} // namespace AetherSDR
