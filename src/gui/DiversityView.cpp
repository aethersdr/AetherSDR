#include "DiversityView.h"

#include <QEvent>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace AetherSDR {

using namespace stagelight;

namespace {
constexpr int kMapPixels = 180;
constexpr double kPi = std::numbers::pi;
constexpr double kFullDb = 12.0;      // the brightest, and at least this much for it
constexpr double kLeastSide = 130.0;  // for the numbers and the minute
constexpr int kTrail = 10;            // 5 s

QString signedDb(double db)
{
    const double shown = std::round(db * 10.0) / 10.0;
    return (shown > 0.0 ? QStringLiteral("+") : shown < 0.0 ? QString(QChar(0x2212)) : QString())
        + QString::number(std::abs(shown), 'f', 1);
}

// Between the grid's settings, the phase going round.
double mapAt(const std::vector<float>& map, double phase, double gain)
{
    constexpr int kP = DiversitySteering::kMapPhases;
    constexpr int kG = DiversitySteering::kMapGains;
    const double p = phase / (2.0 * kPi) * kP;
    const double g = std::clamp(gain / DiversitySteering::kMaxGain, 0.0, 1.0) * (kG - 1);
    const int p0 = static_cast<int>(std::floor(p));
    const int g0 = std::min(static_cast<int>(g), kG - 2);
    const auto cell = [&](int i, int k) {
        return static_cast<double>(map[static_cast<std::size_t>(((i % kP + kP) % kP) * kG + k)]);
    };
    const double fp = p - p0;
    const double fg = g - g0;
    return (1.0 - fp) * ((1.0 - fg) * cell(p0, g0) + fg * cell(p0, g0 + 1))
        + fp * ((1.0 - fg) * cell(p0 + 1, g0) + fg * cell(p0 + 1, g0 + 1));
}
}  // namespace

DiversityView::DiversityView(QWidget* parent)
    : StageView(parent)
{
    setObjectName(QStringLiteral("aetherDiversityPicture"));
    setAccessibleName(tr("What both antennas together can do"));
    setToolTip(tr("Every phase (around) and gain (outward) ESC can have. Bright is better than the "
                  "first antenna alone, gold is worse. Calculated from both antennas' signals of "
                  "the last seconds. Beside it, how far the signal stood above splatter and "
                  "noise in the last minute: as heard, and on each antenna alone."));
    setRunning(true);
}

void DiversityView::setAntennas(const QString& first, const QString& second)
{
    if (first != m_first || second != m_second) {
        m_first = first;
        m_second = second;
        update();
    }
}

void DiversityView::setSamples(const std::deque<std::optional<Sample>>& history,
                               const std::optional<Sample>& latest)
{
    m_history = history;
    m_latest = latest;
    colorMap(paletteFor(this));
    update();
}

void DiversityView::setSetting(double phaseRad, double gain, bool inUse)
{
    if (phaseRad != m_phase || gain != m_gain || inUse != m_inUse) {
        m_phase = phaseRad;
        m_gain = gain;
        m_inUse = inUse;
        update();
    }
}

void DiversityView::setMessage(const QString& text)
{
    if (text != m_message) {
        m_message = text;
        update();
    }
}

std::optional<double> DiversityView::gainDb() const
{
    if (!m_latest) {
        return std::nullopt;
    }
    const auto& p = m_latest->picture;
    return p.heardDb - std::max(p.firstDb, p.secondDb);
}

QString DiversityView::spokenState() const
{
    const std::optional<double> gain = gainDb();
    if (!gain) {
        return m_message;
    }
    const auto& p = m_latest->picture;
    return tr("%1 dB compared with %2 alone, estimated")
        .arg(signedDb(*gain), p.secondDb > p.firstDb ? m_second : m_first);
}

void DiversityView::changeEvent(QEvent* event)
{
    if (event->type() == QEvent::StyleChange || event->type() == QEvent::PaletteChange) {
        colorMap(paletteFor(this));
    }
    StageView::changeEvent(event);
}

QRectF DiversityView::disc() const
{
    const double edge = 18.0;
    const double left = 30.0;
    double size = height() - 2.0 * edge;
    size = std::max(20.0, std::min(size, width() - 2.0 * left));
    const bool alone = width() - (left + size + left) < kLeastSide;
    return {alone ? (width() - size) / 2.0 : left, (height() - size) / 2.0, size, size};
}

QRectF DiversityView::side() const
{
    const double x = disc().right() + 34.0;
    return width() - x - 12.0 < kLeastSide - 20.0
        ? QRectF() : QRectF(x, 12.0, width() - x - 12.0, height() - 24.0);
}

QPointF DiversityView::at(double phaseRad, double gain) const
{
    const QRectF r = disc();
    const double out = std::clamp(gain / DiversitySteering::kMaxGain, 0.0, 1.0) * r.width() / 2.0;
    return r.center() + QPointF(std::sin(phaseRad), -std::cos(phaseRad)) * out;
}

QPointF DiversityView::dot() const
{
    return at(m_phase, m_gain);
}

void DiversityView::colorMap(const Palette& c)
{
    const auto cells = static_cast<std::size_t>(DiversitySteering::kMapPhases * DiversitySteering::kMapGains);
    if (!m_latest || m_latest->picture.map.size() != cells) {
        m_map = {};
        return;
    }
    const std::vector<float>& map = m_latest->picture.map;
    const double top = std::max(kFullDb, static_cast<double>(*std::max_element(map.begin(), map.end())));
    QImage image(kMapPixels, kMapPixels, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    for (int y = 0; y < kMapPixels; ++y) {
        auto* line = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < kMapPixels; ++x) {
            const double dx = (x + 0.5) / kMapPixels * 2.0 - 1.0;
            const double dy = 1.0 - (y + 0.5) / kMapPixels * 2.0;
            const double out = std::hypot(dx, dy);
            if (out > 1.02) {
                continue;
            }
            const double db = mapAt(map, std::atan2(dx, dy), out * DiversitySteering::kMaxGain);
            QColor color;
            if (db >= 0.0) {
                const double t = std::min(1.0, db / top);
                color = mixed(mixed(c.ground, c.accent, 0.08 + 0.80 * std::pow(t, 1.2)), c.hot,
                              0.55 * std::pow(t, 8.0));
            } else {
                color = mixed(c.ground, c.peak, std::min(0.34, -db / 28.0));
            }
            line[x] = color.rgba();
        }
    }
    m_map = image;
}

void DiversityView::paintStill(QPainter& p, const Palette& c)
{
    drawField(p, c, QRectF(rect()), disc().center());
}

void DiversityView::paintLive(QPainter& p, const Palette& c)
{
    const QRectF r = disc();
    QFont small = font();
    small.setPixelSize(9);
    p.setFont(small);
    if (hasMap()) {
        p.save();
        QPainterPath round;
        round.addEllipse(r);
        p.setClipPath(round);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(r, m_map);
        p.restore();
    }
    p.setBrush(Qt::NoBrush);
    for (int i = 1; i <= 4; ++i) {
        p.setPen(QPen(i == 4 ? c.lineHi : withAlpha(c.ink, 0.13), 1.0));
        p.drawEllipse(r.center(), r.width() * i / 8.0, r.width() * i / 8.0);
    }
    for (int a = 0; a < 360; a += 45) {
        const double turn = a * kPi / 180.0;
        const QPointF out(std::sin(turn), -std::cos(turn));
        p.setPen(QPen(withAlpha(c.ink, 0.10), 1.0));
        p.drawLine(r.center(), r.center() + out * r.width() / 2.0);
        if (a % 90 == 0) {
            const QPointF text = r.center() + out * (r.width() / 2.0 + (a % 180 == 0 ? 9.0 : 15.0));
            p.setPen(c.muted);
            p.drawText(QRectF(text.x() - 18.0, text.y() - 7.0, 36.0, 14.0), Qt::AlignCenter,
                       QString::number(a) + QChar(0x00b0));
        }
    }
    if (!hasMap() && !m_message.isEmpty()) {
        QFont words = font();
        words.setPixelSize(11);
        p.setFont(words);
        const double w = r.width() * 0.66;
        const QRectF box(r.center().x() - w / 2.0, r.center().y() + 10.0, w, r.height() * 0.28);
        p.setPen(c.soft);
        p.drawText(box, Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap, m_message);
    }
    if (m_inUse) {
        QPolygonF trail;
        const std::size_t from = m_history.size() > kTrail ? m_history.size() - kTrail : 0;
        for (std::size_t i = from; i < m_history.size(); ++i) {
            if (m_history[i]) {
                trail << at(m_history[i]->phaseRad, m_history[i]->gain);
            }
        }
        if (trail.size() > 1 && !isMotionReduced()) {
            trail << dot();
            QLinearGradient fade(trail.first(), trail.last());
            fade.setColorAt(0.0, withAlpha(c.hot, 0.0));
            fade.setColorAt(1.0, withAlpha(c.hot, 0.8));
            p.setPen(QPen(fade, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawPolyline(trail);
        }
        drawGlow(p, dot(), 0.8);
    }
    p.setBrush(m_inUse ? c.hot : c.muted);
    p.setPen(QPen(c.ground, 1.5));
    p.drawEllipse(dot(), 5.5, 5.5);

    const QRectF s = side();
    if (s.isEmpty()) {
        return;
    }
    if (const std::optional<double> gain = gainDb()) {
        const auto& now = m_latest->picture;
        drawNumeral(p, c, QRectF(s.left(), s.top(), s.width(), 40.0), signedDb(*gain), tr("dB"),
                    tr("against %1, estimated")
                        .arg(now.secondDb > now.firstDb ? m_second : m_first));
    }
    const double top = s.top() + 66.0;
    const double legend = hasMap() && s.height() > 190.0 ? 44.0 : 0.0;
    paintHistory(p, c, QRectF(s.left(), top, s.width(), s.bottom() - legend - top));
    if (legend > 0.0) {
        const QRectF bar(s.left(), s.bottom() - 32.0, s.width(), 6.0);
        QLinearGradient shade(bar.topLeft(), bar.topRight());
        shade.setColorAt(0.0, mixed(c.ground, c.peak, 0.34));
        shade.setColorAt(0.33, mixed(c.ground, c.accent, 0.12));
        shade.setColorAt(0.85, mixed(c.ground, c.accent, 0.75));
        shade.setColorAt(1.0, c.hot);
        p.setPen(Qt::NoPen);
        p.setBrush(shade);
        p.drawRoundedRect(bar, 3.0, 3.0);
        p.setFont(small);
        p.setPen(c.muted);
        const QRectF words(bar.left(), bar.bottom() + 3.0, bar.width(), 12.0);
        p.drawText(words, Qt::AlignLeft, tr("worse"));
        p.drawText(words, Qt::AlignHCenter, tr("than %1").arg(m_first));
        p.drawText(words, Qt::AlignRight, tr("better"));
    }
}

void DiversityView::paintHistory(QPainter& p, const Palette& c, const QRectF& r)
{
    const bool any = std::any_of(m_history.begin(), m_history.end(),
                                 [](const auto& sample) { return sample.has_value(); });
    if (r.height() < 60.0 || !any) {
        return;
    }
    const QRectF keys(r.left(), r.top(), r.width(), 12.0);
    const QRectF plot(r.left(), keys.bottom() + 4.0, r.width(), r.height() - 32.0);
    drawKeys(p, c, keys, {{tr("Heard"), tr("Heard"), c.bright, 2.0},
                          {m_first, m_first, c.accent, 1.3},
                          {m_second, m_second, c.peak, 1.3}});
    QFont small = font();
    small.setPixelSize(9);
    p.setFont(small);
    p.setPen(QPen(c.line, 1.0));
    p.drawLine(plot.bottomLeft(), plot.bottomRight());
    p.setPen(c.muted);
    const QRectF under(plot.left(), plot.bottom() + 2.0, plot.width(), 12.0);
    p.drawText(under, Qt::AlignLeft, tr("60 s ago"));
    p.drawText(under, Qt::AlignRight, tr("Now"));

    double low = 0.0;
    double high = 20.0;
    for (const auto& sample : m_history) {
        if (sample) {
            const auto& s = sample->picture;
            low = std::min({low, s.firstDb, s.secondDb, s.heardDb});
            high = std::max({high, s.firstDb, s.secondDb, s.heardDb});
        }
    }
    const auto yOf = [&](double db) {
        return plot.bottom() - 2.0 - (db - low) / (high - low) * (plot.height() - 4.0);
    };
    const int grid = high - low > 30.0 ? 20 : 10;
    for (int db = static_cast<int>(std::ceil(low / grid)) * grid; db <= high; db += grid) {
        p.setPen(QPen(withAlpha(c.ink, 0.08), 1.0));
        p.drawLine(QPointF(plot.left(), yOf(db)), QPointF(plot.right(), yOf(db)));
        p.setPen(c.muted);
        // At the top there is no room over the line: the names are there.
        const double y = yOf(db);
        p.drawText(QPointF(plot.left(), y - plot.top() < 11.0 ? y + 10.0 : y - 2.0), tr("%1 dB").arg(db));
    }
    const double step = plot.width() / (DiversityModel::kSamples - 1);
    const double left = plot.right() - step * (static_cast<double>(m_history.size()) - 1.0);
    const auto line = [&](double EscAutopilot::Picture::* value, const QColor& color, double width) {
        QPolygonF points;
        const auto flush = [&] {
            if (points.size() > 1) {
                drawTrace(p, points, color, width);
            }
            points.clear();
        };
        for (std::size_t i = 0; i < m_history.size(); ++i) {
            if (!m_history[i]) {
                flush();
                continue;
            }
            const double db = m_history[i]->picture.*value;
            points << QPointF(left + step * static_cast<double>(i),
                              yOf(db));
        }
        flush();
    };
    line(&EscAutopilot::Picture::secondDb, c.peak, 1.3);
    line(&EscAutopilot::Picture::firstDb, c.accent, 1.3);
    line(&EscAutopilot::Picture::heardDb, c.bright, 2.0);
}

}  // namespace AetherSDR
