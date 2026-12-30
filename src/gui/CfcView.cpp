#include "CfcView.h"

#include "core/ThemeManager.h"

#include <QFontMetricsF>
#include <QLineF>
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

constexpr float kFloorDb = -50.0f;  // the foot of the picture, under its 0
constexpr float kQuietDb = -120.0f;  // what lies under it may still be lifted into it
constexpr double kSaidHeight = 18.0;  // what the stage does, in a line on top
constexpr double kHeadHeight = 17.0;  // the curves' own key, over them
constexpr double kVoiceLowHz = 300.0;  // where the printed gain of quiet sound is taken
constexpr double kVoiceHighHz = 3000.0;
constexpr qint64 kFlowHoldMs = 300;
constexpr qint64 kNumberMs = 200;
constexpr float kNoHoldDb = 0.05f;

}  // namespace

CfcView::CfcView(QWidget* parent)
    : StageView(parent)
    , m_curve(new LightCfcCurve(this))
{
    setToolTip(tr("Cyan is your voice going in, mint is what comes out. Sound under the dashed "
                  "line is moved by the gains alone. What rises over the line is held back, in gold."));
    m_curve->setToolTip(tr("Compression: the higher this curve, the lower the dashed line above, and "
                           "the more is held back at that pitch. Pre-comp does the same at every pitch.\n"
                           "Post-EQ: turns what comes out up or down at each pitch, and Post does it "
                           "at every pitch.\n"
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

QRectF CfcView::result() const
{
    const QRectF axis = m_curve->plotRect();
    const double top = kSaidHeight + kTopInset;
    return {axis.left(), top, axis.width(), std::max(1.0, m_curve->y() - kHeadHeight - top)};
}

QRectF CfcView::curves() const
{
    return m_curve->plotRect().translated(0.0, m_curve->y());
}

double CfcView::xFor(double hz) const
{
    return m_curve->freqToX(hz);
}

double CfcView::yForGain(double db) const
{
    return m_curve->dbToY(db) + m_curve->y();
}

double CfcView::yForVoice(double db) const
{
    const QRectF f = result();
    return f.top() + f.height() * std::clamp(db / static_cast<double>(kFloorDb), 0.0, 1.0);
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

float CfcView::heldAt(std::size_t point) const
{
    const double hz = static_cast<double>(CfcLive::pointHz(static_cast<int>(point)));
    return std::clamp(m_voice[point] - static_cast<float>(limitDb(hz)), 0.0f, m_reported[point]);
}

float CfcView::heldDb(double hz) const
{
    return heldAt(pointAt(hz));
}

float CfcView::outputDb(double hz) const
{
    return voiceDb(hz) - heldDb(hz) + static_cast<float>(quietDb(hz));
}

double CfcView::limitDb(double hz) const
{
    return -static_cast<double>(m_set.precompDb)
        - m_curve->interpolate(hz, ClientCfcCurveWidget::Curve::Compression);
}

double CfcView::quietDb(double hz) const
{
    const double after = static_cast<double>(m_set.postDb)
        + (m_set.postEq ? m_curve->interpolate(hz, ClientCfcCurveWidget::Curve::PostEq) : 0.0);
    return after - limitDb(hz);
}

QString CfcView::quietText(bool* up, bool* down) const
{
    double low = 1000.0;
    double high = -1000.0;
    for (double hz = kVoiceLowHz; hz < kVoiceHighHz * 1.01; hz *= 1.05) {
        const double db = quietDb(std::min(hz, kVoiceHighHz));
        low = std::min(low, db);
        high = std::max(high, db);
    }
    const double from = std::round(low * 2.0) / 2.0;  // to half a dB
    const double to = std::round(high * 2.0) / 2.0;
    *up = from >= 0.0 && to > 0.0;
    *down = to <= 0.0 && from < 0.0;
    if (*up || *down) {  // the words say which way
        const double least = std::min(std::abs(from), std::abs(to));
        const double most = std::max(std::abs(from), std::abs(to));
        return least == most ? QString::number(most) : tr("%1 to %2").arg(least).arg(most);
    }
    const auto said = [](double db) {
        return db > 0.0 ? QStringLiteral("+%1").arg(db)
            : db < 0.0  ? QStringLiteral("\u2212%1").arg(-db)
                        : QStringLiteral("0");
    };
    if (from == to) {
        return said(from);
    }
    return tr("%1 to %2").arg(said(from), said(to));
}

// ── Readings ────────────────────────────────────────────────────────────

bool CfcView::advance(qint64 nowMs)
{
    syncSettings();  // the rule below is the settings'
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
            // Now is what the voice has over the limit.
            m_reported[i] = std::max(0.0f, -live.gainDb[i]);
            m_voice[i] = toward(std::max(m_voice[i], kFloorDb - 40.0f),
                                std::max(live.inputDb[i], kFloorDb - 40.0f), 0.7f, 0.3f);
            const float held = heldAt(i);
            if (held > m_highest) {
                m_highest = held;
                m_highestAt = static_cast<int>(i);
            }
        }
        shows = shows || m_voice[i] > kFloorDb + 0.5f;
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
    m_reported.fill(0.0f);
    m_number = m_highest = 0.0f;
}

bool CfcView::takeSettingsChange()
{
    Settings now{m_curve->bands(), m_curve->selectedBand(), m_curve->isPostEqActive(),
                 m_cfc ? m_cfc->precompDb() : 0.0f, m_cfc ? m_cfc->postGainDb() : 0.0f};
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
    bool up = false;
    bool down = false;
    const QString gain = quietText(&up, &down);
    const QString quiet = (up         ? tr("Quiet sound lifted by %1 dB.")
                               : down ? tr("Quiet sound lowered by %1 dB.")
                                      : tr("Quiet sound moved by %1 dB."))
                              .arg(gain);
    if (m_number < kNoHoldDb) {
        return quiet + QLatin1Char(' ') + tr("Nothing held back");
    }
    const double hz = static_cast<double>(CfcLive::pointHz(m_numberAt));
    return quiet + QLatin1Char(' ')
        + tr("Loud sound held back by up to %1 dB, at %2")
              .arg(static_cast<double>(m_number), 0, 'f', 1)
              .arg(hz >= 1000.0 ? tr("%1 kHz").arg(hz / 1000.0, 0, 'f', 1)
                                : tr("%1 Hz").arg(qRound(hz / 10.0) * 10));
}

// ── Drawing ─────────────────────────────────────────────────────────────

void CfcView::resizeEvent(QResizeEvent* event)
{
    StageView::resizeEvent(event);
    // The result gets the larger part; the curves stay high enough to grab.
    const int below = std::clamp(qRound(0.34 * height()), 78, 190);
    m_curve->setGeometry(0, height() - below, width(), below);
}

void CfcView::paintStill(QPainter& p, const Palette& c)
{
    const QRectF f = result();
    const QRectF g = curves();
    const bool lit = isRunning();
    drawField(p, c, f, f.center());

    QFont small = font();
    small.setPixelSize(9);
    p.setFont(small);
    p.setBrush(withAlpha(c.ground, 0.55));
    p.setPen(Qt::NoPen);
    p.drawRect(g);
    for (const int hz : {50, 100, 200, 500, 1000, 2000, 5000, 10000}) {
        const double x = xFor(hz);
        p.setPen(QPen(withAlpha(c.line, 0.7), 1.0));
        p.drawLine(QPointF(x, f.top()), QPointF(x, f.bottom()));
        p.drawLine(QPointF(x, g.top()), QPointF(x, g.bottom()));
        p.setPen(c.muted);
        p.drawText(QRectF(x - 20.0, g.bottom() + 3.0, 40.0, 12.0), Qt::AlignCenter,
                   hz >= 1000 ? QStringLiteral("%1k").arg(hz / 1000) : QString::number(hz));
    }
    const auto level = [&](double y, const QString& text, bool strong) {
        p.setPen(QPen(withAlpha(strong ? c.lineHi : c.line, strong ? 1.0 : 0.6), 1.0));
        p.drawLine(QPointF(f.left(), y), QPointF(f.right(), y));
        p.setPen(c.muted);
        p.drawText(QRectF(0.0, y - 7.0, f.left() - 5.0, 14.0), Qt::AlignRight | Qt::AlignVCenter, text);
    };
    for (const int db : {-20, -40}) {
        level(yForVoice(db), QStringLiteral("\u2212%1").arg(-db), false);
    }
    level(yForGain(20.0), QStringLiteral("+20"), false);
    level(yForGain(0.0), tr("0 dB"), true);
    level(yForGain(-20.0), QStringLiteral("\u221220"), false);

    // Blocks for the areas, lines for the lines.
    drawKeys(p, c, {f.left(), kSaidHeight, f.width(), kTopInset - 3.0},
             {{tr("Voice in"), tr("In"), withAlpha(c.accent, 0.6), 8.0},
              {tr("Voice out"), tr("Out"), c.bright, 2.4},
              {tr("Held back"), tr("Held"), c.peak, 8.0},
              {tr("Holds from here"), tr("Holds from"), c.ink, 1.4}});
    drawKeys(p, c, {g.left(), g.top() - 6.0 - 14.0, g.width(), 14.0},
             {{tr("Compression: where it holds"), tr("Compression"), c.ink, 2.4},
              {m_set.postEq ? tr("Post-EQ: what comes out") : tr("Post-EQ (off)"), tr("Post-EQ"),
               m_set.postEq ? c.bright : c.muted, 1.8}});

    // The chosen band, through both parts.
    const auto count = static_cast<int>(m_set.bands.size());
    if (m_set.selected >= 0 && m_set.selected < count) {
        const double x =
            m_curve->pointFor(m_set.selected, ClientCfcCurveWidget::Curve::Compression).x();
        p.setPen(QPen(withAlpha(lit ? c.accent : c.muted, 0.35), 1.0));
        p.drawLine(QPointF(x, f.top()), QPointF(x, f.bottom()));
        p.setPen(QPen(withAlpha(lit ? c.accent : c.muted, 0.6), 1.0));
        p.drawLine(QPointF(x, g.top()), QPointF(x, g.bottom()));
    }
    paintCurves(p, c);
}

void CfcView::paintCurves(QPainter& p, const Palette& c) const
{
    using Curve = ClientCfcCurveWidget::Curve;
    const QRectF f = curves();
    const bool lit = isRunning();
    const QPointF down(0.0, m_curve->y());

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
    p.setBrush(Qt::NoBrush);
    QPen pen(after, 1.5);
    if (!m_set.postEq) {
        pen.setDashPattern({4.0, 3.0});
    }
    p.setPen(pen);
    p.drawPolyline(line(Curve::PostEq));
    p.setPen(QPen(lift, 1.8));
    p.drawPolyline(line(Curve::Compression));

    const auto count = static_cast<int>(m_set.bands.size());
    for (int i = 0; i < count; ++i) {
        const bool selected = i == m_set.selected;
        const double radius = selected ? 5.0 : 3.8;
        p.setPen(QPen(after, selected ? 2.2 : 1.6));
        p.setBrush(c.ground);
        p.drawEllipse(m_curve->pointFor(i, Curve::PostEq) + down, radius, radius);
        p.setPen(QPen(lit ? c.accent : c.muted, selected ? 2.2 : 1.4));
        p.setBrush(lit ? c.hot : c.ground);
        p.drawEllipse(m_curve->pointFor(i, Curve::Compression) + down, radius, radius);
    }
}

void CfcView::paintLive(QPainter& p, const Palette& c)
{
    const QRectF f = result();
    const bool lit = isRunning();
    QPolygonF limit;
    for (int i = 0; i < CfcLive::kPoints; ++i) {
        const double hz = static_cast<double>(CfcLive::pointHz(i));
        limit << QPointF(xFor(hz), yForVoice(limitDb(hz)));
    }
    if (isHearing()) {
        QPolygonF in;
        QPolygonF kept;
        QPolygonF out;
        for (int i = 0; i < CfcLive::kPoints; ++i) {
            const auto at = static_cast<std::size_t>(i);
            const double hz = static_cast<double>(CfcLive::pointHz(i));
            const double x = limit[i].x();
            const double voice = static_cast<double>(m_voice[at]);
            const double held = static_cast<double>(heldAt(at));
            in << QPointF(x, yForVoice(voice));
            kept << QPointF(x, yForVoice(voice - held));
            out << QPointF(x, yForVoice(voice - held + quietDb(hz)));
        }
        const auto between = [&p](const QPolygonF& upper, const QPolygonF& lower, const QBrush& brush) {
            QPolygonF area = upper;
            for (qsizetype i = lower.size(); i-- > 0;) {
                area << lower[i];
            }
            p.setPen(Qt::NoPen);
            p.setBrush(brush);
            p.drawPolygon(area);
            p.setBrush(Qt::NoBrush);
        };
        QLinearGradient light(0.0, f.top(), 0.0, f.bottom());
        light.setColorAt(0.0, withAlpha(c.accent, 0.5));
        light.setColorAt(1.0, withAlpha(c.accent, 0.1));
                between(kept, {{kept.first().x(), f.bottom()}, {kept.last().x(), f.bottom()}}, light);
        between(in, kept, withAlpha(c.peak, 0.85));
        // Line by line: one stroke along a spectrum's many points costs several
        // times as much. Opaque, so that the joints don't show.
        const auto trace = [&p](const QPolygonF& points, const QColor& color, double width) {
            QList<QLineF> lines;
            lines.reserve(points.size());
            for (qsizetype i = 1; i < points.size(); ++i) {
                lines << QLineF(points[i - 1], points[i]);
            }
            p.setPen(QPen(color, width, Qt::SolidLine, Qt::SquareCap));
            p.drawLines(lines);
        };
        trace(kept, c.accent, 1.2);
        trace(out, c.bright, 2.0);
    }
    QPen dashes(withAlpha(lit ? c.ink : c.muted, 0.9), 1.3);
    dashes.setDashPattern({4.0, 3.0});
    p.setPen(dashes);
    limit.prepend(QPointF(f.left(), yForVoice(limitDb(20.0))));
    limit.append(QPointF(f.right(), yForVoice(limitDb(12000.0))));
    p.drawPolyline(limit);

    // The result in a line, in the colors of the picture.
    bool up = false;
    bool down = false;
    const QString quiet = tr("%1 dB").arg(quietText(&up, &down));
    const QString held = tr("%1 dB").arg(static_cast<double>(m_number), 0, 'f', 1);
    const QColor gold =
        ThemeManager::instance().color(this, QStringLiteral("color.meter.gainReductionText"));
    QFont words = font();
    words.setPixelSize(12);
    QFont numbers = words;
    numbers.setWeight(QFont::Bold);
    const QFontMetricsF wordMetrics(words);
    const QFontMetricsF numberMetrics(numbers);
    const bool brief = f.width() < 380.0;
    const auto say = [&](const QRectF& half, const QString& what, const QString& number,
                         const QColor& color) {
        const double wide = wordMetrics.horizontalAdvance(what);
        // Set for two digits, so that the words stand still beside the number.
        const double room = std::max(numberMetrics.horizontalAdvance(number),
                                     numberMetrics.horizontalAdvance(tr("%1 dB").arg(20.0, 0, 'f', 1)));
        const double x = half.center().x() - 0.5 * (wide + 6.0 + room);
        const double y = 0.5 * (half.height() + numberMetrics.capHeight()) - 1.0;
        p.setFont(words);
        p.setPen(lit ? c.ink : c.muted);
        p.drawText(QPointF(x, y), what);
        p.setFont(numbers);
        p.setPen(lit ? color : c.muted);
        p.drawText(QPointF(x + wide + 6.0, y), number);
    };
    const QRectF left(f.left(), 0.0, f.width() / 2.0, kSaidHeight);
    say(left, brief ? tr("Held back up to") : tr("Loud parts held back up to"), held,
        m_number < kNoHoldDb ? c.muted : gold);
    say(left.translated(left.width(), 0.0),
        up         ? (brief ? tr("Quiet lifted") : tr("Quiet parts lifted"))
            : down ? (brief ? tr("Quiet lowered") : tr("Quiet parts lowered"))
                   : (brief ? tr("Quiet moved") : tr("Quiet parts moved")),
        quiet, c.bright);
}

}  // namespace AetherSDR
