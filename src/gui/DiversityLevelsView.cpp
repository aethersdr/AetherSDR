#include "DiversityLevelsView.h"

#include <QEvent>
#include <QPainter>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace AetherSDR {

using namespace stagelight;

namespace {
constexpr double kS9 = -73.0;
constexpr double kPerS = 6.0;
constexpr qint64 kBehindMs = 250;   // so that the newest reading is always there already
constexpr qint64 kGapMs = 600;      // no readings for so long: transmitting, say
constexpr qint64 kWeighMs = 250;    // numbers that change more often can't be read
constexpr qint64 kRecentMs = 1000;
constexpr double kFullGapDb = 14.0;
constexpr double kHead = 64.0;
constexpr double kGlow = 7.0;
constexpr double kGlowScale = 4.0;
constexpr double kSampleLine = 16.0;
constexpr qint64 kDashMs = 700;  // of the second line, with its break
constexpr qint64 kDrawnMs = 450;

qint64 steadyMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

QString sUnits(double dbm)
{
    if (dbm >= kS9 + 5.0) {
        return QStringLiteral("S9+%1").arg(static_cast<int>(std::lround((dbm - kS9) / 10.0)) * 10);
    }
    return QStringLiteral("S%1").arg(std::clamp(static_cast<int>(std::lround(9.0 + (dbm - kS9) / kPerS)), 0, 9));
}
}  // namespace

DiversityLevelsView::DiversityLevelsView(QWidget* parent)
    : StageView(parent)
{
    setObjectName(QStringLiteral("aetherDiversityLevels"));
    setAccessibleName(tr("Signal strength on both antennas"));
    setToolTip(tr("How strong the signal was on each antenna in the last %1 seconds. The gap "
                  "between them has the color of the stronger one. Stronger isn't always "
                  "clearer: noise counts as well.").arg(m_spanMs / 1000));
    setRunning(true);
}

void DiversityLevelsView::setSides(const Side& first, const Side& second)
{
    if (m_sides[0] != first || m_sides[1] != second) {
        m_sides[0] = first;
        m_sides[1] = second;
        update();
    }
}

void DiversityLevelsView::setLevels(std::vector<Level> levels, qint64 spanMs)
{
    m_levels = std::move(levels);
    m_spanMs = spanMs;
    weigh();
    smooth();
    m_curves = {};
    if (isMotionReduced()) { update(); }
}

void DiversityLevelsView::setMessage(const QString& text)
{
    if (text != m_message) {
        m_message = text;
        update();
    }
}

void DiversityLevelsView::weigh()
{
    if (m_levels.empty()) {
        m_balance.reset();
        m_weighedMs = 0;
        return;
    }
    const qint64 newest = m_levels.back().atMs;
    if (m_balance && newest - m_weighedMs < kWeighMs) { return; }
    m_weighedMs = newest;
    Balance now;
    int recent = 0;
    double measured = 0.0;
    for (std::size_t i = 0; i < m_levels.size(); ++i) {
        const Level& level = m_levels[i];
        const qint64 lasted = i > 0 ? level.atMs - m_levels[i - 1].atMs : 0;
        if (lasted > 0 && lasted <= kGapMs) {
            const double lead = level.firstDbm - level.secondDbm;
            const auto ms = static_cast<double>(lasted);
            measured += ms;
            if (lead >= kEqualDb) { now.firstShare += ms; }
            if (lead <= -kEqualDb) { now.secondShare += ms; }
        }
        if (newest - level.atMs < kRecentMs) {
            now.firstDbm += level.firstDbm;
            now.secondDbm += level.secondDbm;
            ++recent;
        }
    }
    now.firstDbm /= recent;
    now.secondDbm /= recent;
    if (measured > 0.0) {
        now.firstShare /= measured;
        now.secondShare /= measured;
    }
    now.seconds = static_cast<double>(newest - m_levels.front().atMs) / 1000.0;
    m_balance = now;
}

QString DiversityLevelsView::spokenState() const
{
    if (!m_balance) { return m_message; }
    return tr("%1 %2, %3 %4").arg(m_sides[0].antenna, sUnits(m_balance->firstDbm),
                                  m_sides[1].antenna, sUnits(m_balance->secondDbm));
}

void DiversityLevelsView::changeEvent(QEvent* event)
{
    if (event->type() == QEvent::StyleChange || event->type() == QEvent::PaletteChange) { m_curves = {}; }
    StageView::changeEvent(event);
}

void DiversityLevelsView::smooth()
{
    const bool starting = m_line.empty();
    m_line.clear();
    if (m_levels.empty()) { return; }
    m_line.reserve(m_levels.size());
    double least = m_levels.front().firstDbm;
    double most = least;
    for (std::size_t i = 0; i < m_levels.size(); ++i) {
        // Over three readings: the S-meter is sampled, not smoothed.
        Level mean{m_levels[i].atMs, 0.0f, 0.0f};
        float count = 0.0f;
        for (std::size_t k = i > 0 ? i - 1 : 0; k < std::min(i + 2, m_levels.size()); ++k) {
            if (std::abs(m_levels[k].atMs - mean.atMs) > kGapMs) { continue; }
            mean.firstDbm += m_levels[k].firstDbm;
            mean.secondDbm += m_levels[k].secondDbm;
            count += 1.0f;
        }
        mean.firstDbm /= count;
        mean.secondDbm /= count;
        least = std::min({least, static_cast<double>(mean.firstDbm), static_cast<double>(mean.secondDbm)});
        most = std::max({most, static_cast<double>(mean.firstDbm), static_cast<double>(mean.secondDbm)});
        m_line.push_back(mean);
    }
    // Some air, and never so close that mere noise fills the picture.
    const double low = least - 4.0;
    const double high = std::max(most + 3.0, low + 30.0);
    const double way = starting || isMotionReduced() ? 1.0 : 0.25;
    m_low += way * (low - m_low);
    m_high += way * (high - m_high);
}

bool DiversityLevelsView::advance(qint64)
{
    return !m_levels.empty() && !isMotionReduced() && steadyMs() - m_levels.back().atMs < m_spanMs;
}

QRectF DiversityLevelsView::plot() const
{
    return QRectF(rect()).adjusted(34.0, kHead + 8.0, -14.0, -22.0);
}

void DiversityLevelsView::paintStill(QPainter& p, const Palette& c)
{
    drawField(p, c, QRectF(rect()), {width() / 2.0, height() * 0.4});
}

void DiversityLevelsView::paintReadout(QPainter& p, const Palette& c, bool second) const
{
    const Side& side = m_sides[second ? 1 : 0];
    const double dbm = second ? m_balance->secondDbm : m_balance->firstDbm;
    const QRectF box(second ? width() * 0.64 : 12.0, 9.0, width() * 0.36 - 12.0, kHead - 9.0);
    const Qt::Alignment edge = second ? Qt::AlignRight : Qt::AlignLeft;
    p.setFont(sized(this, 11, QFont::DemiBold));
    // Its line, so that the color isn't all that tells them apart.
    const double from = second ? box.right() - kSampleLine : box.left();
    QPen line(second ? c.peak : c.accent, 2.0, Qt::SolidLine, Qt::FlatCap);
    if (second) { line.setDashPattern({2.5, 1.5}); }
    p.setPen(line);
    p.drawLine(QPointF(from, box.top() + 7.5), QPointF(from + kSampleLine, box.top() + 7.5));
    p.setPen(second ? c.peak : c.accent);
    const double beside = kSampleLine + 5.0;
    p.drawText(QRectF(box.left() + (second ? 0.0 : beside), box.top(), box.width() - beside, 14.0), edge | Qt::AlignVCenter,
               side.heard.isEmpty() ? side.antenna : tr("%1, %2").arg(side.antenna, side.heard));
    p.setFont(sized(this, 21, QFont::DemiBold));
    p.setPen(c.ink);
    p.drawText(QRectF(box.left(), box.top() + 14.0, box.width(), 25.0), edge | Qt::AlignVCenter, sUnits(dbm));
    p.setFont(sized(this, 10));
    p.setPen(c.soft);
    const int shown = static_cast<int>(std::lround(dbm));
    p.drawText(QRectF(box.left(), box.top() + 39.0, box.width(), 13.0), edge | Qt::AlignVCenter,
               tr("%1%2 dBm").arg(shown < 0 ? QString(QChar(0x2212)) : QString()).arg(std::abs(shown)));
}

void DiversityLevelsView::paintLead(QPainter& p, const Palette& c) const
{
    const double lead = m_balance->leadDb();
    const QRectF box(width() * 0.34, 14.0, width() * 0.32, kHead - 14.0);
    const bool equal = std::abs(lead) < kEqualDb;
    p.setFont(sized(this, 24, QFont::DemiBold));
    p.setPen(c.ink);
    p.drawText(QRectF(box.left(), box.top(), box.width(), 28.0), Qt::AlignCenter,
               equal ? tr("Equal") : tr("%1 dB").arg(std::lround(std::abs(lead))));
    if (!equal) {
        p.setFont(sized(this, 11));
        p.setPen(lead > 0.0 ? c.accent : c.peak);
        p.drawText(QRectF(box.left(), box.top() + 28.0, box.width(), 15.0), Qt::AlignCenter,
                   tr("%1 stronger").arg(m_sides[lead > 0.0 ? 0 : 1].antenna));
    }
}

void DiversityLevelsView::paintLive(QPainter& p, const Palette& c)
{
    const QRectF r = plot();
    if (!m_balance) {
        p.setFont(sized(this, 12));
        p.setPen(c.soft);
        p.drawText(QRectF(rect()).adjusted(24.0, 0.0, -24.0, 0.0), Qt::AlignCenter | Qt::TextWordWrap, m_message);
        return;
    }
    paintReadout(p, c, false);
    paintReadout(p, c, true);
    paintLead(p, c);
    if (r.height() < 24.0 || r.width() < 60.0) { return; }

    const auto yOf = [&](double dbm) {
        return r.bottom() - std::clamp((dbm - m_low) / (m_high - m_low), 0.0, 1.0) * r.height();
    };
    p.setFont(sized(this, 9));
    const int every = (m_high - m_low) / r.height() * 14.0 > 12.0 ? 4 : 2;  // S-units between two lines
    for (double dbm = kS9 - 9.0 * kPerS; dbm < m_high; ) {
        const bool above = dbm > kS9 - 0.5;
        if (dbm > m_low) {
            const double y = yOf(dbm);
            p.setPen(QPen(withAlpha(c.ink, 0.08), 1.0));
            p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
            p.setPen(c.muted);
            const int over = static_cast<int>(std::lround(dbm - kS9));
            p.drawText(QRectF(2.0, y - 7.0, r.left() - 7.0, 14.0), Qt::AlignRight | Qt::AlignVCenter,
                       over > 0 ? QStringLiteral("+%1").arg(over) : sUnits(dbm));
        }
        const int s = static_cast<int>(std::lround(9.0 + (dbm - kS9) / kPerS));
        dbm += above ? 20.0 : (s % 2 ? every : 1) * kPerS;  // S1, S3 ... S9, then +20 and +40
    }
    p.setPen(c.muted);
    const QRectF under(r.left(), r.bottom() + 5.0, r.width(), 13.0);
    p.drawText(under, Qt::AlignLeft | Qt::AlignVCenter, tr("%1 s ago").arg(m_spanMs / 1000));
    p.drawText(under, Qt::AlignRight | Qt::AlignVCenter, tr("Now"));

    // Reduced motion: it moves on only with a new reading.
    const qint64 right = isMotionReduced() ? m_levels.back().atMs : steadyMs() - kBehindMs;
    const auto xOf = [&](qint64 atMs) {
        return r.right() - static_cast<double>(right - atMs) / static_cast<double>(m_spanMs) * r.width();
    };
    const qreal dpr = devicePixelRatioF();
    if (m_curves.isNull() || m_curves.size() != (curvesSize(r) * dpr).toSize()) { renderCurves(c, r); }
    p.save();
    p.setClipRect(r.adjusted(0.0, -kGlow, 0.0, kGlow));
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.drawPixmap(QPointF(xOf(m_line.back().atMs) + kGlow - m_curves.deviceIndependentSize().width(),
                         r.top() - kGlow), m_curves);
    p.restore();

    // Where both stand now, unless nothing comes.
    if (right - m_line.back().atMs >= kGapMs) { return; }
    std::size_t next = m_line.size() - 1;
    while (next > 0 && m_line[next - 1].atMs >= right) { --next; }
    const Level& b = m_line[next];
    const Level& a = next > 0 && b.atMs > right ? m_line[next - 1] : b;
    const double t = b.atMs > a.atMs ? static_cast<double>(right - a.atMs) / static_cast<double>(b.atMs - a.atMs) : 0.0;
    const double x = std::min(xOf(b.atMs), r.right());
    const auto point = [&](float from, float to, const QColor& color) {
        p.setBrush(c.ink);
        p.setPen(QPen(color, 2.0));
        p.drawEllipse(QPointF(x, yOf(from + t * (to - from))), 3.5, 3.5);
    };
    point(a.secondDbm, b.secondDbm, c.peak);
    point(a.firstDbm, b.firstDbm, c.accent);
}

QSizeF DiversityLevelsView::curvesSize(const QRectF& plot) const
{
    return {std::ceil(plot.width()) + 2.0 * kGlow, std::ceil(plot.height()) + 2.0 * kGlow};
}

// Once for each reading; in between it only moves.
void DiversityLevelsView::renderCurves(const Palette& c, const QRectF& plot)
{
    const QSizeF size = curvesSize(plot);
    m_curves = QPixmap((size * devicePixelRatioF()).toSize());
    m_curves.setDevicePixelRatio(devicePixelRatioF());
    m_curves.fill(Qt::transparent);
    QPainter p(&m_curves);
    const double perDb = plot.height() / (m_high - m_low);
    const double right = size.width() - kGlow;
    const auto at = [&](qint64 atMs, double dbm) {
        return QPointF(right - static_cast<double>(m_line.back().atMs - atMs) / static_cast<double>(m_spanMs) * plot.width(),
                       kGlow + plot.height() - std::clamp((dbm - m_low) * perDb, 0.0, plot.height()));
    };
    struct Run {
        QPolygonF first;
        QPolygonF second;
        QList<qint64> atMs;
    };
    std::vector<Run> runs(1);
    for (std::size_t i = 0; i < m_line.size(); ++i) {
        if (i > 0 && m_line[i].atMs - m_line[i - 1].atMs > kGapMs) { runs.emplace_back(); }
        runs.back().first << at(m_line[i].atMs, m_line[i].firstDbm);
        runs.back().second << at(m_line[i].atMs, m_line[i].secondDbm);
        runs.back().atMs << m_line[i].atMs;
    }
    for (const Run& run : runs) {
        p.setPen(Qt::NoPen);
        p.setRenderHint(QPainter::Antialiasing, false);  // or the joints show
        for (qsizetype i = 0; i + 1 < run.first.size(); ++i) {
            const double gap = (run.second[i].y() + run.second[i + 1].y() - run.first[i].y() - run.first[i + 1].y())
                / 2.0 / perDb;  // over 0: the first one leads
            p.setBrush(withAlpha(gap > 0.0 ? c.accent : c.peak,
                                 0.14 + 0.46 * std::min(1.0, std::abs(gap) / kFullGapDb)));
            p.drawPolygon(QPolygonF{run.first[i], run.first[i + 1], run.second[i + 1], run.second[i]});
        }
        p.setRenderHint(QPainter::Antialiasing, true);
    }
    // The glow: both lines on a small picture, softened by drawing it large.
    QPixmap small((size / kGlowScale).toSize());
    small.fill(Qt::transparent);
    QPainter glow(&small);
    glow.setRenderHint(QPainter::Antialiasing, true);
    glow.scale(small.width() / size.width(), small.height() / size.height());
    for (const Run& run : runs) {
        drawTrace(glow, run.second, c.peak, kGlow);
        drawTrace(glow, run.first, c.accent, kGlow);
    }
    glow.end();
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.setOpacity(0.38);
    p.drawPixmap(QRectF(QPointF(), size), small, QRectF(small.rect()));
    p.setOpacity(1.0);
    for (const Run& run : runs) {
        QList<QLineF> dashes;
        for (qsizetype i = 1; i < run.second.size(); ++i) {
            // By the clock, so that they move along with the line.
            if (run.atMs[i] % kDashMs < kDrawnMs) { dashes << QLineF(run.second[i - 1], run.second[i]); }
        }
        p.setPen(QPen(c.peak, 1.8, Qt::SolidLine, Qt::FlatCap));
        p.drawLines(dashes);
        drawTrace(p, run.first, c.accent, 1.6);
    }
}

}  // namespace AetherSDR
