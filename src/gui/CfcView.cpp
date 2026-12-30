#include "CfcView.h"

#include <QLinearGradient>
#include <QPainter>
#include <QResizeEvent>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

using namespace stagelight;

// The curve widget as the picture's hands: its geometry, gestures and menu,
// and nothing drawn.
class LightCfcCurve final : public ClientCfcCurveWidget {
public:
    using ClientCfcCurveWidget::ClientCfcCurveWidget;
    using ClientCfcCurveWidget::dbToY;
    using ClientCfcCurveWidget::freqToX;
    using ClientCfcCurveWidget::interpolate;
    using ClientCfcCurveWidget::isPostEqActive;
    using ClientCfcCurveWidget::plotRect;
    using ClientCfcCurveWidget::pointFor;
    using ClientCfcCurveWidget::xToFreq;

protected:
    void paintEvent(QPaintEvent*) override {}
};

namespace {

constexpr float kFloorDb = -60.0f;  // the foot of the picture
constexpr float kQuietDb = -100.0f;  // what lies under it may still be lifted into it
constexpr qint64 kFlowHoldMs = 300;
constexpr qint64 kNumberMs = 200;
constexpr float kNoHoldDb = 0.05f;

}  // namespace

CfcView::CfcView(QWidget* parent)
    : StageView(parent)
    , m_curve(new LightCfcCurve(this))
{
    m_curve->setToolTip(tr("The white curve is how far each pitch of your voice is lifted: the pale "
                           "light over the voice. What would rise past the 0 line is held back, "
                           "in gold. Post-EQ is applied after it.\n"
                           "Drag a point to move its band. Double-click to add a band; right-click a "
                           "point to remove it."));
    connect(m_curve, &ClientCfcCurveWidget::bandsEdited, this, &StageView::syncSettings);
    connect(m_curve, &ClientCfcCurveWidget::selectedBandChanged, this, &StageView::syncSettings);
    settle();
}

CfcView::~CfcView() = default;

ClientCfcCurveWidget* CfcView::curve() const
{
    return m_curve;
}

void CfcView::setCfc(ClientCfc* cfc)
{
    m_cfc = cfc;
    settle();
    invalidateStill();
}

// ── Where things are ────────────────────────────────────────────────────

QRectF CfcView::plot() const
{
    return m_curve->plotRect().translated(0.0, kTopInset);
}

double CfcView::xFor(double hz) const
{
    return m_curve->freqToX(hz);
}

double CfcView::yForGain(double db) const
{
    return m_curve->dbToY(db) + kTopInset;
}

double CfcView::yForVoice(double db) const
{
    const double foot = plot().bottom();
    const double zero = yForGain(0.0);
    // Past 0 it goes on at the same scale, into the curves' half.
    return std::max(plot().top(), zero + (foot - zero) * std::min(db / static_cast<double>(kFloorDb), 1.0));
}

std::size_t CfcView::pointAt(double hz)
{
    const double octaves = std::log(static_cast<double>(CfcLive::kHighHz / CfcLive::kLowHz));
    const double at = std::log(hz / static_cast<double>(CfcLive::kLowHz)) / octaves
        * (CfcLive::kPoints - 1);
    return static_cast<std::size_t>(std::clamp(qRound(at), 0, CfcLive::kPoints - 1));
}

float CfcView::voiceDb(double hz) const
{
    return m_voice[pointAt(hz)];
}

float CfcView::heldDb(double hz) const
{
    return m_held[pointAt(hz)];
}

double CfcView::liftDb(double hz) const
{
    return static_cast<double>(m_set.precompDb)
        + m_curve->interpolate(hz, ClientCfcCurveWidget::Curve::Compression);
}

// ── Readings ────────────────────────────────────────────────────────────

bool CfcView::advance(qint64 nowMs)
{
    CfcLive live;
    if (!m_cfc || !m_cfc->readLive(live)) {
        return isHearing();
    }
    const bool fresh = live.frames != m_frames;
    if (fresh) {
        m_frames = live.frames;
        m_flowMs = nowMs;
    } else if (nowMs - m_flowMs > kFlowHoldMs) {
        return false;
    }
    bool shows = false;
    for (std::size_t i = 0; i < CfcLive::kPoints; ++i) {
        if (fresh) {
            // The stage's figure falls back over seconds, as WDSP shows it.
            // Now is what would pass the limit: the voice with its lift.
            const double hz = static_cast<double>(CfcLive::pointHz(static_cast<int>(i)));
            const float over = live.inputDb[i] + static_cast<float>(liftDb(hz));
            const float held = std::clamp(over, 0.0f, std::max(0.0f, -live.gainDb[i]));
            m_voice[i] = toward(m_voice[i], std::max(live.inputDb[i], kQuietDb), 0.7f, 0.3f);
            m_held[i] = toward(m_held[i], held, 0.7f, 0.4f);
            if (held < 0.01f && m_held[i] < 0.01f) {
                m_held[i] = 0.0f;
            }
            if (held > m_highest) {
                m_highest = held;
                m_highestAt = static_cast<int>(i);
            }
        }
        shows = shows || m_voice[i] > kFloorDb + 0.5f || m_held[i] > kNoHoldDb;
    }
    // Up with the gold, down no faster than it can be read.
    if (m_highest > m_number || nowMs - m_numberMs >= kNumberMs) {
        m_numberMs = nowMs;
        m_number = m_highest;
        m_numberAt = m_highestAt;
        m_highest = 0.0f;
    }
    return shows || m_number > kNoHoldDb;
}

void CfcView::settle()
{
    m_voice.fill(kQuietDb);
    m_held.fill(0.0f);
    m_number = m_highest = 0.0f;
}

bool CfcView::takeSettingsChange()
{
    Settings now{m_curve->bands(), m_curve->selectedBand(), m_curve->isPostEqActive(),
                 m_cfc ? m_cfc->precompDb() : 0.0f};
    if (now == m_set) {
        return false;
    }
    m_set = std::move(now);
    return true;
}

QString CfcView::spokenState() const
{
    if (!isRunning()) {
        return tr("CFC off");
    }
    if (!isHearing()) {
        return tr("No audio");
    }
    if (m_number < kNoHoldDb) {
        return tr("Nothing held back");
    }
    const double hz = static_cast<double>(CfcLive::pointHz(m_numberAt));
    return tr("Holds back up to %1 dB, at %2")
        .arg(static_cast<double>(m_number), 0, 'f', 1)
        .arg(hz >= 1000.0 ? tr("%1 kHz").arg(hz / 1000.0, 0, 'f', 1)
                          : tr("%1 Hz").arg(qRound(hz / 10.0) * 10));
}

// ── Drawing ─────────────────────────────────────────────────────────────

void CfcView::resizeEvent(QResizeEvent* event)
{
    StageView::resizeEvent(event);
    m_curve->setGeometry(0, kTopInset, width(), std::max(0, height() - kTopInset));
}

void CfcView::paintStill(QPainter& p, const Palette& c)
{
    const QRectF f = plot();
    drawField(p, c, f, {f.center().x(), f.center().y()});

    QFont small = font();
    small.setPixelSize(9);
    p.setFont(small);
    for (const int hz : {50, 100, 200, 500, 1000, 2000, 5000, 10000}) {
        const double x = xFor(hz);
        p.setPen(QPen(withAlpha(c.line, 0.7), 1.0));
        p.drawLine(QPointF(x, f.top()), QPointF(x, f.bottom()));
        p.setPen(c.muted);
        p.drawText(QRectF(x - 20.0, f.bottom() + 3.0, 40.0, 12.0), Qt::AlignCenter,
                   hz >= 1000 ? QStringLiteral("%1k").arg(hz / 1000) : QString::number(hz));
    }
    for (const int db : {20, 10, 0, -10, -20}) {
        const double y = yForGain(db);
        p.setPen(QPen(withAlpha(db == 0 ? c.lineHi : c.line, db == 0 ? 1.0 : 0.6),
                      db == 0 ? 1.4 : 1.0));
        p.drawLine(QPointF(f.left(), y), QPointF(f.right(), y));
        p.setPen(c.muted);
        p.drawText(QRectF(0.0, y - 7.0, f.left() - 5.0, 14.0), Qt::AlignRight | Qt::AlignVCenter,
                   db > 0 ? QStringLiteral("+%1").arg(db)
                          : db == 0 ? tr("0 dB") : QString::number(db));
    }
    drawKeys(p, c, {f.left(), 0.0, f.width(), kTopInset - 3.0},
             {{tr("Compression"), tr("Compression"), c.ink, 2.4},
              {tr("Held back"), tr("Held"), c.peak, 3.0},
              {m_set.postEq ? tr("Post-EQ") : tr("Post-EQ (off)"), tr("Post-EQ"),
               m_set.postEq ? c.bright : c.muted, 1.8},
              {tr("Your voice"), tr("Voice"), c.accent, 3.0}});

    const qreal dpr = devicePixelRatioF();
    m_front = QPixmap((QSizeF(size()) * dpr).toSize());
    m_front.setDevicePixelRatio(dpr);
    m_front.fill(Qt::transparent);
    QPainter front(&m_front);
    front.setRenderHint(QPainter::Antialiasing);
    front.setFont(font());
    paintCurves(front, c);
}

void CfcView::paintCurves(QPainter& p, const Palette& c) const
{
    using Curve = ClientCfcCurveWidget::Curve;
    const QRectF f = plot();
    const bool lit = isRunning();
    const QPointF down(0.0, kTopInset);

    // Sampled along the axis, so that the straight lines in frequency are
    // drawn as they sound.
    const auto line = [&](Curve curve) {
        QPolygonF points;
        for (double x = f.left(); x < f.right() + 2.0; x += 2.0) {
            const double at = std::min(x, f.right());
            points << QPointF(at, yForGain(m_curve->interpolate(m_curve->xToFreq(at), curve)));
        }
        return points;
    };
    const QColor after = lit && m_set.postEq ? c.bright : c.muted;
    const QColor lift = lit ? c.ink : c.muted;

    // The two points of the chosen band belong together.
    const auto count = static_cast<int>(m_set.bands.size());
    if (m_set.selected >= 0 && m_set.selected < count) {
        const double x = m_curve->pointFor(m_set.selected, Curve::Compression).x();
        p.setPen(QPen(withAlpha(lit ? c.accent : c.muted, 0.55), 1.0));
        p.drawLine(QPointF(x, f.top()), QPointF(x, f.bottom()));
    }

    p.setBrush(Qt::NoBrush);
    QPen pen(after, 1.8);
    if (!m_set.postEq) {
        pen.setDashPattern({4.0, 3.0});
    }
    p.setPen(pen);
    p.drawPolyline(line(Curve::PostEq));
    if (lit) {
        drawLight(p, line(Curve::Compression), lift, c.accent, 2.4);
    } else {
        p.setPen(QPen(lift, 2.0));
        p.drawPolyline(line(Curve::Compression));
    }

    for (int i = 0; i < count; ++i) {
        const bool selected = i == m_set.selected;
        const double radius = selected ? 5.5 : 4.2;
        p.setPen(QPen(after, selected ? 2.4 : 1.6));
        p.setBrush(c.ground);
        p.drawEllipse(m_curve->pointFor(i, Curve::PostEq) + down, radius, radius);
        const QPointF at = m_curve->pointFor(i, Curve::Compression) + down;
        if (lit) {
            drawGlow(p, at, selected ? 1.0 : 0.6);
        }
        p.setPen(QPen(lit ? c.accent : c.muted, selected ? 2.4 : 1.4));
        p.setBrush(lit ? c.hot : c.ground);
        p.drawEllipse(at, radius, radius);
    }
}

void CfcView::paintLive(QPainter& p, const Palette& c)
{
    const QRectF f = plot();
    if (isHearing()) {
        QPolygonF voice;
        QPolygonF lifted;
        QPolygonF from;
        QPolygonF to;
        for (int i = 0; i < CfcLive::kPoints; ++i) {
            const auto at = static_cast<std::size_t>(i);
            const double hz = static_cast<double>(CfcLive::pointHz(i));
            const double x = xFor(hz);
            const double lift = liftDb(hz);
            voice << QPointF(x, yForVoice(static_cast<double>(m_voice[at])));
            lifted << QPointF(x, yForVoice(static_cast<double>(m_voice[at]) + lift
                                           - static_cast<double>(m_held[at])));
            const double curve = lift - static_cast<double>(m_set.precompDb);
            from << QPointF(x, yForGain(curve));
            to << QPointF(x, yForGain(curve - static_cast<double>(m_held[at])));
        }
        QLinearGradient light(0.0, yForGain(0.0), 0.0, f.bottom());
        light.setColorAt(0.0, withAlpha(c.accent, 0.55));
        light.setColorAt(1.0, withAlpha(c.accent, 0.08));
        QPolygonF area = voice;
        area << QPointF(voice.last().x(), f.bottom()) << QPointF(voice.first().x(), f.bottom());
        p.setPen(Qt::NoPen);
        p.setBrush(light);
        p.drawPolygon(area);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(c.accent, 1.3));
        p.drawPolyline(voice);
        // What the compression makes of it, in the curve's own white.
        QPolygonF rise = lifted;
        for (qsizetype i = voice.size(); i-- > 0;) {
            rise << voice[i];
        }
        p.setPen(Qt::NoPen);
        p.setBrush(withAlpha(c.ink, 0.13));
        p.drawPolygon(rise);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(withAlpha(c.ink, 0.6), 1.0));
        p.drawPolyline(lifted);

        if (std::any_of(m_held.begin(), m_held.end(), [](float db) { return db > kNoHoldDb; })) {
            QPolygonF gold = from;
            for (qsizetype i = to.size(); i-- > 0;) {
                gold << to[i];
            }
            p.setPen(Qt::NoPen);
            p.setBrush(withAlpha(c.peak, 0.52));
            p.drawPolygon(gold);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(withAlpha(c.peak, 0.95), 1.6));
            // Its edge, only where there is gold.
            QPolygonF edge;
            for (qsizetype i = 0; i <= to.size(); ++i) {
                if (i < to.size() && m_held[static_cast<std::size_t>(i)] > kNoHoldDb) {
                    edge << to[i];
                } else if (!edge.isEmpty()) {
                    p.drawPolyline(edge);
                    edge.clear();
                }
            }
        }
    }
    p.drawPixmap(0, 0, m_front);
    if (f.height() > 100.0) {
        // A curve may run behind it.
        const double low = static_cast<double>(CfcLive::kLowHz);
        if (std::max(liftDb(low) - static_cast<double>(m_set.precompDb),
                     m_curve->interpolate(low, ClientCfcCurveWidget::Curve::PostEq)) > 8.0) {
            p.setPen(Qt::NoPen);
            p.setBrush(withAlpha(c.ground, 0.75));
            p.drawRoundedRect(QRectF(f.left() + 3.0, f.top() + 3.0, 64.0, 46.0), 5.0, 5.0);
        }
        drawNumeral(p, c, {f.left() + 8.0, f.top() + 9.0, 90.0, 38.0},
                    QString::number(static_cast<double>(m_number), 'f', 1), tr("dB"),
                    tr("held back"));
    }
}

}  // namespace AetherSDR
