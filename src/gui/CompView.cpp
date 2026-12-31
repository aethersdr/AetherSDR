#include "CompView.h"

#include "MeterSmoother.h"
#include "core/ClientComp.h"

#include <QFontMetricsF>
#include <QHelpEvent>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <QToolTip>

#include <algorithm>
#include <array>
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
constexpr float kRangeKeep = 0.9985f;     // per hop: about three seconds
constexpr float kQuietShare = 0.10f;      // of the voice below its range,
constexpr float kLoudShare = 0.98f;       // and up to its loud end
constexpr double kBarHeight = 7.0;
constexpr double kBarLabel = 15.0;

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
    m_inRange = m_outRange = {};
    m_heard = 0.0f;
}

void CompView::addLevel(Bins& bins, float db)
{
    for (float& bin : bins) {
        bin *= kRangeKeep;
    }
    const int at = static_cast<int>(std::floor(static_cast<double>(db) - kMinDb));
    if (at >= 0) {
        bins[static_cast<std::size_t>(std::min(at, kBins - 1))] += 1.0f - kRangeKeep;
    }
}

CompView::Range CompView::rangeOf(const Bins& bins)
{
    const float whole = std::accumulate(bins.begin(), bins.end(), 0.0f);
    const auto level = [&](float share) {
        float sum = 0.0f;
        for (int i = 0; i < kBins; ++i) {
            const float bin = bins[static_cast<std::size_t>(i)];
            if (bin > 0.0f && sum + bin >= share * whole) {
                return static_cast<float>(kMinDb) + static_cast<float>(i)
                    + (share * whole - sum) / bin;
            }
            sum += bin;
        }
        return static_cast<float>(kMinDb);
    };
    return {level(kQuietShare), level(kLoudShare)};
}

float CompView::loudSpanDb(bool output) const
{
    const float threshold = m_set.thresholdDb;
    return output ? std::max(0.0f, m_outRange.loud
                                       - static_cast<float>(outputDb(static_cast<double>(threshold))))
                  : std::max(0.0f, m_inRange.loud - threshold);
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
    if (voice) {
        // Eased, so that a new word stretches the bars and does not jerk them.
        const bool first = m_heard <= 0.0f;
        const Range in = rangeOf(m_in);
        const Range out = rangeOf(m_out);
        const auto ease = [&](float& from, float to) {
            from = first ? to : toward(from, to, 0.2f, 0.2f);
        };
        ease(m_inRange.quiet, in.quiet);
        ease(m_inRange.loud, in.loud);
        ease(m_outRange.quiet, out.quiet);
        ease(m_outRange.loud, out.loud);
    }
    m_heard = std::min(1.0f, mass / 0.12f);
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

QRectF CompView::bars() const
{
    const QRectF r = plot();
    const double height = 2.0 * (kBarHeight + kBarLabel) + std::clamp(r.height() * 0.08, 13.0, 26.0);
    return {r.left(), r.bottom() - 2.0 - height, r.width(), height};
}

QRectF CompView::bar(bool output) const
{
    const QRectF r = bars();
    return {r.left(), output ? r.bottom() - kBarLabel - kBarHeight : r.top() + kBarLabel,
            r.width(), kBarHeight};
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
    const QFontMetricsF metrics(small);
    const double chevronX = at(threshold, 0.0).x();
    for (const int db : {-48, -36, -24, -12}) {
        const QPointF cross = at(db, db);
        p.setPen(QPen(c.line, 1.0));
        p.drawLine(QPointF(cross.x(), r.top()), QPointF(cross.x(), r.bottom()));
        p.drawLine(QPointF(r.left(), cross.y()), QPointF(r.right(), cross.y()));
        // Clear of the threshold's chevron and of the words at the ends.
        const double half = 0.5 * metrics.horizontalAdvance(QString::number(db));
        if (std::abs(cross.x() - chevronX) > 20.0
            && cross.x() - half > r.left() + metrics.horizontalAdvance(tr("Quiet")) + 6.0
            && cross.x() + half < r.right() - metrics.horizontalAdvance(tr("Loud")) - 6.0) {
            p.setPen(c.muted);
            p.drawText(QRectF(cross.x() - 20.0, r.bottom() + 3.0, 40.0, 14.0), Qt::AlignCenter,
                       QString::number(db));
        }
    }

    p.setPen(c.muted);
    const auto end = [&](const QString& word, bool right) {
        const double width = metrics.horizontalAdvance(word) + 2.0;
        const QRectF box(right ? r.right() - width : r.left(), r.bottom() + 3.0, width, 14.0);
        if (chevronX < box.left() - 8.0 || chevronX > box.right() + 8.0) {
            p.drawText(box, Qt::AlignCenter, word);
        }
    };
    end(tr("Quiet"), false);
    end(tr("Loud"), true);

    p.save();
    p.setClipRect(r);
    p.setPen(Qt::NoPen);
    p.setBrush(withAlpha(c.lineHi, 0.45));
    for (const bool output : {false, true}) {
        p.drawRect(bar(output));
    }
    p.setBrush(Qt::NoBrush);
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

void CompView::drawBarLabels(QPainter& p, const Palette& c) const
{
    const QRectF r = bars();
    QFont small = font();
    small.setPixelSize(11);
    p.setFont(small);
    p.setPen(isRunning() ? c.soft : c.muted);
    // Right of where the curve comes up through the row: on its straight part,
    // the input level is the output level less the lift.
    const QRectF field = plot();
    const double level = kMinDb + (field.bottom() - r.top()) / field.height() * (kMaxDb - kMinDb);
    const double left = std::clamp(at(level - liftDb(), 0.0).x() + 9.0, at(-46.0, 0.0).x() + 4.0,
                                   r.right() - 60.0);
    const QRectF text(left, r.top(), r.width(), kBarLabel);
    p.drawText(text, Qt::AlignLeft | Qt::AlignVCenter, isReceiving() ? tr("Audio in") : tr("Voice in"));
    p.drawText(text.translated(0.0, r.height() - kBarLabel), Qt::AlignLeft | Qt::AlignVCenter,
               isReceiving() ? tr("Audio out") : tr("Voice out"));
}

void CompView::drawBars(QPainter& p, const Palette& c) const
{
    const QRectF in = bar(false);
    const QRectF out = bar(true);
    const auto x = [&](double db) { return at(std::clamp(db, kMinDb, kMaxDb), 0.0).x(); };
    const double threshold = static_cast<double>(m_set.thresholdDb);
    const double before = p.opacity();
    p.setOpacity(before * static_cast<double>(m_heard));
    p.setPen(Qt::NoPen);

    // The whole of the voice, and its part over the threshold.
    struct Row {
        QRectF rect;
        QColor color;
        Range range;
        double loudFrom;
    };
    const std::array<Row, 2> rows{{{in, c.accent, m_inRange, threshold},
                                   {out, c.bright, m_outRange, outputDb(threshold)}}};
    const bool loud = static_cast<double>(m_inRange.loud) > threshold;
    for (const Row& row : rows) {
        const double from = x(static_cast<double>(row.range.quiet));
        const double to = std::max(from + 2.0, x(static_cast<double>(row.range.loud)));
        p.setBrush(withAlpha(row.color, 0.42));
        p.drawRoundedRect(QRectF(QPointF(from, row.rect.top()), QPointF(to, row.rect.bottom())),
                          3.0, 3.0);
        const double lit = std::max(from, x(row.loudFrom));
        if (loud && lit < to) {
            p.setBrush(row.color);
            p.drawRoundedRect(QRectF(QPointF(lit, row.rect.top()), QPointF(to, row.rect.bottom())),
                              3.0, 3.0);
        }
    }
    if (loud) {
        QPolygonF funnel;
        funnel << QPointF(x(rows[0].loudFrom), in.bottom() + 1.0)
               << QPointF(x(static_cast<double>(m_inRange.loud)), in.bottom() + 1.0)
               << QPointF(std::max(x(rows[1].loudFrom), x(static_cast<double>(m_outRange.loud))),
                          out.top() - 1.0)
               << QPointF(x(rows[1].loudFrom), out.top() - 1.0);
        QLinearGradient light(0.0, in.bottom(), 0.0, out.top());
        light.setColorAt(0.0, withAlpha(c.accent, 0.34));
        light.setColorAt(1.0, withAlpha(c.bright, 0.34));
        p.setBrush(light);
        p.drawPolygon(funnel);
    }
    p.setBrush(Qt::NoBrush);

    // This moment, in both.
    const QPointF now(x(static_cast<double>(m_level)), in.center().y());
    const QPointF then(x(static_cast<double>(m_outputDb)), out.center().y());
    p.setPen(QPen(withAlpha(c.hot, 0.55), 1.0));
    p.drawLine(now, then);
    drawGlow(p, now, 0.8);
    drawGlow(p, then, 0.8, true);
    p.setPen(QPen(c.ground, 1.5));
    p.setBrush(c.hot);
    p.drawEllipse(now, 4.2, 4.2);
    p.drawEllipse(then, 4.2, 4.2);
    p.setBrush(Qt::NoBrush);
    p.setOpacity(before);
}

void CompView::paintLive(QPainter& p, const Palette& c)
{
    const QRectF r = plot();
    // The number stands in the corner the curve leaves empty.
    const double boxHeight = std::clamp(r.height() * 0.24, 40.0, 78.0);
    const bool high = curveDb(-34.0) > -26.0;
    const QRectF box = high
        ? QRectF(r.left() + r.width() * 0.52, bars().top() - boxHeight - 12.0, 0.0, boxHeight)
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
        drawBarLabels(p, c);
        number(0.0f);
        return;
    }

    p.save();
    p.setClipRect(r);

    drawBars(p, c);
    drawBarLabels(p, c);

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

    // From the voice's level in its bar up to the curve.
    const double foot = bar(false).top();
    if (rider.y() < foot) {
        QLinearGradient up(rider, QPointF(rider.x(), foot));
        up.setColorAt(0.0, withAlpha(c.accent, 0.9));
        up.setColorAt(1.0, withAlpha(c.accent, 0.35));
        p.setPen(QPen(up, 1.2));
        p.drawLine(rider, QPointF(rider.x(), foot));
    }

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
    } else if (bars().contains(help->pos())) {
        QToolTip::showText(help->globalPos(),
            isReceiving()
                ? tr("How far the audio reaches from quiet to loud, going in and coming out: the lit "
                     "part is louder than the threshold, and the compressor makes it narrower.")
                : tr("How far your voice reaches from quiet to loud, going in and coming out: the lit "
                     "part is louder than the threshold, and the compressor makes it narrower."), this);
    } else {
        QToolTip::hideText();
        event->ignore();
    }
    return true;
}

}  // namespace AetherSDR
