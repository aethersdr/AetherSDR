#include "PlasmaPanel.h"

#include "CanonWindow.h"
#include "GroundContrast.h"
#include "PlasmaArtwork.h"
#include "PlasmaControls.h"
#include "core/AppSettings.h"
#include "core/ColorContrast.h"
#include "core/ThemeManager.h"

#include <QCache>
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
constexpr QMargins kBarEdge(0, 2, 0, 2);  // a bar's or a heading's own line
constexpr int kHeadingKilobytes = 8 * 1024;

// What text on a see-through heading has behind it.
struct Below {
    QList<QColor> sampled;
    QList<QColor> all;      // the darkest and the lightest of every pixel
};
constexpr int kPanelsBelow = 64;

struct State {
    QList<QPointer<PlasmaPanel>> panels;
    QString theme;        // what `percent` belongs to
    int percent{-1};
    bool unsaved{false};
    QCache<QString, QPixmap> headings{kHeadingKilobytes};
    QCache<QString, Below> below{kPanelsBelow};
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

QList<QColor> inksOn(const QWidget* scope)
{
    const ThemeManager& theme = ThemeManager::instance();
    return {theme.color(scope, QStringLiteral("color.text.primary")),
            theme.color(scope, QStringLiteral("color.text.secondary")),
            theme.color(scope, QStringLiteral("color.accent"))};
}

// The title bar and the status bar report in these as well.
QList<QColor> signalInks(const QWidget* scope)
{
    QList<QColor> inks;
    for (const char* token : {"status.good", "status.warning", "status.danger", "accent.danger",
                              "networkQuality.excellent", "networkQuality.good",
                              "networkQuality.fair", "networkQuality.poor",
                              "networkQuality.off"}) {
        const QColor ink = ThemeManager::instance().color(
            scope, QLatin1String("color.") + QLatin1String(token));
        if (ink.isValid()) {
            inks.append(ink);
        }
    }
    return inks;
}

bool isReadable(const QList<QColor>& inks, const QList<QColor>& seen)
{
    return std::all_of(inks.cbegin(), inks.cend(), [&seen](const QColor& ink) {
        return worstContrast(ink, seen) >= kTextContrast;
    });
}

// The darkest and the lightest color of `drawn`, at `opacity`, over each of `behind`.
QList<QColor> extremes(const QImage& drawn, const QList<QColor>& behind, double opacity = 1.0)
{
    QColor darkest;
    QColor lightest;
    const int step = qMax(5, qMax(drawn.width(), drawn.height()) / 120);   // enough for a large window
    const int border = qRound(6 * drawn.devicePixelRatio());
    for (int y = border; y < drawn.height() - border; y += step) {
        for (int x = border; x < drawn.width() - border; x += step) {
            const QColor c = drawn.pixelColor(x, y);
            for (const QColor& under : behind) {
                const QColor seen = mix(under, c, c.alphaF() * opacity);
                if (!darkest.isValid() || relativeLuminance(seen) < relativeLuminance(darkest)) {
                    darkest = seen;
                }
                if (!lightest.isValid() || relativeLuminance(seen) > relativeLuminance(lightest)) {
                    lightest = seen;
                }
            }
        }
    }
    return darkest.isValid() ? QList<QColor>{darkest, lightest} : QList<QColor>();
}

// Lays the window color over `ground`, which lies on the backdrop, until text
// can be read on it. Returns the darkest and the lightest color then seen.
QList<QColor> coverUntilReadable(QPixmap* ground, const QWidget* scope, const QRect& area,
                                 const QList<QColor>& inks, const QMargins& margins)
{
    const Backdrop behind = backdrop(scope);
    const QColor window = ThemeManager::instance().color(scope, QStringLiteral("color.background.app"));
    const QList<QColor> drawn = extremes(ground->toImage().convertToFormat(QImage::Format_ARGB32),
                                         {behind.top, behind.bottom, behind.light});
    if (drawn.isEmpty()) {
        return {window};
    }
    for (int cover = 0;; cover += 5) {
        const double share = cover / 100.0;
        const QList<QColor> seen{mix(drawn.first(), window, share), mix(drawn.last(), window, share)};
        if (cover < 100 && !isReadable(inks, seen)) {
            continue;
        }
        if (cover > 0) {
            QPainter over(ground);
            over.setOpacity(share);
            over.fillRect(area, window);
        }
        // Those samples are for the ground as a whole. A thin line can lie between them.
        keepReadable(ground, margins, {behind.top, behind.bottom, behind.light}, window, inks,
                     kTextContrast);
        return seen;
    }
}

// The style's panel, see-through as the operator set it.
QPixmap panelArtwork(const QWidget* scope, const QSize& size, qreal scale,
                     QList<QColor>* seen = nullptr)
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
    const QList<QColor> colors = coverUntilReadable(&ground, scope, area.adjusted(1, 1, -1, -1),
                                                    inksOn(scope), kNoText);
    if (seen) {
        *seen = colors;
    }
    return ground;
}

// The applet or the window whose panel `bar` lies on.
const QWidget* panelHost(const QWidget* bar)
{
    for (const QWidget* w = bar->parentWidget(); w; w = w->parentWidget()) {
        if (w->isWindow() || w->findChild<PlasmaPanel*>(QString(), Qt::FindDirectChildrenOnly)) {
            return w;
        }
    }
    return bar->window();
}

// What lies below a heading: the style's panel over the backdrop.
Below panelBelow(const QWidget* host, qreal scale)
{
    const QString key = QStringLiteral("%1|%2x%3@%4|%5")
        .arg(ThemeManager::instance().containerPathFor(host)).arg(host->width())
        .arg(host->height()).arg(scale).arg(PlasmaPanel::transparency());
    if (const Below* known = state().below.object(key)) {
        return *known;
    }
    Below result;
    const QPixmap panel = panelArtwork(host, host->size(), scale, &result.sampled);
    const Backdrop behind = backdrop(host);
    result.all = seenColors(panel, kNoText, {behind.top, behind.bottom, behind.light});
    state().below.insert(key, new Below(result));
    return result;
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

bool PlasmaPanel::paintBar(QPainter& p, const QWidget* scope, const QSize& size, Qt::Edge edge)
{
    PlasmaArtwork* artwork = PlasmaControls::artwork();
    if (!artwork || !artwork->hasBar(edge)) {
        return false;
    }
    const qreal scale = p.device()->devicePixelRatioF();
    const QRect area(QPoint(), size);
    QPixmap bar((QSizeF(size) * scale).toSize());
    bar.setDevicePixelRatio(scale);
    bar.fill(Qt::transparent);
    QPainter painter(&bar);
    artwork->drawBar(&painter, area, edge, transparency() / 100.0);
    painter.end();
    coverUntilReadable(&bar, scope, area, inksOn(scope) + signalInks(scope), kBarEdge);
    paintBackdrop(&p, scope, area);
    p.drawPixmap(0, 0, bar);
    return true;
}

bool PlasmaPanel::paintHeading(QPainter& p, const QWidget* bar, bool onPanel)
{
    const QString image = QStringLiteral("widgets/plasmoidheading");
    const QString prefix = QStringLiteral("header");
    PlasmaArtwork* artwork = PlasmaControls::artwork();
    if (!active() || !artwork->hasFrame(image, prefix)) {
        return false;
    }
    const qreal scale = p.device()->devicePixelRatioF();
    const QSize pixels = (QSizeF(bar->size()) * scale).toSize();
    if (pixels.isEmpty()) {
        return true;
    }
    const QWidget* host = panelHost(bar);
    const QString key = QStringLiteral("%1|%2x%3@%4|%5|%6|%7x%8")
        .arg(ThemeManager::instance().containerPathFor(bar)).arg(pixels.width())
        .arg(pixels.height()).arg(scale).arg(onPanel).arg(transparency())
        .arg(host->width()).arg(host->height());
    QCache<QString, QPixmap>& kept = state().headings;
    if (const QPixmap* known = kept.object(key)) {
        p.drawPixmap(0, 0, *known);
        return true;
    }

    const QRect area(QPoint(), bar->size());
    QPixmap strip(pixels);
    strip.setDevicePixelRatio(scale);
    strip.fill(Qt::transparent);
    QPainter painter(&strip);
    artwork->drawFrame(&painter, image, prefix, area);
    painter.end();
    // What lies below it can be read on, so a strip that can't be is thinned.
    const QColor window = ThemeManager::instance().color(bar, QStringLiteral("color.background.app"));
    const Below behind = onPanel ? panelBelow(host, scale)
                                 : Below{{window}, {window}};
    const QImage drawn = strip.toImage().convertToFormat(QImage::Format_ARGB32);
    // It fades with the panel where the operator wants that clearer.
    const qreal own = artwork->panelTransparency();
    const qreal clear = transparency() / 100.0;
    int percent = clear > own && onPanel ? qRound(100 * (1.0 - clear) / (1.0 - own)) : 100;
    while (percent > 0 && !isReadable(inksOn(bar), extremes(drawn, behind.sampled, percent / 100.0))) {
        percent = qMax(0, percent - 10);
    }
    QPixmap heading(pixels);
    heading.setDevicePixelRatio(scale);
    heading.fill(onPanel ? QColor(Qt::transparent) : window);
    painter.begin(&heading);
    painter.setOpacity(percent / 100.0);
    painter.drawPixmap(0, 0, strip);
    painter.end();
    keepReadable(&heading, kBarEdge, behind.all, window, inksOn(bar), kTextContrast);
    p.drawPixmap(0, 0, heading);
    kept.insert(key, new QPixmap(heading), qMax(1, pixels.width() * pixels.height() * 4 / 1024));
    return true;
}

void PlasmaPanel::forgetHeadings()
{
    state().headings.clear();
    state().below.clear();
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
