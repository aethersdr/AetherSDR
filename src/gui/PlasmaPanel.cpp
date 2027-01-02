#include "PlasmaPanel.h"

#include "CanonWindow.h"
#include "GroundContrast.h"
#include "PlasmaArtwork.h"
#include "PlasmaControls.h"
#include "core/AppSettings.h"
#include "core/ColorContrast.h"
#include "core/ThemeManager.h"

#include <QEvent>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLinearGradient>
#include <QPainter>
#include <QPointer>
#include <QRadialGradient>

#include <algorithm>
#include <optional>

namespace AetherSDR {
namespace {

const QString kSettingsKey = QStringLiteral("PlasmaPanels");
const QString kTransparency = QStringLiteral("transparency");
constexpr double kTextContrast = 4.55;   // 4.5 in docs/a11y.md, and rounding

constexpr QMargins kNoText(6, 6, 6, 6);   // a panel's border

struct State {
    QList<QPointer<PlasmaPanel>> panels;
    QString theme;        // what `percent` belongs to
    int percent{-1};
    bool unsaved{false};
};

State& state()
{
    static State s;
    return s;
}

QJsonObject settings()
{
    return QJsonDocument::fromJson(
               AppSettings::instance().value(kSettingsKey).toString().toUtf8()).object();
}

// No value goes back to the style's own.
void storeTransparency(const QString& theme, std::optional<int> percent)
{
    QJsonObject all = settings();
    QJsonObject each = all.value(kTransparency).toObject();
    if (percent) {
        each.insert(theme, *percent);
    } else {
        each.remove(theme);
    }
    all.insert(kTransparency, each);
    AppSettings::instance().setValue(
        kSettingsKey, QString::fromUtf8(QJsonDocument(all).toJson(QJsonDocument::Compact)));
    AppSettings::instance().save();
}

struct Backdrop {
    QColor top;
    QColor bottom;
    QColor light;
};

// Window colors with a glow of the highlight color, as far as text can still be
// read on them.
Backdrop backdrop(const QWidget* scope)
{
    const ThemeManager& theme = ThemeManager::instance();
    const QColor window = theme.color(scope, QStringLiteral("color.background.app"));
    const QColor text = theme.color(scope, QStringLiteral("color.text.secondary"));
    const QColor accent = theme.color(scope, QStringLiteral("color.accent"));
    const auto safe = [&](const QColor& wanted) {
        return moveUntil(wanted, window, [&text](const QColor& tried) {
            return contrastRatio(text, tried) >= kTextContrast;
        });
    };
    const QColor deep = contrastRatio(window, Qt::white) > contrastRatio(window, Qt::black)
        ? QColor(Qt::black) : mix(window, accent, 0.5);
    return {safe(mix(window, accent, 0.30)), safe(mix(window, deep, 0.35)),
            safe(mix(window, accent, 0.45))};
}

void paintBackdrop(QPainter* painter, const QWidget* scope, const QRectF& r)
{
    const Backdrop colors = backdrop(scope);
    QLinearGradient body(r.topLeft(), r.bottomLeft());
    body.setColorAt(0.0, colors.top);
    body.setColorAt(1.0, colors.bottom);
    painter->fillRect(r, body);
    QColor clear = colors.light;
    clear.setAlpha(0);
    QRadialGradient glow(QPointF(r.width() * 0.8, r.height() * 0.35), qMax(r.width(), r.height() * 0.4));
    glow.setColorAt(0.0, colors.light);
    glow.setColorAt(1.0, clear);
    painter->fillRect(r, glow);
}

// The style's panel, see-through as the operator set it.
QPixmap panelArtwork(const QWidget* scope, const QSize& size, qreal scale)
{
    const QRect area(QPoint(), size);
    QPixmap ground((QSizeF(size) * scale).toSize());
    ground.setDevicePixelRatio(scale);
    ground.fill(Qt::transparent);
    QPainter painter(&ground);
    PlasmaControls::artwork()->drawPanel(&painter, area, QPixmap(),
                                         PlasmaPanel::transparency() / 100.0);
    painter.end();

    // Text lies right on this. Where the artwork, over the backdrop, leaves it
    // too little contrast, the window color is laid over the artwork.
    const Backdrop behind = backdrop(scope);
    const ThemeManager& theme = ThemeManager::instance();
    const QList<QColor> inks{theme.color(scope, QStringLiteral("color.text.primary")),
                             theme.color(scope, QStringLiteral("color.text.secondary")),
                             theme.color(scope, QStringLiteral("color.accent"))};
    const QColor window = theme.color(scope, QStringLiteral("color.background.app"));
    const QImage drawn = ground.toImage().convertToFormat(QImage::Format_ARGB32);
    QColor darkest;
    QColor lightest;
    const int step = qMax(5, qMax(drawn.width(), drawn.height()) / 120);   // enough for a large window
    const int border = qRound(6 * ground.devicePixelRatio());
    for (int y = border; y < drawn.height() - border; y += step) {
        for (int x = border; x < drawn.width() - border; x += step) {
            const QColor c = drawn.pixelColor(x, y);
            for (const QColor& under : {behind.top, behind.bottom, behind.light}) {
                const QColor seen = mix(under, c, c.alphaF());
                if (!darkest.isValid() || relativeLuminance(seen) < relativeLuminance(darkest)) {
                    darkest = seen;
                }
                if (!lightest.isValid() || relativeLuminance(seen) > relativeLuminance(lightest)) {
                    lightest = seen;
                }
            }
        }
    }
    if (!darkest.isValid()) {
        return ground;
    }
    for (int cover = 0; cover <= 100; cover += 5) {
        const double share = cover / 100.0;
        const QList<QColor> seen{mix(darkest, window, share), mix(lightest, window, share)};
        const bool readable = std::all_of(inks.cbegin(), inks.cend(), [&seen](const QColor& ink) {
            return worstContrast(ink, seen) >= kTextContrast;
        });
        if (readable || cover == 100) {
            if (cover > 0) {
                QPainter over(&ground);
                over.setOpacity(share);
                over.setCompositionMode(QPainter::CompositionMode_SourceOver);
                over.fillRect(area.adjusted(1, 1, -1, -1), window);
            }
            break;
        }
    }
    // The samples above are for the panel as a whole. A thin line can lie between them.
    keepReadable(&ground, kNoText, {behind.top, behind.bottom, behind.light}, window, inks,
                 kTextContrast);
    return ground;
}

} // namespace

PlasmaPanel::PlasmaPanel(QWidget* host, Kind kind)
    : QWidget(host), m_kind(kind)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
    host->installEventFilter(this);
    state().panels.append(this);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, &PlasmaPanel::refresh);
    refresh();
}

bool PlasmaPanel::active()
{
    const PlasmaArtwork* artwork = PlasmaControls::artwork();
    return artwork && artwork->hasPanel();
}

QList<QColor> PlasmaPanel::backdropColors()
{
    const Backdrop colors = backdrop(nullptr);
    return {colors.top, colors.bottom, colors.light};
}

int PlasmaPanel::defaultTransparency()
{
    return active() ? qRound(PlasmaControls::artwork()->panelTransparency() * 100) : 0;
}

int PlasmaPanel::transparency()
{
    State& s = state();
    const QString theme = ThemeManager::instance().activeTheme();
    if (s.percent < 0 || s.theme != theme) {
        savePendingTransparency();   // the last style's
        s.theme = theme;
        s.percent = qBound(0, settings().value(kTransparency).toObject()
                                  .value(theme).toInt(defaultTransparency()), 100);
    }
    return s.percent;
}

void PlasmaPanel::previewTransparency(int percent)
{
    (void)transparency();   // settles which style this is for
    state().unsaved = true;
    showTransparency(percent);
}

void PlasmaPanel::showTransparency(int percent)
{
    State& s = state();
    s.percent = qBound(0, percent, 100);
    s.panels.removeAll(nullptr);
    for (const QPointer<PlasmaPanel>& panel : std::as_const(s.panels)) {
        panel->m_ground = QPixmap();
        panel->update();
    }
    emit CanonGround::instance().changed();
}

void PlasmaPanel::savePendingTransparency()
{
    State& s = state();
    if (s.unsaved) {
        s.unsaved = false;
        storeTransparency(s.theme, s.percent);
    }
}

void PlasmaPanel::resetTransparency()
{
    (void)transparency();   // settles which style this is for
    state().unsaved = false;
    storeTransparency(state().theme, std::nullopt);
    showTransparency(defaultTransparency());
}

void PlasmaPanel::paintGround(QPainter& p, const QWidget* scope, const QSize& size, qreal radius)
{
    const qreal scale = p.device()->devicePixelRatioF();
    const QRect area(QPoint(), size);
    const QPixmap panel = panelArtwork(scope, size, scale);
    QPixmap ground(panel.size());
    ground.setDevicePixelRatio(scale);
    ground.fill(Qt::transparent);
    QPainter painter(&ground);
    paintBackdrop(&painter, scope, area);
    painter.drawPixmap(0, 0, panel);
    // The hairline every window of ours has: a dialog the color of the window
    // behind it has no other edge.
    const QColor line = ThemeManager::instance().color(scope, QStringLiteral("color.canon.lineHi"));
    if (radius > 0) {
        PlasmaArtwork* artwork = PlasmaControls::artwork();
        const QPixmap shape = artwork->panelShape(size, scale);
        QPixmap rim = shape;
        QPainter trace(&rim);
        trace.setCompositionMode(QPainter::CompositionMode_SourceIn);
        trace.fillRect(area, line);
        trace.setCompositionMode(QPainter::CompositionMode_DestinationOut);
        trace.drawPixmap(1, 1, artwork->panelShape(size - QSize(2, 2), scale));
        trace.end();
        painter.setCompositionMode(QPainter::CompositionMode_DestinationIn);
        painter.drawPixmap(0, 0, shape);
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
        painter.drawPixmap(0, 0, rim);
    } else {
        painter.setPen(line);
        painter.drawRect(area.adjusted(0, 0, -1, -1));
    }
    painter.end();
    p.drawPixmap(0, 0, ground);
}

void PlasmaPanel::refresh()
{
    m_ground = QPixmap();
    setGeometry(parentWidget()->rect());
    setVisible(active());
    lower();
    update();
}

bool PlasmaPanel::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == parentWidget() && event->type() == QEvent::Resize) {
        setGeometry(parentWidget()->rect());
    }
    return QWidget::eventFilter(watched, event);
}

bool PlasmaPanel::isInsideApplet() const
{
    for (const QWidget* w = parentWidget()->parentWidget(); w; w = w->parentWidget()) {
        for (QObject* child : w->children()) {
            const auto* panel = qobject_cast<PlasmaPanel*>(child);
            if (panel && panel->m_kind == Kind::Applet) {
                return true;
            }
        }
    }
    return false;
}

bool PlasmaPanel::isInRail() const
{
    for (const QWidget* w = parentWidget()->parentWidget(); w; w = w->parentWidget()) {
        for (QObject* child : w->children()) {
            const auto* panel = qobject_cast<PlasmaPanel*>(child);
            if (panel && panel->m_kind == Kind::Rail) {
                return true;
            }
        }
    }
    return false;
}

void PlasmaPanel::paintEvent(QPaintEvent*)
{
    if (!active() || (m_kind == Kind::Applet && isInsideApplet())) {
        return;   // an applet inside an applet lies on that one's panel
    }
    const qreal scale = devicePixelRatioF();
    const QSize pixels = (QSizeF(size()) * scale).toSize();
    if (pixels.isEmpty()) {
        return;
    }
    if (m_ground.size() != pixels) {
        if (m_kind == Kind::Rail) {
            m_ground = QPixmap(pixels);
            m_ground.setDevicePixelRatio(scale);
            QPainter painter(&m_ground);
            paintBackdrop(&painter, parentWidget(), rect());
        } else {
            m_ground = panelArtwork(parentWidget(), size(), scale);
        }
    }
    QPainter painter(this);
    if (m_kind == Kind::Applet && !isInRail()) {
        paintBackdrop(&painter, parentWidget(), rect());   // popped out, or over the spectrum
    }
    painter.drawPixmap(0, 0, m_ground);
}

} // namespace AetherSDR
