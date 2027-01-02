#include "PlasmaStyle.h"

#include "PlasmaArtwork.h"

#include <QPainter>
#include <QPalette>
#include <QStyleFactory>
#include <QStyleOption>
#include <QWidget>

namespace AetherSDR {
namespace {

const QString kButton = QStringLiteral("widgets/button");
const QString kField = QStringLiteral("widgets/lineedit");
const QString kSlider = QStringLiteral("widgets/slider");
const QString kCheck = QStringLiteral("widgets/checkmarks");
const QString kRadio = QStringLiteral("widgets/radiobutton");
const QString kArrows = QStringLiteral("widgets/arrows");

constexpr int kIndicatorSide = 16;
constexpr int kGrooveThickness = 6;
constexpr qreal kDisabledOpacity = 0.45;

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

} // namespace

PlasmaStyle::PlasmaStyle(std::shared_ptr<PlasmaArtwork> artwork)
    : QProxyStyle(QStyleFactory::create(QStringLiteral("Fusion"))),
      m_artwork(std::move(artwork))
{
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

bool PlasmaStyle::drawButtonFrame(const QStyleOption* option, QPainter* painter,
                                  const QRect& rect) const
{
    if (!m_artwork->hasFrame(kButton, QStringLiteral("normal"))) {
        return false;
    }
    const DisabledFade fade(painter, option);
    const bool down = option->state & (QStyle::State_Sunken | QStyle::State_On);
    if (!down || !m_artwork->drawFrame(painter, kButton, QStringLiteral("pressed"), rect)) {
        m_artwork->drawFrame(painter, kButton, QStringLiteral("normal"), rect);
    }
    // Hover and focus are overlays. Some themes draw a border only, so a blank
    // center here is normal.
    if (isHovered(option)) {
        m_artwork->drawFrame(painter, kButton, QStringLiteral("hover"), rect);
    }
    if (option->state & QStyle::State_HasFocus) {
        m_artwork->drawFrame(painter, kButton, QStringLiteral("focus"), rect);
    }
    return true;
}

bool PlasmaStyle::drawFieldFrame(const QStyleOption* option, QPainter* painter) const
{
    if (!m_artwork->hasFrame(kField, QStringLiteral("base"))) {
        return false;
    }
    const DisabledFade fade(painter, option);
    m_artwork->drawFrame(painter, kField, QStringLiteral("base"), option->rect);
    if (option->state & QStyle::State_HasFocus) {
        m_artwork->drawFrame(painter, kField, QStringLiteral("focus"), option->rect);
    } else if (isHovered(option)) {
        m_artwork->drawFrame(painter, kField, QStringLiteral("hover"), option->rect);
    }
    return true;
}

void PlasmaStyle::drawPrimitive(PrimitiveElement element, const QStyleOption* option,
                                QPainter* painter, const QWidget* widget) const
{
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
                || widget->inherits("QSlider"))) {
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
                    m_artwork->drawElement(painter, kCheck, QStringLiteral("checkbox"),
                                           option->rect);
                    painter->setOpacity(before);
                }
                return;
            }
        }
        break;
    case PE_IndicatorRadioButton:
        if (m_artwork->hasElement(kRadio, QStringLiteral("normal"))) {
            const DisabledFade fade(painter, option);
            const QPoint center = option->rect.center();
            drawCentered(painter, kRadio, QStringLiteral("normal"), center, kIndicatorSide);
            if (option->state & State_On) {
                drawCentered(painter, kRadio, QStringLiteral("checked"), center, kIndicatorSide);
                drawCentered(painter, kRadio, QStringLiteral("symbol"), center, kIndicatorSide);
            }
            if (isHovered(option)) {
                drawCentered(painter, kRadio, QStringLiteral("hover"), center, kIndicatorSide);
            }
            if (option->state & State_HasFocus) {
                drawCentered(painter, kRadio, QStringLiteral("focus"), center);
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
    if (element == CE_PushButtonBevel) {
        // Fusion adds its own default-button tint and menu arrow around this.
        if (const auto* button = qstyleoption_cast<const QStyleOptionButton*>(option);
            button && !(button->features & QStyleOptionButton::HasMenu)
            && m_artwork->hasFrame(kButton, QStringLiteral("normal"))) {
            if (!(button->features & QStyleOptionButton::Flat)
                || (option->state & (State_Sunken | State_On | State_MouseOver))) {
                drawButtonFrame(option, painter, option->rect);
            }
            return;
        }
    }
    QProxyStyle::drawControl(element, option, painter, widget);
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
    m_artwork->drawFrame(painter, kSlider, QStringLiteral("groove-highlight"), filled);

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
    return true;
}

void PlasmaStyle::drawComplexControl(ComplexControl control,
                                     const QStyleOptionComplex* option,
                                     QPainter* painter, const QWidget* widget) const
{
    if (control == CC_Slider && drawSlider(option, painter, widget)) {
        return;
    }
    if (control == CC_ComboBox) {
        const auto* combo = qstyleoption_cast<const QStyleOptionComboBox*>(option);
        if (combo && (combo->editable ? drawFieldFrame(option, painter)
                                      : drawButtonFrame(option, painter, option->rect))) {
            const DisabledFade fade(painter, option);
            const QPoint center =
                proxy()->subControlRect(CC_ComboBox, option, SC_ComboBoxArrow, widget).center();
            if (m_artwork->hasElement(kArrows, QStringLiteral("down-arrow"))) {
                drawCentered(painter, kArrows, QStringLiteral("down-arrow"), center, 10);
            } else {
                QStyleOption arrow(*option);
                arrow.rect = QRect(0, 0, 10, 10);
                arrow.rect.moveCenter(center);
                proxy()->drawPrimitive(PE_IndicatorArrowDown, &arrow, painter, widget);
            }
            return;
        }
    }
    QProxyStyle::drawComplexControl(control, option, painter, widget);
}

int PlasmaStyle::pixelMetric(PixelMetric metric, const QStyleOption* option,
                             const QWidget* widget) const
{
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
    case PM_ButtonShiftHorizontal:
    case PM_ButtonShiftVertical:
        return 0;
    default:
        return QProxyStyle::pixelMetric(metric, option, widget);
    }
}

int PlasmaStyle::styleHint(StyleHint hint, const QStyleOption* option,
                           const QWidget* widget, QStyleHintReturn* result) const
{
    return hint == SH_ComboBox_Popup ? 0
                                     : QProxyStyle::styleHint(hint, option, widget, result);
}

} // namespace AetherSDR
