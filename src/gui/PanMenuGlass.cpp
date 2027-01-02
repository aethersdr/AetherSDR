#include "PanMenuGlass.h"

#include "ComboStyle.h"
#include "Theme.h"
#include "VfoFlagGlass.h"
#include "core/ThemeManager.h"

#include <QComboBox>
#include <QPainter>

#include <utility>

namespace AetherSDR::panmenu {

namespace {

constexpr auto kFlat = "panMenuFlat";
constexpr auto kGlass = "panMenuGlass";

void apply(QWidget* control)
{
    const bool glass = vfoglass::isEnabled(control);
    if (auto* combo = qobject_cast<QComboBox*>(control)) {
        // Built here each time: the arrow picture depends on the theme.
        ThemeManager::instance().applyStyleSheet(combo, comboStyleTemplate(glass ? QStringLiteral(
            "QComboBox { background: {{color.vfoFlag.key}}; color: {{color.vfoFlag.ink}};"
            " border: 1px solid {{color.vfoFlag.line}}; border-radius: 6px;"
            // A list, not a menu: Qt ignores the selection colors on a menu.
            " combobox-popup: 0; }"
            "QComboBox:hover, QComboBox:on { border: 1px solid {{color.vfoFlag.lightHot}}; }"
            "QComboBox:disabled { background: {{color.vfoFlag.keyOff}}; color: {{color.vfoFlag.inkDim}};"
            " border: 1px solid {{color.vfoFlag.lineDim}}; }"
            // The list is a window of its own, so it is solid.
            "QComboBox QAbstractItemView { background: {{color.vfoFlag.wellBottom}};"
            " color: {{color.vfoFlag.ink}}; border: 1px solid {{color.vfoFlag.chromeLow}}; outline: none;"
            // A palette color, which cannot be a gradient.
            " selection-background-color: {{color.vfoFlag.light}};"
            " selection-color: {{color.vfoFlag.wellTop}}; }"
            "QComboBoxPrivateContainer { background: {{color.vfoFlag.wellBottom}}; border: none; }") : QString()));
        return;
    }
    ThemeManager::instance().applyStyleSheet(
        control, control->property(glass ? kGlass : kFlat).toString());
}

} // namespace

void skin(QWidget* control, const QString& flat, const QString& glass)
{
    control->setProperty(kFlat, flat);
    control->setProperty(kGlass, glass);
    apply(control);
}

void skinCombo(QComboBox* combo)
{
    skin(combo, {}, {});
}

void skinSlider(QWidget* slider)
{
    applyPrimarySliderStyle(slider);   // also stops its hover repaints
    skin(slider, primarySliderStyleTemplate(), QStringLiteral(
        "QSlider { border: none; background: transparent; }"
        "QSlider::groove:horizontal { height: 4px; background: {{color.vfoFlag.wellTop}};"
        " border: 1px solid {{color.vfoFlag.lineDim}}; border-radius: 3px; }"
        "QSlider::sub-page:horizontal { background: qlineargradient(x1:0, y1:0, x2:1, y2:0,"
        " stop:0 {{color.vfoFlag.light}}, stop:1 {{color.vfoFlag.digitMid}}); border-radius: 3px; }"
        "QSlider::add-page:horizontal { background: transparent; }"
        "QSlider::handle:horizontal { width: 10px; height: 10px; margin: -4px 0;"
        " background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 {{color.vfoFlag.chromeHigh}},"
        " stop:1 {{color.vfoFlag.chromeMid}});"
        " border: 1px solid {{color.vfoFlag.chromeLow}}; border-radius: 6px; }"
        "QSlider::sub-page:horizontal:disabled { background: {{color.vfoFlag.lineDim}}; }"
        "QSlider::handle:horizontal:disabled { background: {{color.vfoFlag.chromeLow}}; }"));
}

void reskin(QWidget* root)
{
    if (!root) {
        return;
    }
    QList<QWidget*> controls = root->findChildren<QWidget*>();
    controls.prepend(root);
    for (QWidget* control : std::as_const(controls)) {
        if (control->property(kGlass).isValid()) {
            apply(control);
        }
    }
}

QString keySheet(int fontPx, Lit lit, const QString& padding)
{
    const bool green = lit == Lit::Green;
    return QStringLiteral(
        "QPushButton { background: {{color.vfoFlag.key}}; border: 1px solid {{color.vfoFlag.line}};"
        " border-radius: 6px; color: {{color.vfoFlag.ink}}; font-size: %1px; font-weight: bold;"
        " padding: %2; }"
        "QPushButton:hover { background: {{color.vfoFlag.keyHover}};"
        " border: 1px solid {{color.vfoFlag.lightHot}}; }"
        "QPushButton:pressed { background: {{color.vfoFlag.keyBlue}}; }"
        "QPushButton:checked { background: {{color.vfoFlag.%3}}; color: {{color.vfoFlag.inkHot}};"
        " border: 1px solid {{color.vfoFlag.%4}}; }"
        "QPushButton:disabled { background: {{color.vfoFlag.keyOff}}; color: {{color.vfoFlag.inkDim}};"
        " border: 1px solid {{color.vfoFlag.lineDim}}; }"
        // On but unavailable: keeps its edge, so it does not read as off.
        "QPushButton:checked:disabled { border: 1px solid {{color.vfoFlag.%4}}; }")
        .arg(fontPx)
        .arg(padding, green ? QStringLiteral("keyGreen") : QStringLiteral("keyBlue"),
             green ? QStringLiteral("keyGreenEdge") : QStringLiteral("lightHot"));
}

QString floatingKeySheet(const QWidget* scope, int fontPx)
{
    const auto& theme = ThemeManager::instance();
    QColor ground = theme.color(scope, QStringLiteral("color.spectrum.zoomButton.disabled.background"));
    ground.setAlpha(180);
    const auto onGround = [&](const QString& token) {
        ThemeGradient glass = theme.gradient(scope, token);
        if (glass.stops.isEmpty()) {
            const QColor flat = theme.color(scope, token);
            glass.stops = {{0.0, flat}, {1.0, flat}};
        }
        QString css = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1");
        for (const auto& stop : glass.stops) {
            const double over = stop.color.alphaF();
            const double alpha = over + ground.alphaF() * (1.0 - over);
            const auto part = [&](double top, double under) {
                return alpha <= 0.0 ? 0
                    : qRound(255.0 * (top * over + under * ground.alphaF() * (1.0 - over)) / alpha);
            };
            css += QStringLiteral(", stop:%1 rgba(%2, %3, %4, %5)").arg(stop.at)
                       .arg(part(stop.color.redF(), ground.redF()))
                       .arg(part(stop.color.greenF(), ground.greenF()))
                       .arg(part(stop.color.blueF(), ground.blueF()))
                       .arg(qRound(255.0 * alpha));
        }
        return css + QLatin1Char(')');
    };
    QString sheet = keySheet(fontPx);
    for (const char* name : {"key", "keyHover", "keyBlue", "keyOff"}) {
        const QString token = QStringLiteral("color.vfoFlag.") + QLatin1String(name);
        sheet.replace(QStringLiteral("background: {{%1}}").arg(token), QStringLiteral("background: ") + onGround(token));
    }
    return sheet;
}

QString bandKeySheet()
{
    // The current band has a heavier edge, as on the flat themes.
    return keySheet(11) + QStringLiteral(
        "QPushButton:checked { border: 2px solid {{color.vfoFlag.lightHot}}; }");
}

QString openKeySheet(int fontPx)
{
    return QStringLiteral(
        "QPushButton { background: {{color.vfoFlag.keyBlue}}; color: {{color.vfoFlag.inkHot}};"
        " border: 1px solid {{color.vfoFlag.lightHot}}; border-radius: 6px;"
        " font-size: %1px; font-weight: bold; }").arg(fontPx);
}

QString amberKeySheet(int fontPx)
{
    return QStringLiteral(
        "QPushButton { background: {{color.vfoFlag.key}}; border: 1px solid {{color.vfoFlag.keyAmberEdge}};"
        " border-radius: 6px; color: {{color.vfoFlag.keyAmberInk}}; font-size: %1px; font-weight: bold;"
        " padding: 1px 4px; }"
        "QPushButton:hover { background: {{color.vfoFlag.keyAmber}}; color: {{color.vfoFlag.inkHot}}; }"
        "QPushButton:disabled { background: {{color.vfoFlag.keyOff}}; color: {{color.vfoFlag.inkDim}};"
        " border: 1px solid {{color.vfoFlag.lineDim}}; }").arg(fontPx);
}

QString swatchSheet(const QString& colorHex)
{
    return QStringLiteral(
        "QPushButton { background: %1; border: 1px solid {{color.vfoFlag.chromeMid}}; border-radius: 6px; }"
        "QPushButton:hover { border: 1px solid {{color.vfoFlag.lightHot}}; }").arg(colorHex);
}

static QString textSheet(const char* token, int fontPx, const char* more)
{
    return QStringLiteral("QLabel { background: transparent; border: none;"
                          " color: {{color.vfoFlag.%1}}; font-size: %2px; %3 }")
        .arg(QLatin1String(token)).arg(fontPx).arg(QLatin1String(more));
}

QString labelSheet(int fontPx, bool bold)
{
    return textSheet("inkDim", fontPx, bold ? "font-weight: bold;" : "");
}

QString valueSheet(int fontPx)
{
    return textSheet("ink", fontPx, "min-width: 24px;");
}

QString headingSheet(int fontPx)
{
    return textSheet("digitMid", fontPx, "font-weight: bold;");
}

QString amberLabelSheet(int fontPx)
{
    return textSheet("keyAmberInk", fontPx, "");
}

QString ruleSheet()
{
    return QStringLiteral(
        "QFrame { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 {{color.vfoFlag.light}},"
        " stop:1 {{color.vfoFlag.lineDim}}); max-height: 1px; border: none; }");
}

QString checkSheet(int fontPx, bool amber)
{
    return QStringLiteral(
        "QCheckBox { background: transparent; color: {{color.vfoFlag.%1}}; font-size: %2px;"
        " font-weight: bold; }"
        "QCheckBox::indicator { width: 11px; height: 11px; border: 1px solid {{color.vfoFlag.%3}};"
        " border-radius: 3px; background: {{color.vfoFlag.wellBottom}}; }"
        "QCheckBox::indicator:checked { background: qradialgradient(cx:0.5, cy:0.5, radius:0.5,"
        " fx:0.5, fy:0.5, stop:0 {{color.vfoFlag.%3}}, stop:0.6 {{color.vfoFlag.%3}},"
        " stop:0.75 {{color.vfoFlag.wellBottom}}); }"
        "QCheckBox::indicator:disabled { border: 1px solid {{color.vfoFlag.lineDim}}; }")
        .arg(amber ? QStringLiteral("keyAmberInk") : QStringLiteral("ink")).arg(fontPx)
        .arg(amber ? QStringLiteral("keyAmberEdge") : QStringLiteral("chromeMid"));
}

QString amberFieldSheet(int fontPx)
{
    return QStringLiteral(
        "QDoubleSpinBox { background: {{color.vfoFlag.wellBottom}};"
        " border: 1px solid {{color.vfoFlag.keyAmberEdge}}; border-radius: 4px;"
        " color: {{color.vfoFlag.keyAmberInk}}; font-size: %1px; padding: 0 2px; }"
        "QDoubleSpinBox:disabled { background: {{color.vfoFlag.keyOff}}; color: {{color.vfoFlag.inkDim}};"
        " border: 1px solid {{color.vfoFlag.lineDim}}; }").arg(fontPx);
}

QString scrollBarSheet()
{
    return QStringLiteral(
        "QScrollBar:vertical { background: transparent; width: 8px; margin: 4px 1px; border: none; }"
        "QScrollBar::handle:vertical { background: {{color.vfoFlag.line}}; border-radius: 3px;"
        " min-height: 24px; }"
        "QScrollBar::handle:vertical:hover { background: {{color.vfoFlag.chromeMid}}; }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }"
        "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }");
}

bool GlassCard::paint(QWidget* widget)
{
    if (!vfoglass::isEnabled(widget)) {
        return false;
    }
    const qreal dpr = widget->devicePixelRatioF();
    const QSize pixels = (QSizeF(widget->size()) * dpr).toSize();
    if (pixels.isEmpty()) {
        return true;
    }
    if (m_pixmap.size() != pixels) {
        m_pixmap = QPixmap(pixels);
        m_pixmap.setDevicePixelRatio(dpr);
        m_pixmap.fill(Qt::transparent);
        QPainter painter(&m_pixmap);
        const auto palette = vfoglass::paletteFor(widget);
        // Much denser than the flag, about 98 % opaque like the main menu: the
        // panels hold small text and always sit over the spectrum.
        QColor backing = palette.glassBottom;
        backing.setAlphaF(0.93f);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(Qt::NoPen);
        painter.setBrush(backing);
        painter.drawRoundedRect(QRectF(widget->rect()).adjusted(0.5, 0.5, -0.5, -0.5), 6.0, 6.0);
        vfoglass::paintObsidianCard(painter, QRectF(widget->rect()), palette,
                                    vfoglass::ObsidianVariant::Clear, {}, vfoglass::Edge::None,
                                    false, false);
    }
    QPainter(widget).drawPixmap(0, 0, m_pixmap);
    return true;
}

GlassPanel::GlassPanel(QWidget* parent)
    : QWidget(parent)
{
    // Qt draws a style sheet's background by itself only on a plain QWidget.
    setAttribute(Qt::WA_StyledBackground);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this] {
        m_card.reset();
        update();
    });
}

void GlassPanel::paintEvent(QPaintEvent* event)
{
    // A flat theme's frame comes from the style sheet.
    if (!m_card.paint(this)) {
        QWidget::paintEvent(event);
    }
}

} // namespace AetherSDR::panmenu
