#include "OutputView.h"

#include "MeterSmoother.h"
#include "core/ClientFinalLimiter.h"

#include <QFontMetricsF>
#include <QHelpEvent>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QToolTip>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

using namespace stagelight;

namespace {

constexpr float kVoiceDb = -55.0f;  // a hop above this is audio to show
constexpr float kHeldDb = -0.1f;    // and one held back by more is limited
constexpr double kGrabPx = 7.0;
constexpr qint64 kFlowHoldMs = 300;

}  // namespace

OutputView::OutputView(QWidget* parent)
    : StageView(parent)
{
    setMinimumSize(150, 84);
    setMouseTracking(true);
}

void OutputView::setLimiter(ClientFinalLimiter* limiter)
{
    m_limiter = limiter;
    takeSettingsChange();
    invalidateStill();
}

double OutputView::heightOf(double db)
{
    return db <= -100.0 ? 0.0 : std::clamp(std::pow(10.0, (db - kTopDb) / 40.0), 0.0, 1.0);
}

bool OutputView::takeSettingsChange()
{
    if (!m_limiter || m_limiter->ceilingDb() == m_ceilingDb) {
        return false;
    }
    m_ceilingDb = m_limiter->ceilingDb();
    return true;
}

// ── Readings ────────────────────────────────────────────────────────────

void OutputView::settle()
{
    m_columns.fill({});
    m_newest = kColumns - 1;
    m_inNewest = 0;
    m_quietColumns = kColumns;
    m_level = m_heldDb = m_deepestDb = m_shownDb = 0.0f;
    m_loudestDb = m_peakDb = -120.0f;
}

bool OutputView::advance(qint64 nowMs)
{
    LimiterLive live;
    if (!m_limiter || !m_limiter->readLive(live)) {
        return false;
    }
    float level = 0.0f;
    float held = 0.0f;
    if (live.hops != m_hops) {
        const std::uint32_t fresh = std::min<std::uint32_t>(
            live.hops - m_hops, std::min<std::uint32_t>(live.hops, LimiterLive::kHops));
        for (std::uint32_t i = live.hops - fresh; i != live.hops; ++i) {
            const LimiterLive::Hop& hop = live.recent[i % LimiterLive::kHops];
            if (++m_inNewest > kHopsPerColumn) {
                m_inNewest = 1;
                m_newest = (m_newest + 1) % kColumns;
                m_columns[static_cast<std::size_t>(m_newest)] = {};
                ++m_quietColumns;
            }
            Column& column = m_columns[static_cast<std::size_t>(m_newest)];
            const auto height = [](float db) {
                return static_cast<float>(heightOf(static_cast<double>(db)));
            };
            column.out = std::max(column.out, height(hop.outputDb));
            column.in = std::max(column.in, height(hop.inputDb));
            column.ceiling = height(hop.ceilingDb);
            column.held = column.held || hop.gainDb < kHeldDb;
            if (hop.inputDb >= kVoiceDb) {
                m_quietColumns = 0;
            }
            level = std::max(level, height(hop.outputDb));
            held = std::max(held, -hop.gainDb);
            m_loudestDb = std::max(m_loudestDb, hop.outputDb);
        }
        m_hops = live.hops;
        m_flowMs = nowMs;
    }
    m_level = toward(m_level, level, 0.8f, 0.25f);
    m_heldDb = toward(m_heldDb, held, 0.9f, 0.2f);
    m_deepestDb = std::max(m_deepestDb, held);
    if (nowMs - m_shownMs >= kMeterReadoutUpdateMs) {
        m_shownDb = m_deepestDb;
        m_peakDb = m_loudestDb;
        m_deepestDb = 0.0f;
        m_loudestDb = -120.0f;
        m_shownMs = nowMs;
    }
    // While audio runs, until the last word has passed out of the picture.
    return nowMs - m_flowMs <= kFlowHoldMs && m_quietColumns < kColumns;
}

QString OutputView::spokenState() const
{
    if (!m_limiter || !isRunning()) {
        return tr("Limiter off");
    }
    if (!isHearing() || m_peakDb < kVoiceDb) {
        return tr("No audio");
    }
    const QString peak = QString::number(static_cast<double>(m_peakDb), 'f', 1);
    return m_shownDb < 0.05f
        ? tr("Under the ceiling, peak %1 dB").arg(peak)
        : tr("Holding back %1 dB, peak %2 dB")
              .arg(QString::number(static_cast<double>(m_shownDb), 'f', 1), peak);
}

// ── Geometry ────────────────────────────────────────────────────────────

QRectF OutputView::plot() const
{
    return QRectF(rect()).adjusted(1.0, kFieldTop, -1.0, -kBottomInset);
}

double OutputView::yOf(double height) const
{
    const QRectF r = plot();
    return r.bottom() - height * r.height();
}

const OutputView::Column& OutputView::column(int i) const
{
    return m_columns[static_cast<std::size_t>((m_newest + 1 + i) % kColumns)];
}

double OutputView::xOf(double i) const
{
    // The newest column grows out of the right edge.
    const QRectF r = plot();
    const double step = r.width() / (kColumns - 2);
    const double part = static_cast<double>(m_inNewest) / kHopsPerColumn;
    return r.right() - (kColumns - 1 - i + part - 1.0) * step;
}

bool OutputView::overCeiling(const QPointF& pos) const
{
    return std::abs(pos.y() - yOf(heightOf(static_cast<double>(m_ceilingDb)))) < kGrabPx;
}

// ── Painting ────────────────────────────────────────────────────────────

void OutputView::paintStill(QPainter& p, const Palette& c)
{
    const QRectF r = plot();
    const double y = yOf(heightOf(static_cast<double>(m_ceilingDb)));
    drawField(p, c, r, {r.right(), y});
    p.setPen(QPen(c.line, 1.0));
    for (const int db : {-6, -12, -24, -40}) {
        const double at = yOf(heightOf(db));
        if (std::abs(at - y) > 3.0) {
            p.drawLine(QPointF(r.left(), at), QPointF(r.right(), at));
        }
    }

    QFont small = font();
    small.setPixelSize(10);
    p.setFont(small);
    p.setPen(c.muted);
    const QRectF under(r.left(), r.bottom() + 3.0, r.width(), 14.0);
    p.drawText(under, Qt::AlignLeft | Qt::AlignVCenter, tr("4 s ago"));
    p.drawText(under, Qt::AlignRight | Qt::AlignVCenter, tr("Now"));
    drawKeys(p, c, under.adjusted(44.0, 0.0, -44.0, 0.0),
             {{tr("Voice out"), tr("Out"), c.bright}, {tr("Held back"), tr("Held"), c.peak}});
}

void OutputView::paintLive(QPainter& p, const Palette& c)
{
    const QRectF r = plot();
    const double horizon = yOf(heightOf(static_cast<double>(m_ceilingDb)));

    p.save();
    p.setClipRect(r);
    if (isHearing()) {
        QPolygonF body;
        body.reserve(kColumns + 2);
        QPolygonF crest;
        crest.reserve(kColumns);
        for (int i = 0; i < kColumns; ++i) {
            crest << QPointF(xOf(i), yOf(static_cast<double>(column(i).out)));
        }
        crest.last().setX(r.right());
        body << QPointF(crest.first().x(), r.bottom());
        body += crest;
        body << r.bottomRight();
        QLinearGradient deep(0.0, horizon, 0.0, r.bottom());
        deep.setColorAt(0.0, withAlpha(c.bright, 0.55));
        deep.setColorAt(0.45, withAlpha(c.bright, 0.20));
        deep.setColorAt(1.0, withAlpha(c.bright, 0.03));
        p.setPen(Qt::NoPen);
        p.setBrush(deep);
        p.drawPolygon(body);

        // What came in over the ceiling and was held back, run by run.
        QLinearGradient dawn(0.0, horizon, 0.0, r.top());
        dawn.setColorAt(0.0, withAlpha(c.peak, 0.85));
        dawn.setColorAt(1.0, withAlpha(c.peak, 0.18));
        for (int i = 0; i < kColumns; ++i) {
            if (!column(i).held || column(i).in <= column(i).ceiling) {
                continue;
            }
            QPolygonF over;
            QPolygonF base;
            const auto foot = [&](int k) { return yOf(static_cast<double>(column(k).ceiling)); };
            over << QPointF(xOf(i - 0.5), foot(i));
            int k = i;
            for (; k < kColumns && column(k).held && column(k).in > column(k).ceiling; ++k) {
                over << QPointF(xOf(k), yOf(static_cast<double>(column(k).in)));
                base << QPointF(xOf(k), foot(k));
            }
            over << QPointF(xOf(k - 0.5), foot(k - 1));
            for (int b = static_cast<int>(base.size()) - 1; b >= 0; --b) {
                over << base[b];
            }
            p.setBrush(dawn);
            p.drawPolygon(over);
            i = k;
        }
        p.setBrush(Qt::NoBrush);
        // The crest, opaque and thin: 160 points at 30 frames a second.
        p.setPen(QPen(mixed(c.ground, c.bright, 0.9), 0.0));
        p.drawPolyline(crest);
    }

    // The horizon, gold where the voice presses against it now.
    const double press = isHearing()
        ? std::clamp(static_cast<double>(m_heldDb) / 4.0, 0.0, 1.0) : 0.0;
    p.setPen(QPen(isRunning() ? c.soft : c.muted, 1.2));
    p.drawLine(QPointF(r.left(), horizon), QPointF(r.right(), horizon));
    if (press > 0.02) {
        QLinearGradient light(r.right() - 0.6 * r.width(), 0.0, r.right(), 0.0);
        light.setColorAt(0.0, withAlpha(c.peak, 0.0));
        light.setColorAt(1.0, withAlpha(c.peak, press));
        p.setPen(QPen(light, 2.2));
        p.drawLine(QPointF(r.left(), horizon), QPointF(r.right(), horizon));
    }
    p.restore();

    QFont small = font();
    small.setPixelSize(11);
    p.setFont(small);
    const QFontMetricsF metrics(small);
    const QString text = tr("Ceiling");
    // Above the line where there is room, on a ground that keeps it readable
    // over the peaks.
    const double width = metrics.horizontalAdvance(text) + 10.0;
    const bool above = horizon - r.top() > 17.0;
    const QRectF label(r.left() + 5.0, above ? horizon - 16.5 : horizon + 2.5, width, 14.0);
    p.setPen(Qt::NoPen);
    p.setBrush(withAlpha(c.ground, 0.82));
    p.drawRoundedRect(label, 4.0, 4.0);
    p.setBrush(Qt::NoBrush);
    p.setPen(isRunning() ? c.ink : c.muted);
    p.drawText(label, Qt::AlignCenter, text);

    if (isHearing() && m_level > 0.01f) {
        const QPointF now(r.right(), yOf(static_cast<double>(m_level)));
        drawGlow(p, now, 1.0, true);
        p.setPen(Qt::NoPen);
        p.setBrush(c.hot);
        p.drawEllipse(now, 3.2, 3.2);
        p.setBrush(Qt::NoBrush);
    }
}

// ── Hands ───────────────────────────────────────────────────────────────

void OutputView::mousePressEvent(QMouseEvent* event)
{
    if (!m_limiter || event->button() != Qt::LeftButton || !overCeiling(event->position())) {
        QWidget::mousePressEvent(event);
        return;
    }
    m_drag = true;
    event->accept();
}

void OutputView::mouseMoveEvent(QMouseEvent* event)
{
    if (!m_drag) {
        setCursor(m_limiter && overCeiling(event->position()) ? Qt::SizeVerCursor : Qt::ArrowCursor);
        QWidget::mouseMoveEvent(event);
        return;
    }
    const QRectF r = plot();
    const double height = std::clamp((r.bottom() - event->position().y()) / std::max(1.0, r.height()),
                                     0.01, 1.0);
    emit ceilingChanged(static_cast<float>(
        std::clamp(kTopDb + 40.0 * std::log10(height), -12.0, 0.0)));
    update();
    event->accept();
}

void OutputView::mouseReleaseEvent(QMouseEvent* event)
{
    if (!m_drag) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    m_drag = false;
    event->accept();
}

bool OutputView::event(QEvent* event)
{
    if (event->type() != QEvent::ToolTip || !m_limiter) {
        return StageView::event(event);
    }
    const auto* help = static_cast<QHelpEvent*>(event);
    if (plot().contains(help->pos())) {
        QToolTip::showText(help->globalPos(),
            tr("The loudest peaks of the last 4 seconds on their way to the radio. No peak passes "
               "the ceiling: LIM turns down what would, shown above the line. Drag the line to "
               "move the ceiling, now %1 dB.").arg(static_cast<double>(m_ceilingDb), 0, 'f', 1),
            this);
    } else {
        QToolTip::hideText();
        event->ignore();
    }
    return true;
}

}  // namespace AetherSDR
