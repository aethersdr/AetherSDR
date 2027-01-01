#include "GateView.h"

#include "MeterSmoother.h"
#include "core/ClientGate.h"

#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

using namespace stagelight;

namespace {

constexpr qint64 kFlowHoldMs = 300;
constexpr double kBottomInset = 18.0;
constexpr double kApart = 10.0;
constexpr double kGrabPx = 7.0;

}  // namespace

GateView::GateView(QWidget* parent)
    : StageView(parent)
{
    setObjectName(QStringLiteral("aetherGatePicture"));
    setAccessibleName(tr("What the gate lets through"));
    setToolTip(tr("Left: the received level of the last 4 seconds, and what the gate let through. "
                  "Right: how loud each input level comes out. Drag the solid line to set the "
                  "threshold; the gate closes again below the dashed one."));
    setMouseTracking(true);
}

void GateView::setGate(ClientGate* gate)
{
    m_gate = gate;
    m_blocks = gate ? gate->liveBlocks() : 0;
    takeSettingsChange();
    settle();
    invalidateStill();
}

float GateView::passedDb(float inDb) const
{
    const float held = std::max((inDb - m_set.threshold) * (m_set.ratio - 1.0f), m_set.floor);
    return inDb + std::min(held, 0.0f);
}

bool GateView::takeSettingsChange()
{
    if (!m_gate) {
        return false;
    }
    const Settings now{m_gate->thresholdDb(), m_gate->returnDb(), m_gate->ratio(), m_gate->floorDb()};
    if (now == m_set) {
        return false;
    }
    m_set = now;
    return true;
}

// ── Readings ────────────────────────────────────────────────────────────

void GateView::settle()
{
    m_columns.fill({});
    m_newest = kColumns - 1;
    m_quietColumns = kColumns;
    m_inDb = m_outDb = kMinDb;
    m_heldDb = m_shownDb = 0.0f;
    m_open = false;
}

bool GateView::advance(qint64 nowMs)
{
    if (!m_gate) {
        return false;
    }
    const std::uint32_t blocks = m_gate->liveBlocks();
    if (blocks == m_blocks) {
        return isHearing() && nowMs - m_flowMs <= kFlowHoldMs;
    }
    m_blocks = blocks;
    m_flowMs = nowMs;
    const float in = m_gate->inputPeakDb();
    if (!isHearing() && in <= kMinDb) {
        return false;
    }
    const float out = m_gate->outputPeakDb();
    m_newest = (m_newest + 1) % kColumns;
    m_columns[static_cast<std::size_t>(m_newest)] = {std::max(in, kMinDb), std::max(out, kMinDb)};
    m_quietColumns = in > kMinDb ? 0 : m_quietColumns + 1;
    m_inDb = toward(m_inDb, std::max(in, kMinDb), 0.8f, 0.3f);
    m_outDb = toward(m_outDb, std::max(out, kMinDb), 0.8f, 0.3f);
    m_open = m_gate->gateOpen();
    m_heldDb = std::max(m_heldDb, -m_gate->gainReductionDb());
    if (nowMs - m_shownMs >= kMeterReadoutUpdateMs) {
        m_shownDb = m_heldDb;
        m_heldDb = 0.0f;
        m_shownMs = nowMs;
    }
    return m_quietColumns < kColumns;
}

QString GateView::spokenState() const
{
    if (!isRunning()) {
        return tr("Gate off");
    }
    if (!isHearing()) {
        return tr("No audio");
    }
    return m_open ? tr("Open") : tr("Closed, holding back %1 dB").arg(qRound(m_shownDb));
}

// ── Geometry ────────────────────────────────────────────────────────────

QRectF GateView::curve() const
{
    const double height = std::max(0.0, this->height() - kTopInset - kBottomInset);
    const double side = std::min(height, 0.36 * width());
    return {width() - side, kTopInset, side, height};
}

QRectF GateView::past() const
{
    const QRectF right = curve();
    return {0.0, right.top(), std::max(0.0, right.left() - kApart), right.height()};
}

double GateView::yOf(float db) const
{
    const QRectF r = past();
    return r.top() + static_cast<double>(db / kMinDb) * r.height();
}

double GateView::xOf(float db) const
{
    const QRectF r = curve();
    return r.right() - static_cast<double>(db / kMinDb) * r.width();
}

bool GateView::overThreshold(const QPointF& pos) const
{
    return pos.x() <= past().right() && std::abs(pos.y() - yOf(m_set.threshold)) < kGrabPx;
}

// ── Painting ────────────────────────────────────────────────────────────

void GateView::paintStill(QPainter& p, const Palette& c)
{
    const QRectF left = past();
    const QRectF right = curve();
    if (left.height() < 4.0) {
        return;
    }
    const bool lit = isRunning();
    drawField(p, c, left, {left.right(), left.bottom()});
    drawField(p, c, right, right.center());

    QFont small = font();
    small.setPixelSize(9);
    p.setFont(small);
    for (const float db : {-20.0f, -40.0f, -60.0f}) {
        p.setPen(QPen(withAlpha(c.line, 0.8), 1.0));
        p.drawLine(QPointF(left.left(), yOf(db)), QPointF(left.right(), yOf(db)));
        p.drawLine(QPointF(right.left(), yOf(db)), QPointF(right.right(), yOf(db)));
        p.drawLine(QPointF(xOf(db), right.top()), QPointF(xOf(db), right.bottom()));
        p.setPen(c.muted);
        p.drawText(QRectF(xOf(db) - 15.0, right.bottom() + 2.0, 30.0, 12.0), Qt::AlignCenter,
                   QString::number(static_cast<int>(db)));
        p.drawText(QRectF(right.left() - 0.0, yOf(db) - 12.0, 24.0, 12.0),
                   Qt::AlignRight | Qt::AlignVCenter, QString::number(static_cast<int>(db)));
    }
    small.setPixelSize(10);
    p.setFont(small);
    const QRectF under(left.left(), left.bottom() + 3.0, left.width(), 14.0);
    p.drawText(under, Qt::AlignLeft | Qt::AlignVCenter, tr("4 s ago"));
    p.drawText(under, Qt::AlignRight | Qt::AlignVCenter, tr("Now"));
    drawKeys(p, c, {left.left(), 0.0, left.width(), kTopInset - 3.0},
             {{tr("Received"), tr("In"), c.accent, 1.4},
              {tr("Let through"), tr("Out"), c.bright, 2.4},
              {tr("Held back"), tr("Held"), c.peak, 8.0}});
    p.setFont(small);
    p.setPen(lit ? c.soft : c.muted);
    p.drawText(QRectF(right.left(), 0.0, right.width(), kTopInset - 3.0), Qt::AlignCenter,
               tr("Input to output"));

    // The curve: closed, and the way it stays open down to the return level.
    p.save();
    p.setClipRect(right);
    p.setPen(QPen(c.lineHi, 1.0, Qt::DotLine));
    p.drawLine(right.bottomLeft(), right.topRight());
    QPolygonF line;
    for (float db = kMinDb; db <= 0.0f; db += 1.0f) {
        line << QPointF(xOf(db), yOf(std::max(passedDb(db), kMinDb)));
    }
    const float closes = std::max(m_set.threshold - m_set.hysteresis, kMinDb);
    p.setPen(QPen(lit ? withAlpha(c.bright, 0.7) : c.muted, 1.2, Qt::DashLine));
    p.drawLine(QPointF(xOf(closes), yOf(closes)), QPointF(xOf(m_set.threshold), yOf(m_set.threshold)));
    drawLight(p, line, QBrush(lit ? c.bright : c.muted), withAlpha(c.bright, lit ? 0.30 : 0.0), 2.2);
    p.restore();
}

void GateView::paintLive(QPainter& p, const Palette& c)
{
    const QRectF r = past();
    if (r.height() < 4.0) {
        return;
    }
    const bool lit = isRunning();
    p.save();
    p.setClipRect(r);
    if (isHearing()) {
        QPolygonF in;
        QPolygonF out;
        const double step = r.width() / (kColumns - 1);
        for (int i = 0; i < kColumns; ++i) {
            const Column& column = m_columns[static_cast<std::size_t>((m_newest + 1 + i) % kColumns)];
            in << QPointF(r.left() + i * step, yOf(column.in));
            out << QPointF(r.left() + i * step, yOf(column.out));
        }
        const auto body = [&](QPolygonF line, const QColor& high, const QColor& low) {
            line << r.bottomRight() << r.bottomLeft();
            QLinearGradient fill(0.0, r.top(), 0.0, r.bottom());
            fill.setColorAt(0.0, high);
            fill.setColorAt(1.0, low);
            p.setPen(Qt::NoPen);
            p.setBrush(fill);
            p.drawPolygon(line);
        };
        // Gold, and the rest opaque over it: what shows is what was held back.
        body(in, withAlpha(c.peak, 0.55), withAlpha(c.peak, 0.30));
        body(out, mixed(c.ground, c.bright, 0.55), mixed(c.ground, c.bright, 0.10));
        drawTrace(p, in, c.accent, 1.2);
        drawTrace(p, out, c.bright, 1.8);
    }
    const double opens = yOf(m_set.threshold);
    const double closes = yOf(std::max(m_set.threshold - m_set.hysteresis, kMinDb));
    p.setPen(QPen(lit ? c.ink : c.muted, 1.4));
    p.drawLine(QPointF(r.left(), opens), QPointF(r.right(), opens));
    p.setPen(QPen(lit ? withAlpha(c.ink, 0.6) : c.muted, 1.0, Qt::DashLine));
    p.drawLine(QPointF(r.left(), closes), QPointF(r.right(), closes));
    p.restore();

    if (!isHearing() || !lit) {
        return;
    }
    if (r.height() >= 90.0) {
        drawNumeral(p, c, QRectF(r.left() + 10.0, r.top() + 10.0, 84.0, 40.0),
                    QString::number(qRound(m_shownDb)), tr("dB"), m_open ? tr("open") : tr("held back"));
    }
    if (m_inDb > kMinDb + 0.5f) {
        const QPointF now(xOf(m_inDb), yOf(m_outDb));
        drawGlow(p, now, 1.0, true);
        p.setPen(Qt::NoPen);
        p.setBrush(c.hot);
        p.drawEllipse(now, 3.2, 3.2);
    }
}

// ── Hands ───────────────────────────────────────────────────────────────

void GateView::mousePressEvent(QMouseEvent* event)
{
    if (!m_gate || event->button() != Qt::LeftButton || !overThreshold(event->position())) {
        QWidget::mousePressEvent(event);
        return;
    }
    m_drag = true;
    event->accept();
}

void GateView::mouseMoveEvent(QMouseEvent* event)
{
    if (!m_drag) {
        setCursor(overThreshold(event->position()) ? Qt::SizeVerCursor : Qt::ArrowCursor);
        QWidget::mouseMoveEvent(event);
        return;
    }
    const QRectF r = past();
    const double share = (event->position().y() - r.top()) / std::max(1.0, r.height());
    emit thresholdChanged(static_cast<float>(std::clamp(share, 0.0, 1.0)) * kMinDb);
    event->accept();
}

void GateView::mouseReleaseEvent(QMouseEvent* event)
{
    if (!m_drag) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    m_drag = false;
    event->accept();
}

}  // namespace AetherSDR
