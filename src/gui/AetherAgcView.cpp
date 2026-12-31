#include "AetherAgcView.h"

#include "MeterSmoother.h"
#include "core/AudioEngine.h"

#include <QLinearGradient>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

using namespace stagelight;

namespace {
constexpr qint64 kFlowHoldMs = 400;
constexpr double kBottomInset = 18.0;
}  // namespace

AetherAgcView::AetherAgcView(AudioEngine* audio, QWidget* parent)
    : StageView(parent)
    , m_audio(audio)
{
    setObjectName(QStringLiteral("aetherAgcLevelPicture"));
    setAccessibleName(tr("What AetherAGC does to the level"));
    setToolTip(tr("The last 12 seconds: the level from the radio, and what AetherAGC made of it. "
                  "Above the threshold everything comes out about equally loud; below it, "
                  "everything gets the same, largest gain."));
}

void AetherAgcView::settle()
{
    m_columns.fill({});
    m_newest = kColumns - 1;
    m_shownDb = 0.0f;
}

bool AetherAgcView::advance(qint64 nowMs)
{
    AetherAgcLive live;
    if (!m_audio || !m_audio->readAetherAgc(live) || live.columns == m_seen) {
        return isHearing() && nowMs - m_flowMs <= kFlowHoldMs;
    }
    const std::uint32_t fresh = std::min<std::uint32_t>(live.columns - m_seen,
                                                        AetherAgcLive::kKept);
    if (!isHearing() && live.columns - m_seen > AetherAgcLive::kKept) {
        settle();  // after a pause: not yesterday's columns beside today's
    }
    m_flowMs = nowMs;
    AetherAgcLive::Column last;
    for (std::uint32_t i = live.columns - fresh; i != live.columns; ++i) {
        last = live.ring[i % AetherAgcLive::kKept];
        m_newest = (m_newest + 1) % kColumns;
        m_columns[static_cast<std::size_t>(m_newest)] = {
            std::max(last.inDb, kMinDb), std::max(last.outDb, kMinDb),
            std::max(last.thresholdDb, kMinDb), true};
    }
    m_seen = live.columns;
    if (nowMs - m_shownMs >= kMeterReadoutUpdateMs) {
        m_shownDb = last.gainDb;
        m_shownMs = nowMs;
    }
    return true;
}

QString AetherAgcView::spokenState() const
{
    if (!isRunning()) {
        return tr("AetherAGC off");
    }
    return isHearing() ? tr("Gain %1 dB").arg(qRound(m_shownDb)) : tr("No audio");
}

QRectF AetherAgcView::field() const
{
    return {0.0, kTopInset, static_cast<double>(width()),
            std::max(0.0, height() - kTopInset - kBottomInset)};
}

double AetherAgcView::yOf(float db) const
{
    const QRectF r = field();
    return r.top() + std::clamp(static_cast<double>(db / kMinDb), 0.0, 1.0) * r.height();
}

void AetherAgcView::paintStill(QPainter& p, const Palette& c)
{
    const QRectF r = field();
    if (r.height() < 4.0) {
        return;
    }
    drawField(p, c, r, {r.right(), r.bottom()});
    QFont small = font();
    small.setPixelSize(9);
    p.setFont(small);
    for (const int db : {-20, -40, -60, -80, -100}) {
        p.setPen(QPen(withAlpha(c.line, 0.8), 1.0));
        p.drawLine(QPointF(r.left(), yOf(db)), QPointF(r.right(), yOf(db)));
        p.setPen(c.muted);
        p.drawText(QRectF(r.right() - 32.0, yOf(db) + 1.0, 28.0, 11.0),
                   Qt::AlignRight | Qt::AlignVCenter, QChar(0x2212) + QString::number(-db));
    }
    small.setPixelSize(10);
    p.setFont(small);
    const QRectF under(r.left(), r.bottom() + 3.0, r.width(), 14.0);
    p.drawText(under, Qt::AlignLeft | Qt::AlignVCenter, tr("12 s ago"));
    p.drawText(under, Qt::AlignRight | Qt::AlignVCenter, tr("Now"));
    drawKeys(p, c, {r.left(), 0.0, r.width(), kTopInset - 3.0},
             {{tr("From the radio"), tr("In"), c.accent, 1.4},
              {tr("After AetherAGC"), tr("Out"), c.bright, 2.4},
              {tr("Threshold"), tr("Thr"), c.peak, 1.4}});
}

void AetherAgcView::paintLive(QPainter& p, const Palette& c)
{
    const QRectF r = field();
    if (r.height() < 4.0) {
        return;
    }
    const bool lit = isRunning();
    if (!lit || !isHearing()) {
        QFont small = font();
        small.setPixelSize(10);
        p.setFont(small);
        p.setPen(c.soft);
        p.drawText(r, Qt::AlignCenter, lit ? tr("Waiting for audio\u2026") : tr("AetherAGC is off"));
        return;
    }
    QPolygonF in;
    QPolygonF out;
    QPolygonF threshold;
    const double step = r.width() / (kColumns - 1);
    for (int i = 0; i < kColumns; ++i) {
        const Column& column = m_columns[static_cast<std::size_t>((m_newest + 1 + i) % kColumns)];
        if (column.heard) {
            const double x = r.left() + i * step;
            in << QPointF(x, yOf(column.in));
            out << QPointF(x, yOf(column.out));
            threshold << QPointF(x, yOf(column.threshold));
        }
    }
    p.save();
    p.setClipRect(r);
    const auto body = [&](QPolygonF line, const QColor& high, const QColor& low) {
        line << QPointF(line.last().x(), r.bottom()) << QPointF(line.first().x(), r.bottom());
        QLinearGradient fill(0.0, r.top(), 0.0, r.bottom());
        fill.setColorAt(0.0, high);
        fill.setColorAt(1.0, low);
        p.setPen(Qt::NoPen);
        p.setBrush(fill);
        p.drawPolygon(line);
    };
    if (in.size() > 1) {
        body(out, withAlpha(c.bright, 0.30), withAlpha(c.bright, 0.04));
        body(in, withAlpha(c.accent, 0.60), withAlpha(c.accent, 0.25));
        drawTrace(p, in, c.accent, 1.2);
        drawTrace(p, out, c.bright, 1.8);
        p.setPen(QPen(c.peak, 1.4));
        p.drawPolyline(threshold);
    }
    p.restore();
    if (r.height() >= 90.0) {
        const int gain = qRound(m_shownDb);
        drawNumeral(p, c, QRectF(r.left() + 10.0, r.top() + 10.0, 110.0, 40.0),
                    (gain < 0 ? QString(QChar(0x2212)) : QStringLiteral("+"))
                        + QString::number(std::abs(gain)), tr("dB"), tr("gain"));
    }
}

}  // namespace AetherSDR
