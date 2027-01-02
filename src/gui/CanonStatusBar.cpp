#include "CanonStatusBar.h"

#include "CanonWindow.h"
#include "HeaderArtwork.h"
#include "core/ThemeManager.h"

#include <QLinearGradient>
#include <QPainter>
#include <QPaintEvent>
#include <QRadialGradient>
#include <QResizeEvent>
#include <algorithm>

namespace AetherSDR {

CanonStatusBar::CanonStatusBar(QWidget* parent)
    : QStatusBar(parent)
{
    const auto redraw = [this] {
        m_backdropCache = QPixmap();
        update();
    };
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, redraw);
    connect(&CanonGround::instance(), &CanonGround::changed, this, redraw);
}

void CanonStatusBar::setSpotlightAnchor(QWidget* anchor)
{
    if (m_spotlightAnchor == anchor) {
        return;
    }
    m_spotlightAnchor = anchor;
    m_backdropCache = QPixmap();
    update();
}

void CanonStatusBar::setTransmitting(bool active)
{
    if (m_transmitting == active) {
        return;
    }
    m_transmitting = active;
    m_backdropCache = QPixmap();
    update();
}

void CanonStatusBar::resizeEvent(QResizeEvent* ev)
{
    QStatusBar::resizeEvent(ev);
    m_backdropCache = QPixmap();
}

qreal CanonStatusBar::spotlightCenterX() const
{
    const qreal w = width();
    if (w <= 0.0) {
        return 0.0;
    }
    if (m_spotlightAnchor && m_spotlightAnchor->isVisible() && m_spotlightAnchor->width() > 0) {
        const QPoint center = m_spotlightAnchor->mapTo(this, m_spotlightAnchor->rect().center());
        return std::clamp<qreal>(center.x(), 40.0, qMax<qreal>(40.0, w - 40.0));
    }
    return w * 0.5;
}

void CanonStatusBar::rebuildBackdrop()
{
    const qreal dpr = devicePixelRatioF();
    const QSize pixelSize = size() * dpr;
    if (pixelSize.isEmpty()) {
        return;
    }

    auto& theme = ThemeManager::instance();
    m_backdropSpotlightX = spotlightCenterX();
    m_backdropCache = QPixmap(pixelSize);
    m_backdropCache.setDevicePixelRatio(dpr);
    const QColor fallbackBg = theme.color(this, QStringLiteral("color.background.0"));
    m_backdropCache.fill(fallbackBg.isValid() ? fallbackBg : Qt::black);

    QPainter p(&m_backdropCache);
    p.setRenderHint(QPainter::Antialiasing, true);

    const qreal w = width();
    const qreal h = height();

    // 1. Obsidian-mirror vertical gradient.
    QLinearGradient bg(0.0, 0.0, 0.0, h);
    bg.setColorAt(0.0, theme.color(this, QStringLiteral("color.statusbar.gradientTop")));
    bg.setColorAt(1.0, theme.color(this, QStringLiteral("color.statusbar.gradientBottom")));
    p.fillRect(QRectF(0.0, 0.0, w, h), bg);

    // 2. Soft elliptical horizon glow pooled directly behind the station label.
    {
        const QColor core = theme.color(
            this, m_transmitting ? QStringLiteral("color.statusbar.horizonTxCore")
                                 : QStringLiteral("color.statusbar.horizonCore"));
        const QColor outer = theme.color(
            this, m_transmitting ? QStringLiteral("color.statusbar.horizonTxOuter")
                                 : QStringLiteral("color.statusbar.horizonOuter"));
        QColor clear = outer;
        clear.setAlpha(0);

        const qreal rx = 185.0;
        const qreal ry = 24.0;
        p.save();
        p.translate(m_backdropSpotlightX, h - 7.0);
        p.scale(1.0, ry / rx);
        QRadialGradient bloom(QPointF(0.0, 0.0), rx);
        bloom.setColorAt(0.0, core);
        bloom.setColorAt(0.35, outer);
        bloom.setColorAt(1.0, clear);
        p.setPen(Qt::NoPen);
        p.setBrush(bloom);
        p.drawEllipse(QPointF(0.0, 0.0), rx, rx);
        p.restore();
    }

    // 3. Delicate 1 px caustic top hairline peaking right above the station label.
    if (w > 0.0) {
        const QColor edgeBase = theme.color(
            this, m_transmitting ? QStringLiteral("color.statusbar.causticEdgeTx")
                                 : QStringLiteral("color.statusbar.causticEdge"));
        const QColor edgePeak = theme.color(
            this, m_transmitting ? QStringLiteral("color.statusbar.causticEdgeTxPeak")
                                 : QStringLiteral("color.statusbar.causticEdgePeak"));
        const qreal ratio = std::clamp(m_backdropSpotlightX / w, 0.08, 0.92);
        auto withAlpha = [](QColor c, qreal a) {
            c.setAlphaF(a);
            return c;
        };
        QLinearGradient lineGrad(0.0, 0.0, w, 0.0);
        lineGrad.setColorAt(0.0, withAlpha(edgeBase, 0.09));
        lineGrad.setColorAt(qMax(0.02, ratio - 0.22), withAlpha(edgeBase, 0.24));
        lineGrad.setColorAt(ratio, withAlpha(edgePeak, 0.62));
        lineGrad.setColorAt(qMin(0.98, ratio + 0.22), withAlpha(edgeBase, 0.24));
        lineGrad.setColorAt(1.0, withAlpha(edgeBase, 0.09));
        p.fillRect(QRectF(0.0, 0.0, w, 1.0), lineGrad);
    }
}

void CanonStatusBar::paintEvent(QPaintEvent* ev)
{
    auto& theme = ThemeManager::instance();
    const bool is2027 = theme.value(this, QStringLiteral("style.chrome"))
        == QLatin1String("2027");
    if (!is2027) {
        const qreal scale = devicePixelRatioF();
        if (m_backdropCache.size() != size() * scale) {
            m_backdropCache = QPixmap(size() * scale);
            m_backdropCache.setDevicePixelRatio(scale);
            m_backdropCache.fill(theme.color(this, QStringLiteral("color.background.0")));
            QPainter bar(&m_backdropCache);
            if (!HeaderArtwork::paintBar(bar, this, size(), Qt::BottomEdge)) {
                bar.fillRect(0, 0, width(), 1, theme.color(this, QStringLiteral("color.background.1")));
            }
        }
        QPainter(this).drawPixmap(0, 0, m_backdropCache);
        QStatusBar::paintEvent(ev);
        return;
    }

    const qreal dpr = devicePixelRatioF();
    const qreal spotX = spotlightCenterX();
    if (m_backdropCache.isNull()
        || m_backdropCache.size() != size() * dpr
        || !qFuzzyCompare(m_backdropCache.devicePixelRatio(), dpr)
        || qAbs(spotX - m_backdropSpotlightX) > 1.0) {
        rebuildBackdrop();
        if (!ev->rect().contains(rect())) {
            update();  // the light moved along the whole bar, not just the dirty part
        }
    }

    if (!m_backdropCache.isNull()) {
        QPainter p(this);
        p.drawPixmap(0, 0, m_backdropCache);
    }

    QStatusBar::paintEvent(ev);
}

} // namespace AetherSDR
