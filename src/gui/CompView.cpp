#include "CompView.h"

#include "MeterSmoother.h"
#include "core/ClientComp.h"

#include <QHelpEvent>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <QToolTip>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <numeric>

namespace AetherSDR {

using namespace stagelight;

namespace {

constexpr float kVoiceDb = -55.0f;        // a hop above this is audio to show
constexpr qint64 kVoiceHoldMs = 250;
constexpr qint64 kPeakHoldMs = 900;
constexpr double kGrabPx = 10.0;
constexpr double kSkylineReach = 0.24;    // of the plot
constexpr double kSkylineFull = 0.055;    // share of the voice in one dB that nearly fills it
constexpr float kSkylineKeep = 0.997f;    // per hop: about two seconds

double lengthOf(const QPointF& v)
{
    return std::hypot(v.x(), v.y());
}

}  // namespace

CompView::CompView(QWidget* parent)
    : StageView(parent)
{
    setMinimumSize(170, 150);
    setCursor(Qt::CrossCursor);
    setMouseTracking(true);
}

void CompView::setComp(ClientComp* comp)
{
    m_comp = comp;
    takeSettingsChange();
    invalidateStill();
}

// ── The curve ───────────────────────────────────────────────────────────

double CompView::liftDb() const
{
    return static_cast<double>(m_set.makeupDb) + static_cast<double>(m_set.driveDb);
}

double CompView::curveDb(double inputDb) const
{
    return inputDb + liftDb()
        + static_cast<double>(ClientComp::curveGainDb(static_cast<float>(inputDb), m_set.thresholdDb,
                                                      1.0f / std::max(1.0f, m_set.ratio),
                                                      m_set.kneeDb));
}

double CompView::outputDb(double inputDb) const
{
    const double db = curveDb(inputDb);
    return m_set.limiter ? std::min(db, static_cast<double>(m_set.ceilingDb)) : db;
}

QPointF CompView::kneeStart() const
{
    const double from = static_cast<double>(m_set.thresholdDb) - 0.5 * static_cast<double>(m_set.kneeDb);
    return {from, from + liftDb()};
}

bool CompView::takeSettingsChange()
{
    if (!m_comp) {
        return false;
    }
    const Settings now{m_comp->thresholdDb(), m_comp->ratio(), m_comp->kneeDb(),
                       m_comp->makeupDb(), m_comp->driveDb(), m_comp->limiterCeilingDb(),
                       m_comp->limiterEnabled()};
    if (now == m_set) {
        return false;
    }
    m_set = now;
    m_trail.fill(0.0f);
    return true;
}

// ── Readings ────────────────────────────────────────────────────────────

void CompView::settle()
{
    m_lastVoiceMs = -1;
    m_level = static_cast<float>(kMinDb);
    m_reductionDb = m_deepestDb = m_shownDb = m_peakDb = m_limiterDb = 0.0f;
    m_outputDb = static_cast<float>(kMinDb);
    m_in.fill(0.0f);
    m_out.fill(0.0f);
    m_trail.fill(0.0f);
}

void CompView::addLevel(Bins& bins, float db)
{
    for (float& bin : bins) {
        bin *= kSkylineKeep;
    }
    const int at = static_cast<int>(std::floor(static_cast<double>(db) - kMinDb));
    if (at >= 0) {
        bins[static_cast<std::size_t>(std::min(at, kBins - 1))] += 1.0f - kSkylineKeep;
    }
}

bool CompView::advance(qint64 nowMs)
{
    if (!m_comp) {
        return false;
    }
    CompLive live;
    float detector = static_cast<float>(kMinDb);
    float output = static_cast<float>(kMinDb);
    float reduction = 0.0f;
    float limiter = 0.0f;
    if (m_comp->readLive(live) && live.hops != m_hops) {
        const std::uint32_t fresh = std::min<std::uint32_t>(
            live.hops - m_hops, std::min<std::uint32_t>(live.hops, CompLive::kHops));
        m_curveOn = live.curveOn != 0;
        for (std::uint32_t i = live.hops - fresh; i != live.hops; ++i) {
            const CompLive::Hop& hop = live.recent[i % CompLive::kHops];
            // The radio can hold the compressor's work; then nothing here
            // happened.
            if (!m_curveOn || hop.inputDb < kVoiceDb) {
                continue;
            }
            m_lastVoiceMs = nowMs;
            addLevel(m_in, hop.inputDb);
            addLevel(m_out, hop.outputDb);
            output = std::max(output, hop.outputDb);
            detector = std::max(detector, hop.detectorDb);
            reduction = std::max(reduction, -hop.gainDb);
            limiter = std::max(limiter, -hop.limiterDb);
        }
        m_hops = live.hops;
    }
    const bool voice = m_lastVoiceMs >= 0 && nowMs - m_lastVoiceMs <= kVoiceHoldMs;
    if (!voice) {
        for (Bins* bins : {&m_in, &m_out}) {
            for (float& bin : *bins) {
                bin = isMotionReduced() ? 0.0f : bin * 0.93f;
            }
        }
    }
    m_level = toward(m_level, detector, 0.75f, 0.22f);
    m_reductionDb = toward(m_reductionDb, reduction, 0.75f, 0.22f);
    m_outputDb = toward(m_outputDb, output, 0.75f, 0.22f);
    m_limiterDb = toward(m_limiterDb, limiter, 0.9f, 0.18f);
    m_deepestDb = std::max(m_deepestDb, reduction);
    if (nowMs - m_shownMs >= kMeterReadoutUpdateMs) {
        m_shownDb = m_deepestDb;
        m_deepestDb = 0.0f;
        m_shownMs = nowMs;
    }
    if (reduction >= m_peakDb) {
        m_peakDb = reduction;
        m_peakMs = nowMs;
    } else if (nowMs - m_peakMs > kPeakHoldMs) {
        m_peakDb = isMotionReduced() ? reduction : std::max(reduction, m_peakDb - 0.4f);
    }

    const QPointF knee = kneeStart();
    const double over = static_cast<double>(m_level) - knee.x();
    m_trail[static_cast<std::size_t>(m_trailAt)] = over > 0.0 && !isMotionReduced()
        ? static_cast<float>(lengthOf({over, curveDb(static_cast<double>(m_level)) - knee.y()}))
        : 0.0f;
    m_trailAt = (m_trailAt + 1) % kTrail;

    const float mass = std::accumulate(m_in.begin(), m_in.end(), 0.0f);
    return voice || mass > 0.01f || m_reductionDb > 0.05f || m_peakDb > 0.05f;
}

QString CompView::spokenState() const
{
    if (!m_comp || !isRunning()) {
        return tr("Compressor off");
    }
    if (!isHearing()) {
        return tr("No audio");
    }
    QString text = m_shownDb < 0.05f
        ? tr("Not reducing, output %1 dB").arg(static_cast<double>(m_outputDb), 0, 'f', 0)
        : tr("Reducing by %1 dB, output %2 dB")
              .arg(static_cast<double>(m_shownDb), 0, 'f', 1)
              .arg(static_cast<double>(m_outputDb), 0, 'f', 0);
    if (m_limiterDb > 0.05f) {
        text += tr(", limiter at work");
    }
    return text;
}

// ── Geometry ────────────────────────────────────────────────────────────

QRectF CompView::plot() const
{
    return QRectF(rect()).adjusted(1.0, kTopInset, -1.0, -kBottomInset);
}

QPointF CompView::at(double inputDb, double levelDb) const
{
    const QRectF r = plot();
    return {r.left() + (inputDb - kMinDb) / (kMaxDb - kMinDb) * r.width(),
            r.bottom() - (levelDb - kMinDb) / (kMaxDb - kMinDb) * r.height()};
}

QPointF CompView::ratioHandle() const
{
    const double t = static_cast<double>(m_set.thresholdDb);
    return at(t, std::clamp(outputDb(t), kMinDb, kMaxDb));
}

QPolygonF CompView::line(double fromDb, double toDb) const
{
    QPolygonF points;
    constexpr double kStep = 1.0;
    for (double db = fromDb; db < toDb; db += kStep) {
        points << at(db, outputDb(db));
    }
    points << at(toDb, outputDb(toDb));
    return points;
}

QPolygonF CompView::arc(double radiusDb) const
{
    const QPointF knee = kneeStart();
    // Where the curve is this far from the knee.
    double low = 0.0;
    double high = radiusDb;
    for (int i = 0; i < 18; ++i) {
        const double mid = 0.5 * (low + high);
        const double far = lengthOf({mid, curveDb(knee.x() + mid) - knee.y()});
        (far < radiusDb ? low : high) = mid;
    }
    const double end = std::atan2(curveDb(knee.x() + low) - knee.y(), low);
    constexpr double kStraight = std::numbers::pi / 4.0;
    constexpr int kSteps = 10;
    QPolygonF points;
    points.reserve(kSteps + 1);
    for (int i = 0; i <= kSteps; ++i) {
        const double a = std::lerp(kStraight, end, static_cast<double>(i) / kSteps);
        points << at(knee.x() + radiusDb * std::cos(a), knee.y() + radiusDb * std::sin(a));
    }
    return points;
}

// The levels of the last seconds as an outline standing on the input axis, or
// on the right edge for the output.
QPolygonF CompView::skyline(const Bins& bins, bool output) const
{
    const QRectF r = plot();
    const auto bin = [&](int i) {
        return static_cast<double>(bins[static_cast<std::size_t>(std::clamp(i, 0, kBins - 1))]);
    };
    // Shares of what was heard, so that the outline stands from the first word.
    // It rises over the first moment and sinks with the last.
    const double heard = std::accumulate(bins.begin(), bins.end(), 0.0);
    const double whole = std::max(heard, 0.12);
    QPolygonF points;
    points.reserve(kBins + 2);
    points << (output ? r.bottomRight() : r.bottomLeft());
    for (int i = 0; i < kBins; ++i) {
        const double smooth = (bin(i - 2) + 2.0 * bin(i - 1) + 3.0 * bin(i) + 2.0 * bin(i + 1)
                               + bin(i + 2)) / 9.0;
        const double height = std::tanh(smooth / whole / kSkylineFull) * kSkylineReach;
        const double db = kMinDb + i + 0.5;
        points << (output ? QPointF(r.right() - height * r.width(), at(0.0, db).y())
                          : QPointF(at(db, 0.0).x(), r.bottom() - height * r.height()));
    }
    points << (output ? r.topRight() : r.bottomRight());
    return points;
}

// ── Painting ────────────────────────────────────────────────────────────

void CompView::paintStill(QPainter& p, const Palette& c)
{
    const QRectF r = plot();
    const bool on = isRunning();
    const double threshold = static_cast<double>(m_set.thresholdDb);
    const QPointF handle = ratioHandle();
    drawField(p, c, r, handle);

    // Scale: hairlines, and the input levels under them.
    QFont small = font();
    small.setPixelSize(10);
    p.setFont(small);
    const double chevronX = at(threshold, 0.0).x();
    for (const int db : {-48, -36, -24, -12}) {
        const QPointF cross = at(db, db);
        p.setPen(QPen(c.line, 1.0));
        p.drawLine(QPointF(cross.x(), r.top()), QPointF(cross.x(), r.bottom()));
        p.drawLine(QPointF(r.left(), cross.y()), QPointF(r.right(), cross.y()));
        if (std::abs(cross.x() - chevronX) > 20.0) {
            p.setPen(c.muted);
            p.drawText(QRectF(cross.x() - 20.0, r.bottom() + 3.0, 40.0, 14.0), Qt::AlignCenter,
                       QString::number(db));
        }
    }

    p.save();
    p.setClipRect(r);
    // The straight line the curve leaves.
    p.setPen(QPen(withAlpha(c.lineHi, 0.9), 1.0));
    p.drawLine(at(kMinDb, kMinDb + liftDb()), at(kMaxDb, kMaxDb + liftDb()));
    if (m_set.limiter) {
        const double y = at(0.0, static_cast<double>(m_set.ceilingDb)).y();
        p.setPen(QPen(withAlpha(c.soft, on ? 0.45 : 0.25), 1.0));
        p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
    }
    QPen guide(withAlpha(on ? c.accent : c.muted, 0.55), 1.0);
    guide.setDashPattern({4.0, 3.0});
    p.setPen(guide);
    p.drawLine(QPointF(handle.x(), handle.y()), QPointF(handle.x(), r.bottom()));

    const QPolygonF curve = line(kMinDb, kMaxDb);
    if (on) {
        drawLight(p, curve, withAlpha(c.accent, 0.80), c.accent, 1.8, 0.7);
    } else {
        p.setPen(QPen(withAlpha(c.muted, 0.8), 1.8));
        p.drawPolyline(curve);
    }
    p.restore();

    // What can be taken hold of: the threshold's chevron and the knee's ring.
    QPainterPath chevron;
    chevron.moveTo(chevronX, r.bottom() + 1.0);
    chevron.lineTo(chevronX - 6.0, r.bottom() + 11.0);
    chevron.lineTo(chevronX + 6.0, r.bottom() + 11.0);
    chevron.closeSubpath();
    if (on) {
        drawGlow(p, {chevronX, r.bottom() + 6.0}, 0.45);
        drawGlow(p, handle, 0.8);
    }
    p.setPen(Qt::NoPen);
    p.setBrush(on ? c.accent : c.muted);
    p.drawPath(chevron);
    p.setPen(QPen(on ? c.accent : c.muted, 2.0));
    p.setBrush(on ? c.hot : c.ground);
    p.drawEllipse(handle, 5.0, 5.0);
    p.setBrush(Qt::NoBrush);
}

void CompView::paintLive(QPainter& p, const Palette& c)
{
    const QRectF r = plot();
    // The number stands in the corner the curve leaves empty.
    const double boxHeight = std::clamp(r.height() * 0.24, 40.0, 78.0);
    const bool high = curveDb(-34.0) > -26.0;
    const QRectF box = high
        ? QRectF(r.left() + r.width() * 0.52, r.bottom() - boxHeight - r.height() * 0.26, 0.0, boxHeight)
        : QRectF(r.left() + std::min(14.0, r.width() * 0.045), r.top() + 14.0, 0.0, boxHeight);
    const auto number = [&](float db) {
        if (high && isHearing()) {
            // The voice's way up crosses here.
            const QRectF behind(box.left() - 16.0, box.top() - 16.0, boxHeight * 1.9 + 32.0,
                                boxHeight + 34.0);
            QRadialGradient dark(QPointF(0.5, 0.5), 0.5);
            dark.setCoordinateMode(QGradient::ObjectBoundingMode);
            dark.setColorAt(0.0, withAlpha(c.ground, 0.92));
            dark.setColorAt(0.6, withAlpha(c.ground, 0.80));
            dark.setColorAt(1.0, withAlpha(c.ground, 0.0));
            p.setPen(Qt::NoPen);
            p.setBrush(dark);
            p.drawRect(behind);
            p.setBrush(Qt::NoBrush);
        }
        drawNumeral(p, c, box, QString::number(static_cast<double>(db), 'f', 1), tr("dB"),
                    tr("Gain reduction"));
    };
    if (!isHearing()) {
        number(0.0f);
        return;
    }

    p.save();
    p.setClipRect(r);

    // Where the voice came in, and where it went out.
    const QPolygonF in = skyline(m_in, false);
    const QPolygonF out = skyline(m_out, true);
    QLinearGradient inLight(r.bottomLeft(), QPointF(r.left(), r.bottom() - kSkylineReach * r.height()));
    inLight.setColorAt(0.0, withAlpha(c.accent, 0.04));
    inLight.setColorAt(1.0, withAlpha(c.accent, 0.42));
    QLinearGradient outLight(r.topRight(), QPointF(r.right() - kSkylineReach * r.width(), r.top()));
    outLight.setColorAt(0.0, withAlpha(c.bright, 0.04));
    outLight.setColorAt(1.0, withAlpha(c.bright, 0.42));
    p.setPen(Qt::NoPen);
    p.setBrush(inLight);
    p.drawPolygon(in);
    p.setBrush(outLight);
    p.drawPolygon(out);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(withAlpha(c.accent, 0.75), 1.2));
    p.drawPolyline(in);
    p.setPen(QPen(withAlpha(c.bright, 0.75), 1.2));
    p.drawPolyline(out);

    // The wedge the curve takes out, up to where the voice stands.
    const double level = std::clamp(static_cast<double>(m_level), kMinDb, kMaxDb);
    const QPointF knee = kneeStart();
    const QPointF rider = at(level, outputDb(level));
    const double over = level - knee.x();
    if (over > 0.0 && m_set.ratio > 1.0f) {
        const double radius = lengthOf({over, curveDb(level) - knee.y()});
        for (int i = 0; i < kTrail; ++i) {
            const double past = static_cast<double>(
                m_trail[static_cast<std::size_t>((m_trailAt + i) % kTrail)]);
            if (past > 0.5) {
                const double age = static_cast<double>(i + 1) / kTrail;
                p.setPen(QPen(withAlpha(c.accent, 0.08 + 0.60 * age * age), 0.0));
                p.drawPolyline(arc(past));
            }
        }
        const QPolygonF edge = arc(radius);
        QPolygonF wedge;
        wedge << at(knee.x(), knee.y());
        for (const QPointF& point : edge) {
            wedge << point;
        }
        for (double db = level; db > knee.x(); db -= 1.0) {
            wedge << at(db, curveDb(db));
        }
        QRadialGradient light(at(knee.x(), knee.y()), std::max(1.0, lengthOf(edge.first()
                                                                             - at(knee.x(), knee.y()))));
        light.setColorAt(0.0, withAlpha(c.accent, 0.04));
        light.setColorAt(1.0, withAlpha(c.accent, 0.46));
        p.setPen(Qt::NoPen);
        p.setBrush(light);
        p.drawPolygon(wedge);
        p.setBrush(Qt::NoBrush);
        drawLight(p, edge, c.accent, c.accent, 1.8);
    }
    // The deepest reduction of the last moment.
    if (m_peakDb > 0.3f && m_set.ratio > 1.0f) {
        const double slope = 1.0 - 1.0 / static_cast<double>(m_set.ratio);
        const double at0 = std::min(kMaxDb, static_cast<double>(m_set.thresholdDb)
                                                + static_cast<double>(m_peakDb) / slope);
        const double reach = at0 - knee.x();
        if (reach > 0.0) {
            const QPolygonF peak = arc(lengthOf({reach, curveDb(at0) - knee.y()}));
            p.setPen(QPen(withAlpha(c.peak, 0.22), 5.0, Qt::SolidLine, Qt::FlatCap));
            p.drawPolyline(peak);
            p.setPen(QPen(c.peak, 1.6, Qt::SolidLine, Qt::FlatCap));
            p.drawPolyline(peak);
        }
    }
    // The limiter pressing the voice down.
    if (m_limiterDb > 0.05f) {
        const double y = at(0.0, static_cast<double>(m_set.ceilingDb)).y();
        const double press = std::clamp(static_cast<double>(m_limiterDb) / 6.0, 0.25, 1.0);
        p.setPen(QPen(withAlpha(c.peak, 0.25 * press), 7.0));
        p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
        p.setPen(QPen(withAlpha(c.peak, press), 1.6));
        p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
    }

    // The voice's way: up from its level to the curve, and out to the right.
    QLinearGradient up(rider, QPointF(rider.x(), r.bottom()));
    up.setColorAt(0.0, withAlpha(c.accent, 0.9));
    up.setColorAt(1.0, withAlpha(c.accent, 0.25));
    p.setPen(QPen(up, 1.2));
    p.drawLine(rider, QPointF(rider.x(), r.bottom()));
    QLinearGradient across(rider, QPointF(r.right(), rider.y()));
    across.setColorAt(0.0, withAlpha(c.bright, 0.25));
    across.setColorAt(1.0, withAlpha(c.bright, 0.95));
    p.setPen(QPen(across, 1.2));
    p.drawLine(rider, QPointF(r.right(), rider.y()));

    // The curve, lit as far as the voice reaches.
    if (level > kMinDb + 1.0) {
        QLinearGradient reach(at(kMinDb, 0.0), QPointF(rider.x(), 0.0));
        reach.setColorAt(0.0, withAlpha(c.accent, 0.3));
        reach.setColorAt(1.0, c.hot);
        drawLight(p, line(kMinDb, level), reach, c.accent, 2.2);
    }
    p.restore();
    drawGlow(p, rider, 1.0);
    p.setPen(Qt::NoPen);
    p.setBrush(c.hot);
    p.drawEllipse(rider, 3.4, 3.4);
    p.setBrush(Qt::NoBrush);
    number(m_shownDb);
}

// ── Hands ───────────────────────────────────────────────────────────────

bool CompView::overThreshold(const QPointF& pos) const
{
    return std::abs(pos.x() - ratioHandle().x()) < kGrabPx;
}

bool CompView::overRatio(const QPointF& pos) const
{
    return lengthOf(pos - ratioHandle()) < kGrabPx;
}

void CompView::mousePressEvent(QMouseEvent* event)
{
    if (!m_comp || event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    if (overRatio(event->position())) {
        m_drag = Drag::Ratio;
        m_dragY = event->position().y();
        m_dragRatio = m_comp->ratio();
        setCursor(Qt::SizeVerCursor);
    } else if (overThreshold(event->position())) {
        m_drag = Drag::Threshold;
        setCursor(Qt::SizeHorCursor);
    } else {
        QWidget::mousePressEvent(event);
        return;
    }
    event->accept();
}

void CompView::mouseMoveEvent(QMouseEvent* event)
{
    if (m_drag == Drag::None || !m_comp) {
        QWidget::mouseMoveEvent(event);
        return;
    }
    if (m_drag == Drag::Threshold) {
        const QRectF r = plot();
        const double db = kMinDb + (event->position().x() - r.left()) / std::max(1.0, r.width())
                                       * (kMaxDb - kMinDb);
        emit thresholdChanged(static_cast<float>(std::clamp(db, kMinDb, kMaxDb)));
    } else {
        // Up for a higher ratio; the same travel as ClientCompEditorCanvas.
        const double scale = (event->modifiers() & Qt::ShiftModifier) ? 0.25 : 1.0;
        const double factor = std::pow(4.0, scale * (m_dragY - event->position().y()) / 200.0);
        emit ratioChanged(static_cast<float>(
            std::clamp(static_cast<double>(m_dragRatio) * factor, 1.0, 20.0)));
    }
    update();
    event->accept();
}

void CompView::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_drag == Drag::None) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    m_drag = Drag::None;
    setCursor(Qt::CrossCursor);
    event->accept();
}

bool CompView::event(QEvent* event)
{
    if (event->type() != QEvent::ToolTip || !m_comp) {
        return StageView::event(event);
    }
    const auto* help = static_cast<QHelpEvent*>(event);
    if (overRatio(help->pos())) {
        QToolTip::showText(help->globalPos(),
            QStringLiteral("<b>Ratio — %1 :1</b><br>"
                           "Amount of compression above the threshold. "
                           "Higher = harder squeeze.<br>"
                           "<i>Drag up/down to change. Hold Shift for fine adjust.</i>")
                .arg(static_cast<double>(m_comp->ratio()), 0, 'f', 2), this);
    } else if (overThreshold(help->pos())) {
        QToolTip::showText(help->globalPos(),
            QStringLiteral("<b>Threshold — %1 dBFS</b><br>"
                           "Audio level where compression begins. "
                           "Anything louder gets reduced.<br>"
                           "<i>Drag the chevron left/right, or grab anywhere along "
                           "the dashed guide line.</i>")
                .arg(static_cast<double>(m_comp->thresholdDb()), 0, 'f', 1), this);
    } else {
        QToolTip::hideText();
        event->ignore();
    }
    return true;
}

}  // namespace AetherSDR
