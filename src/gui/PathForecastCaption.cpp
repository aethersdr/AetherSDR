#include "PathForecastCaption.h"

#include "core/ThemeManager.h"

#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>

namespace AetherSDR {

namespace {

constexpr int kLargestText = 28;  // px
constexpr int kSmallestText = 13;
constexpr double kLineSpacing = 1.12;
constexpr double kHalo = 4.0;

constexpr int kLegendWidth = 190;
constexpr int kLegendHeight = 26;
constexpr int kBarHeight = 9;

QFont headlineFont(const QFont& base, int pixels)
{
    QFont font = base;
    font.setPixelSize(pixels);
    font.setWeight(QFont::ExtraBold);
    return font;
}

} // namespace

PathForecastCaption::PathForecastCaption(QWidget* parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
    setObjectName(QStringLiteral("pathForecastHeadline"));
    hide();
}

void PathForecastCaption::setHeadline(const PathForecastText::Headline& headline)
{
    m_headline = headline;
    setAccessibleName(headline.plain());
    setVisible(!headline.what.isEmpty());
    update();
}

QSize PathForecastCaption::sizeHint() const
{
    return {400, static_cast<int>(2.0 * kLargestText * kLineSpacing + 2.0 * kHalo)};
}

void PathForecastCaption::paintEvent(QPaintEvent*)
{
    const ThemeManager& theme = ThemeManager::instance();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    int pixels = kLargestText;
    const auto fits = [&] {
        const QFontMetricsF metrics(headlineFont(font(), pixels));
        return std::max(metrics.horizontalAdvance(m_headline.what),
                        metrics.horizontalAdvance(m_headline.when))
            <= width() - 2.0 * kHalo;
    };
    while (pixels > kSmallestText && !fits()) {
        --pixels;
    }
    const QFont text = headlineFont(font(), pixels);
    const QPen halo(theme.color(this, "color.background.0"), kHalo, Qt::SolidLine, Qt::RoundCap,
                    Qt::RoundJoin);
    double baseline = kHalo + QFontMetricsF(text).ascent();
    const auto line = [&](const QString& words, bool accent) {
        QPainterPath path;
        path.addText(kHalo, baseline, text, words);
        painter.strokePath(path, halo);
        painter.fillPath(path, accent ? theme.brush(this, "color.brand.gradient",
                                                    path.boundingRect().toAlignedRect())
                                      : QBrush(theme.color(this, "color.canon.ink")));
        baseline += pixels * kLineSpacing;
    };
    line(m_headline.what, false);
    line(m_headline.when, true);
}

PathForecastLegend::PathForecastLegend(QWidget* parent)
    : QWidget(parent)
{
    setFocusPolicy(Qt::NoFocus);
    setFixedSize(sizeHint());
    setAccessibleName(tr("Forecast colors: from no chance to 60 percent or more"));
    setToolTip(tr("The chance of being reported, from none to 60 percent or more"));
}

void PathForecastLegend::setStops(const QVector<PathForecastHeat::Stop>& stops)
{
    m_stops = stops;
    update();
}

QSize PathForecastLegend::sizeHint() const
{
    return {kLegendWidth, kLegendHeight};
}

void PathForecastLegend::paintEvent(QPaintEvent*)
{
    const ThemeManager& theme = ThemeManager::instance();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF bar(0.5, 0.5, width() - 1.0, kBarHeight);
    QLinearGradient colors(bar.topLeft(), bar.topRight());
    for (const PathForecastHeat::Stop& stop : m_stops) {
        colors.setColorAt(stop.at, stop.color);
    }
    painter.setPen(Qt::NoPen);
    painter.setBrush(theme.color(this, "color.canon.nested"));
    painter.drawRoundedRect(bar, 3.0, 3.0);
    painter.setBrush(colors);
    painter.setPen(theme.color(this, "color.canon.line"));
    painter.drawRoundedRect(bar, 3.0, 3.0);
    QFont small = font();
    small.setPixelSize(10);
    painter.setFont(small);
    painter.setPen(theme.color(this, "color.canon.inkSoft"));
    const QRectF words(0.0, kBarHeight + 2.0, width(), height() - kBarHeight - 2.0);
    painter.drawText(words, Qt::AlignLeft | Qt::AlignTop, QStringLiteral("0%"));
    painter.drawText(words.translated(-width() / 6.0, 0.0), Qt::AlignHCenter | Qt::AlignTop,
                     PathForecastText::percent(PathForecastHeat::kFullChance / 3.0));
    painter.drawText(words.translated(width() / 6.0, 0.0), Qt::AlignHCenter | Qt::AlignTop,
                     PathForecastText::percent(PathForecastHeat::kFullChance * 2.0 / 3.0));
    painter.drawText(words, Qt::AlignRight | Qt::AlignTop,
                     tr("%1+").arg(PathForecastText::percent(PathForecastHeat::kFullChance)));
}

} // namespace AetherSDR
