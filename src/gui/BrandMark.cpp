#include "BrandMark.h"

#include "core/ThemeManager.h"

#include <QFontMetricsF>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QtMath>

namespace AetherSDR {

namespace {
constexpr const char* kLogoResource = ":/images/logo-96.png";
constexpr int kLegacyLogoTextGap = 8;       // circular logo → wordmark (2026)
constexpr int kLogoTextGap = 7;             // wave emblem → wordmark (2027)
constexpr qreal kWordmarkPointless = 15.0;  // px, per the title-bar spec
// "Aether" and "SDR" are painted as two runs of one wordmark, so they are
// separate string constants rather than one label's text.
const QString kWordOne = QStringLiteral("Aether");
const QString kWordTwo = QStringLiteral("SDR");

void strokeGlowingPath(QPainter& p, const QPainterPath& path,
                       const QColor& core, const QColor& glow,
                       qreal coreWidth)
{
    if (glow.alpha() > 0) {
        QColor outer = glow;
        outer.setAlphaF(glow.alphaF() * 0.28);
        p.setPen(QPen(outer, coreWidth + 3.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);

        QColor inner = glow;
        inner.setAlphaF(glow.alphaF() * 0.56);
        p.setPen(QPen(inner, coreWidth + 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(path);
    }

    p.setPen(QPen(core, coreWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    p.drawPath(path);
}
} // namespace

BrandMark::BrandMark(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("brandMark"));
    setAttribute(Qt::WA_TransparentForMouseEvents, false);
    setFocusPolicy(Qt::NoFocus);
    setAccessibleName(QStringLiteral("AetherSDR"));
    setAccessibleDescription(QStringLiteral("AetherSDR brand mark"));
    setToolTip(QStringLiteral("AetherSDR"));

    // Painter-driven widgets don't get ThemeManager's stylesheet re-apply for
    // free — repaint explicitly so a theme switch retints the wordmark and
    // swaps between 2026 circular logo and 2027 luminous wave without restart.
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this] {
        updateGeometry();
        update();
    });

    rebuildLogo();
}

bool BrandMark::uses2027Chrome() const
{
    return ThemeManager::instance().value(this, QStringLiteral("style.chrome"))
        == QLatin1String("2027");
}

bool BrandMark::hasLogo() const
{
    return uses2027Chrome() || !m_logo.isNull();
}

void BrandMark::rebuildLogo()
{
    const qreal dpr = devicePixelRatioF();
    if (!m_logo.isNull() && qFuzzyCompare(dpr, m_logoDpr)) {
        return;
    }

    QPixmap source(QString::fromLatin1(kLogoResource));
    if (source.isNull()) {
        m_logo = QPixmap();
        m_logoDpr = dpr;
        return;
    }

    const int px = int(qRound(kLogoDiameter * dpr));
    QPixmap scaled = source.scaled(px, px, Qt::KeepAspectRatio,
                                   Qt::SmoothTransformation);

    QPixmap circular(px, px);
    circular.fill(Qt::transparent);
    {
        QPainter p(&circular);
        p.setRenderHint(QPainter::Antialiasing, true);
        QPainterPath clip;
        clip.addEllipse(QRectF(0, 0, px, px));
        p.setClipPath(clip);
        p.drawPixmap(0, 0, scaled);
    }
    circular.setDevicePixelRatio(dpr);
    m_logo = circular;
    m_logoDpr = dpr;
}

void BrandMark::setTransmitting(bool active)
{
    if (m_transmitting == active) {
        return;
    }
    m_transmitting = active;
    update();
}

QFont BrandMark::wordmarkFont() const
{
    QFont f = ThemeManager::instance().font(this, QStringLiteral("font.family.ui"));
    f.setPixelSize(int(kWordmarkPointless));
    f.setWeight(QFont::Weight(650));
    // −0.02 em tracking.  PercentageSpacing is expressed as a percentage of the
    // natural advance, so 0.98 em of advance == 98 %.
    f.setLetterSpacing(QFont::PercentageSpacing, 98.0);
    return f;
}

QString BrandMark::wordmarkText() const
{
    return kWordOne + kWordTwo;
}

QSize BrandMark::sizeHint() const
{
    const QFontMetricsF fm(wordmarkFont());
    const int textWidth = int(qCeil(fm.horizontalAdvance(kWordOne)
                                    + fm.horizontalAdvance(kWordTwo)));
    if (uses2027Chrome()) {
        return QSize(kEmblemWidth + kLogoTextGap + textWidth + 2,
                     qMax(kLogoDiameter + 4, int(qCeil(fm.height())) + 4));
    }
    return QSize(kLogoDiameter + kLegacyLogoTextGap + textWidth,
                 qMax(kLogoDiameter, int(qCeil(fm.height()))));
}

void BrandMark::paintWaveEmblem(QPainter& p, const QPointF& center) const
{
    auto& theme = ThemeManager::instance();
    p.save();
    p.translate(center);

    // Secondary electric-cobalt RF wave crossing behind the central peak.
    QPainterPath secondary;
    secondary.moveTo(-12.0, 3.0);
    secondary.cubicTo(-7.4, -3.2, -4.4, -3.2, 0.0, 2.3);
    secondary.cubicTo(4.4, 7.6, 7.4, -3.2, 12.0, 3.0);

    const QColor waveCore = m_transmitting
        ? theme.color(this, QStringLiteral("color.titlebar.causticEdgeTx"))
        : theme.color(this, QStringLiteral("color.brand.waveSecondary"));
    const QColor waveGlow = m_transmitting
        ? theme.color(this, QStringLiteral("color.titlebar.waveTxHalo"))
        : theme.color(this, QStringLiteral("color.brand.waveGlow"));
    strokeGlowingPath(p, secondary, waveCore, waveGlow, 1.85);

    // Luminous white-hot central carrier peak.
    QPainterPath primary;
    primary.moveTo(-7.6, 5.2);
    primary.cubicTo(-3.8, 4.4, -2.2, -6.8, 0.0, -6.8);
    primary.cubicTo(2.2, -6.8, 3.8, 4.4, 7.6, 5.2);

    const QColor peakCore = theme.color(this, QStringLiteral("color.brand.wavePrimary"));
    const QColor peakGlow = m_transmitting
        ? theme.color(this, QStringLiteral("color.titlebar.waveTxCore"))
        : theme.color(this, QStringLiteral("color.brand.peakGlow"));
    strokeGlowingPath(p, primary, peakCore, peakGlow, 1.95);

    p.restore();
}

void BrandMark::paintCausticWordmark(QPainter& p, const QFont& font,
                                     qreal x, qreal baseline) const
{
    auto& theme = ThemeManager::instance();
    const QFontMetricsF fm(font);
    p.save();
    p.setFont(font);

    // "Aether" — crisp primary brand ink.
    p.setPen(theme.color(this, QStringLiteral("color.brand.wordmark")));
    p.drawText(QPointF(x, baseline), kWordOne);
    x += fm.horizontalAdvance(kWordOne);

    // "SDR" — luminous caustic gradient fill with a restrained glow halo.
    const qreal sdrW = fm.horizontalAdvance(kWordTwo);
    const QRectF gradientBounds(x, 0, sdrW, height());
    QPainterPath glyphs;
    glyphs.addText(QPointF(x, baseline), font, kWordTwo);

    QColor glow = m_transmitting
        ? theme.color(this, QStringLiteral("color.titlebar.waveTxHalo"))
        : theme.color(this, QStringLiteral("color.brand.sdrGlow"));
    if (glow.alpha() > 0) {
        QColor outer = glow;
        outer.setAlphaF(glow.alphaF() * 0.24);
        p.setPen(QPen(outer, 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawPath(glyphs);

        QColor inner = glow;
        inner.setAlphaF(glow.alphaF() * 0.36);
        p.setPen(QPen(inner, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(glyphs);
    }

    p.setPen(Qt::NoPen);
    if (m_transmitting) {
        QLinearGradient txGrad(gradientBounds.topLeft(), gradientBounds.bottomRight());
        txGrad.setColorAt(0.0, theme.color(this, QStringLiteral("color.titlebar.causticEdgeTx")));
        txGrad.setColorAt(1.0, theme.color(this, QStringLiteral("color.titlebar.waveTxCore")));
        p.setBrush(txGrad);
    } else {
        QBrush caustic = theme.brush(this, QStringLiteral("color.brand.causticGradient"),
                                     gradientBounds.toRect());
        if (caustic.style() == Qt::NoBrush) {
            caustic = theme.brush(this, QStringLiteral("color.brand.gradient"),
                                  gradientBounds.toRect());
        }
        p.setBrush(caustic);
    }
    p.drawPath(glyphs);
    p.restore();
}

void BrandMark::paintEvent(QPaintEvent* ev)
{
    Q_UNUSED(ev);

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    const QFont font = wordmarkFont();
    const QFontMetricsF fm(font);

    if (uses2027Chrome()) {
        const QPointF emblemCenter(kEmblemWidth / 2.0, height() / 2.0);
        paintWaveEmblem(p, emblemCenter);
        const qreal textX = kEmblemWidth + kLogoTextGap;
        paintCausticWordmark(p, font, textX, (height() + fm.capHeight()) / 2.0);
        return;
    }

    rebuildLogo();
    qreal x = 0.0;
    if (!m_logo.isNull()) {
        const qreal y = (height() - kLogoDiameter) / 2.0;
        p.drawPixmap(QPointF(x, y), m_logo);
        x += kLogoDiameter + kLegacyLogoTextGap;
    }
    paintWordmark(p, this, font, x, (height() + fm.capHeight()) / 2.0, height());
}

qreal BrandMark::wordmarkWidth(const QFont& font)
{
    const QFontMetricsF fm(font);
    return fm.horizontalAdvance(kWordOne) + fm.horizontalAdvance(kWordTwo);
}

void BrandMark::paintWordmark(QPainter& p, const QWidget* scope, const QFont& font,
                              qreal x, qreal baseline, qreal height)
{
    auto& theme = ThemeManager::instance();
    const QFontMetricsF fm(font);
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    p.setFont(font);

    // "Aether" — flat brand ink.
    p.setPen(theme.color(scope, QStringLiteral("color.brand.wordmark")));
    p.drawText(QPointF(x, baseline), kWordOne);
    x += fm.horizontalAdvance(kWordOne);

    // "SDR" — gradient fill.  Painting through a QPainterPath of the glyph
    // outlines is what lets the gradient run *inside* the letterforms; setting
    // a gradient pen would only stroke them.
    const QRectF gradientBounds(x, 0, fm.horizontalAdvance(kWordTwo), height);
    QPainterPath glyphs;
    glyphs.addText(QPointF(x, baseline), font, kWordTwo);
    p.setPen(Qt::NoPen);
    p.setBrush(theme.brush(scope, QStringLiteral("color.brand.gradient"),
                           gradientBounds.toRect()));
    p.drawPath(glyphs);
    p.restore();
}

} // namespace AetherSDR
