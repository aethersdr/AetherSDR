#include "VfoFlagGlass.h"

#include "core/ThemeManager.h"

#include <QFontMetricsF>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <QWidget>

#include <algorithm>
#include <cmath>

namespace AetherSDR::vfoglass {

namespace {

constexpr double kRadius = 9.0;
constexpr double kReflectionHeight = 46.0;  // of the glass, however tall the flag grows

QPainterPath rounded(const QRectF& rect, double radius)
{
    QPainterPath path;
    path.addRoundedRect(rect, radius, radius);
    return path;
}

// Polished metal: sky, a hard horizon, ground.
QLinearGradient chrome(const QRectF& rect, const Palette& c)
{
    QLinearGradient g(rect.topLeft(), rect.bottomLeft() + QPointF(rect.width() * 0.16, 0.0));
    g.setColorAt(0.00, c.chromeHigh);
    g.setColorAt(0.16, c.chromeMid);
    g.setColorAt(0.44, c.chromeLow);
    g.setColorAt(0.50, c.chromeHorizon);
    g.setColorAt(0.54, c.chromeHigh);
    g.setColorAt(0.72, c.chromeMid);
    g.setColorAt(1.00, c.chromeLow);
    return g;
}

void bloom(QPainter& p, const QPointF& at, double rx, double ry, const QColor& color, double alpha)
{
    QRadialGradient g(QPointF(0.0, 0.0), 1.0);
    g.setColorAt(0.0, withAlpha(color, alpha));
    g.setColorAt(0.35, withAlpha(color, alpha * 0.45));
    g.setColorAt(0.7, withAlpha(color, alpha * 0.10));
    g.setColorAt(1.0, withAlpha(color, 0.0));
    p.save();
    p.translate(at);
    p.scale(rx, ry);
    p.setPen(Qt::NoPen);
    p.setBrush(g);
    p.drawEllipse(QPointF(0.0, 0.0), 1.0, 1.0);
    p.restore();
}

}  // namespace

QColor withAlpha(QColor color, double alpha)
{
    color.setAlphaF(static_cast<float>(color.alphaF() * std::clamp(alpha, 0.0, 1.0)));
    return color;
}

bool isEnabled(const QWidget* widget)
{
    return ThemeManager::instance().value(widget, QStringLiteral("style.chrome"))
        == QLatin1String("2027");
}

Palette paletteFor(const QWidget* widget)
{
    const auto token = [widget](const char* name) {
        return ThemeManager::instance().color(
            widget, QStringLiteral("color.vfoFlag.") + QLatin1String(name));
    };
    Palette c;
    c.glassTop = token("glassTop");
    c.glassMid = token("glassMid");
    c.glassBottom = token("glassBottom");
    c.chromeHigh = token("chromeHigh");
    c.chromeMid = token("chromeMid");
    c.chromeLow = token("chromeLow");
    c.chromeHorizon = token("chromeHorizon");
    c.light = token("light");
    c.lightHot = token("lightHot");
    c.over = token("over");
    c.tx = token("tx");
    c.txHot = token("txHot");
    c.wellTop = token("wellTop");
    c.wellBottom = token("wellBottom");
    c.digitTop = token("digitTop");
    c.digitMid = token("digitMid");
    c.digitBottom = token("digitBottom");
    c.digitGhost = token("digitGhost");
    c.txGem = token("txGem");
    c.txGemHot = token("txGemHot");
    c.inkHot = token("inkHot");
    return c;
}

void paintGlass(QPainter& p, const QRectF& rect, const Palette& c)
{
    const QRectF r = rect.adjusted(0.5, 0.5, -0.5, -0.5);
    QLinearGradient body(r.topLeft(), r.bottomLeft());
    body.setColorAt(0.0, c.glassTop);
    body.setColorAt(std::min(0.5, 40.0 / std::max(1.0, r.height())), c.glassMid);
    body.setColorAt(1.0, c.glassBottom);
    p.setPen(Qt::NoPen);
    p.setBrush(body);
    p.drawPath(rounded(r, kRadius));
}

void paintLight(QPainter& p, const QRectF& rect, const Palette& c, double level, bool onAir)
{
    const QColor color = onAir ? c.tx : c.light;
    const double strength = onAir ? 1.0 : std::clamp(level, 0.0, 1.0);
    p.save();
    p.setClipPath(rounded(rect.adjusted(1.0, 1.0, -1.0, -1.0), kRadius - 1.0));
    bloom(p, {rect.center().x(), rect.bottom() + 6.0}, rect.width() * 0.62,
          std::min(96.0, rect.height() * 0.85), color, 0.14 + 0.46 * strength);
    bloom(p, {rect.center().x(), rect.bottom() + 1.0}, rect.width() * 0.34, 16.0,
          onAir ? c.txHot : c.lightHot, 0.10 + 0.42 * strength);
    p.restore();
}

void paintRim(QPainter& p, const QRectF& rect, const Palette& c, const QColor& slice, Edge edge)
{
    const QRectF r = rect.adjusted(0.5, 0.5, -0.5, -0.5);
    p.setRenderHint(QPainter::Antialiasing, true);

    // A window's reflection across the top of the pane, cut by a slow curve.
    const double h = std::min(kReflectionHeight, r.height() * 0.45);
    QPainterPath sweep(r.topLeft());
    sweep.lineTo(r.topRight());
    sweep.lineTo(r.right(), r.top() + h * 0.42);
    sweep.cubicTo(r.right() - r.width() * 0.35, r.top() + h * 0.62,
                  r.left() + r.width() * 0.35, r.top() + h * 0.70, r.left(), r.top() + h);
    sweep.closeSubpath();
    QLinearGradient sheen(r.topLeft(), QPointF(r.left(), r.top() + h));
    sheen.setColorAt(0.0, withAlpha(c.chromeHigh, 0.20));
    sheen.setColorAt(0.5, withAlpha(c.chromeHigh, 0.07));
    sheen.setColorAt(1.0, withAlpha(c.chromeHigh, 0.035));
    p.save();
    p.setClipPath(rounded(r.adjusted(1.5, 1.5, -1.5, -1.5), kRadius - 1.5));
    p.fillPath(sweep, sheen);
    p.restore();

    // The rim, with a dark line on either side so that it stands off both the
    // glass and a bright trace behind it.
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(withAlpha(c.chromeHorizon, 0.9), 1.0));
    p.drawPath(rounded(r, kRadius));
    p.setPen(QPen(QBrush(chrome(r, c)), 2.2));
    p.drawPath(rounded(r.adjusted(1.5, 1.5, -1.5, -1.5), kRadius - 1.5));
    p.setPen(QPen(withAlpha(c.chromeHorizon, 0.75), 1.0));
    p.drawPath(rounded(r.adjusted(3.0, 3.0, -3.0, -3.0), kRadius - 3.0));

    // Two highlights where the rim turns toward the light.
    p.save();
    p.setClipPath(rounded(r, kRadius) - rounded(r.adjusted(2.8, 2.8, -2.8, -2.8), kRadius - 2.8));
    bloom(p, r.topLeft() + QPointF(26.0, 0.0), 44.0, 7.0, Qt::white, 1.0);
    bloom(p, r.bottomRight() - QPointF(30.0, 0.0), 40.0, 6.0, Qt::white, 0.75);
    p.restore();

    if (edge == Edge::None) {
        return;
    }
    const double x = edge == Edge::Left ? r.left() + 1.2 : r.right() - 1.2;
    const auto seam = [&](double width, double alpha) {
        QLinearGradient g(QPointF(x, r.top()), QPointF(x, r.bottom()));
        g.setColorAt(0.0, withAlpha(slice, 0.0));
        g.setColorAt(0.14, withAlpha(slice, alpha));
        g.setColorAt(0.80, withAlpha(slice, alpha));
        g.setColorAt(1.0, withAlpha(slice, 0.0));
        p.fillRect(QRectF(x - width / 2.0, r.top(), width, r.height()), g);
    };
    p.save();
    p.setClipPath(rounded(r, kRadius));
    seam(13.0, 0.10);
    seam(6.0, 0.24);
    seam(2.0, 1.0);
    p.restore();
}

void paintWell(QPainter& p, const QRectF& rect, const Palette& c, bool onAir)
{
    const QRectF r = rect.adjusted(0.5, 0.5, -0.5, -0.5);
    constexpr double radius = 5.0;
    const QPainterPath shape = rounded(r, radius);
    QLinearGradient fill(r.topLeft(), r.bottomLeft());
    fill.setColorAt(0.0, c.wellTop);
    fill.setColorAt(1.0, c.wellBottom);
    p.setPen(Qt::NoPen);
    p.setBrush(fill);
    p.drawPath(shape);

    p.save();
    p.setClipPath(shape);
    bloom(p, {r.center().x(), r.bottom() + 3.0}, r.width() * 0.6, r.height() * 0.75,
          onAir ? c.tx : c.light, onAir ? 0.42 : 0.24);
    QLinearGradient shade(r.topLeft(), r.topLeft() + QPointF(0.0, 7.0));
    shade.setColorAt(0.0, QColor(0, 0, 0, 190));
    shade.setColorAt(1.0, QColor(0, 0, 0, 0));
    p.fillRect(QRectF(r.left(), r.top(), r.width(), 7.0), shade);
    p.restore();

    // Recessed: the lip is dark above and catches the light below.
    QLinearGradient lip(r.topLeft(), r.bottomLeft());
    lip.setColorAt(0.0, withAlpha(c.chromeHorizon, 1.0));
    lip.setColorAt(0.45, withAlpha(c.chromeLow, 0.65));
    lip.setColorAt(1.0, withAlpha(onAir ? c.txHot : c.chromeHigh, 0.80));
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QBrush(lip), 1.0));
    p.drawPath(shape);
}

void paintDigits(QPainter& p, const QRectF& rect, const QString& text, const QFont& font,
                 const Palette& c, bool onAir, bool ghost)
{
    const QFontMetricsF fm(font);
    const double baseline = rect.center().y() + fm.capHeight() / 2.0;
    const double left = rect.right() - fm.horizontalAdvance(text);
    const double top = baseline - fm.capHeight();

    if (ghost) {
        QString unlit = text;
        for (QChar& ch : unlit) {
            if (ch.isDigit()) {
                ch = QLatin1Char('8');
            }
        }
        QPainterPath path;
        path.addText(QPointF(left, baseline), font, unlit);
        p.fillPath(path, c.digitGhost);
    }

    // The hertz are read last: the same light, turned down.
    const qsizetype cut = text.count(QLatin1Char('.')) > 1 ? text.lastIndexOf(QLatin1Char('.'))
                                                           : text.size();
    const auto light = [&](const QString& part, double x, double strength) {
        if (part.isEmpty()) {
            return;
        }
        QPainterPath path;
        path.addText(QPointF(x, baseline), font, part);
        const QColor halo = onAir ? c.tx : c.light;
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(withAlpha(halo, 0.10 * strength), 9.0, Qt::SolidLine, Qt::RoundCap,
                      Qt::RoundJoin));
        p.drawPath(path);
        p.setPen(QPen(withAlpha(halo, 0.26 * strength), 3.5, Qt::SolidLine, Qt::RoundCap,
                      Qt::RoundJoin));
        p.drawPath(path);
        // Dimmed, not see-through: the unlit segments would outline it.
        const auto lit = [&](const QColor& color) {
            const auto t = static_cast<float>(strength);
            return QColor::fromRgbF(std::lerp(c.wellBottom.redF(), color.redF(), t),
                                    std::lerp(c.wellBottom.greenF(), color.greenF(), t),
                                    std::lerp(c.wellBottom.blueF(), color.blueF(), t));
        };
        QLinearGradient core(QPointF(0.0, top), QPointF(0.0, baseline));
        core.setColorAt(0.0, lit(c.digitTop));
        core.setColorAt(0.48, lit(onAir ? c.txHot : c.digitMid));
        core.setColorAt(0.52, lit(c.digitTop));
        core.setColorAt(1.0, lit(onAir ? c.txHot : c.digitBottom));
        p.fillPath(path, core);
    };
    const QString head = text.left(cut);
    light(head, left, 1.0);
    light(text.mid(cut), left + fm.horizontalAdvance(head), 0.70);
}

void paintTube(QPainter& p, const QRectF& rect, const Palette& c, double fraction, double overAt)
{
    const double radius = rect.height() / 2.0;
    const QPainterPath shape = rounded(rect, radius);
    QLinearGradient hollow(rect.topLeft(), rect.bottomLeft());
    hollow.setColorAt(0.0, c.wellTop);
    hollow.setColorAt(1.0, c.wellBottom);
    p.fillPath(shape, hollow);

    fraction = std::clamp(fraction, 0.0, 1.0);
    const double end = rect.left() + rect.width() * fraction;
    const bool hot = fraction > overAt;
    if (fraction > 0.0) {
        QLinearGradient fill(rect.topLeft(), rect.topRight());
        fill.setColorAt(0.0, withAlpha(c.light, 0.35));
        fill.setColorAt(std::clamp(overAt - 0.02, 0.01, 0.98), c.light);
        fill.setColorAt(std::clamp(overAt + 0.06, 0.02, 0.99), c.over);
        fill.setColorAt(1.0, c.over);
        p.save();
        p.setClipPath(shape);
        p.fillRect(QRectF(rect.left(), rect.top(), end - rect.left(), rect.height()), fill);
        p.restore();
    }

    // The glass over it: a highlight along the top, a lip around.
    QLinearGradient shine(rect.topLeft(), rect.bottomLeft());
    shine.setColorAt(0.0, withAlpha(Qt::white, 0.10));
    shine.setColorAt(0.22, withAlpha(Qt::white, 0.42));
    shine.setColorAt(0.48, withAlpha(Qt::white, 0.05));
    shine.setColorAt(0.80, QColor(0, 0, 0, 70));
    shine.setColorAt(1.0, QColor(0, 0, 0, 20));
    p.fillPath(shape, shine);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QBrush(chrome(rect, c)), 0.8));
    p.setOpacity(0.7);
    p.drawPath(shape);
    p.setOpacity(1.0);
    if (fraction > 0.0) {
        const QPointF tip(std::clamp(end, rect.left() + 1.0, rect.right() - 1.0), rect.center().y());
        bloom(p, tip, 13.0, rect.height() * 1.25, hot ? c.over : c.light, 0.85);
        p.fillRect(QRectF(tip.x() - 0.8, rect.top() + 0.5, 1.6, rect.height() - 1.0),
                   hot ? QColor(Qt::white) : c.lightHot);
    }
}

void paintGem(QPainter& p, const QRectF& rect, const QColor& color, double glow, double radius)
{
    if (glow > 0.0) {
        bloom(p, rect.center(), rect.width() * 0.5 + 9.0, rect.height() * 0.5 + 8.0, color, glow);
    }
    const QRectF r = rect.adjusted(0.5, 0.5, -0.5, -0.5);
    const QPainterPath shape = rounded(r, radius);
    QLinearGradient body(r.topLeft(), r.bottomLeft());
    body.setColorAt(0.0, color.lighter(138));
    body.setColorAt(0.49, color);
    body.setColorAt(0.51, color.darker(122));
    body.setColorAt(1.0, color.lighter(112));
    p.fillPath(shape, body);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QColor(255, 255, 255, 120), 0.8));
    p.drawPath(shape);
}

void paintBead(QPainter& p, const QRectF& rect, const Palette& c, Glyph glyph,
               bool hovered, bool lit, bool enabled)
{
    const QRectF r = rect.adjusted(1.0, 1.0, -1.0, -1.0);
    const bool danger = glyph == Glyph::Close || glyph == Glyph::Record || glyph == Glyph::Locked;
    const QColor glow = danger ? c.tx : c.light;
    QRadialGradient ball(r.center() + QPointF(0.0, r.height() * 0.35), r.width() * 0.75);
    ball.setColorAt(0.0, lit || hovered ? withAlpha(glow, lit ? 0.95 : 0.6) : c.glassTop);
    ball.setColorAt(1.0, c.glassBottom);
    p.setPen(Qt::NoPen);
    p.setBrush(c.glassBottom);
    p.drawEllipse(r);
    p.setBrush(ball);
    p.drawEllipse(r);
    QLinearGradient shine(r.topLeft(), r.center());
    shine.setColorAt(0.0, withAlpha(Qt::white, 0.34));
    shine.setColorAt(1.0, withAlpha(Qt::white, 0.02));
    p.setBrush(shine);
    p.drawEllipse(QRectF(r.left() + 3.0, r.top() + 1.2, r.width() - 6.0, r.height() * 0.44));
    p.setBrush(Qt::NoBrush);
    QLinearGradient ring(r.topLeft(), r.bottomRight());
    ring.setColorAt(0.0, c.chromeHigh);
    ring.setColorAt(0.5, c.chromeLow);
    ring.setColorAt(1.0, c.chromeMid);
    p.setPen(QPen(QBrush(ring), 1.2));
    p.drawEllipse(r);

    const QPointF m = r.center();
    QColor ink = lit || hovered ? QColor(Qt::white)
        : glyph == Glyph::Record ? c.over : c.chromeHigh;
    if (!enabled) {
        ink = withAlpha(c.chromeMid, 0.45);
    }
    const QPen line(ink, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    switch (glyph) {
    case Glyph::Close:
        p.setPen(line);
        p.drawLine(m + QPointF(-2.8, -2.8), m + QPointF(2.8, 2.8));
        p.drawLine(m + QPointF(2.8, -2.8), m + QPointF(-2.8, 2.8));
        break;
    case Glyph::Unlocked:
    case Glyph::Locked: {
        const double lift = glyph == Glyph::Locked ? 0.0 : -1.2;
        QPainterPath shackle;
        shackle.moveTo(m + QPointF(-2.0, 0.0 + lift));
        shackle.lineTo(m + QPointF(-2.0, -1.6 + lift));
        shackle.arcTo(QRectF(m.x() - 2.0, m.y() - 3.8 + lift, 4.0, 4.4), 180.0, -180.0);
        if (glyph == Glyph::Locked) {
            shackle.lineTo(m + QPointF(2.0, 0.0));
        }
        p.setPen(QPen(ink, 1.2, Qt::SolidLine, Qt::RoundCap));
        p.drawPath(shackle);
        p.setPen(Qt::NoPen);
        p.setBrush(ink);
        p.drawRoundedRect(QRectF(m.x() - 3.2, m.y() - 0.2, 6.4, 4.6), 1.0, 1.0);
        break;
    }
    case Glyph::Record:
        p.setPen(Qt::NoPen);
        p.setBrush(ink);
        p.drawEllipse(m, 3.0, 3.0);
        break;
    case Glyph::Play: {
        const QPointF tri[] = {m + QPointF(-2.0, -3.4), m + QPointF(-2.0, 3.4), m + QPointF(3.6, 0.0)};
        p.setPen(Qt::NoPen);
        p.setBrush(ink);
        p.drawPolygon(tri, 3);
        break;
    }
    }
}

}  // namespace AetherSDR::vfoglass
