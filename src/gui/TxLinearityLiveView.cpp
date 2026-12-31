#include "TxLinearityLiveView.h"

#include "core/ThemeManager.h"
#include "core/txlinearity/ReferenceLimits.h"

#include <QFontMetricsF>
#include <QLinearGradient>
#include <QPainter>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <optional>

namespace AetherSDR {

using namespace stagelight;
using txlin::LiveSource;
using txlin::LiveState;

namespace {

constexpr double kTopDb = 14.0;           // over the average's strongest 100 Hz, for loud moments
constexpr double kReadingsHeight = 34.0;
constexpr double kFootHeight = 15.0;      // the frequencies
constexpr double kAxisWidth = 28.0;
constexpr double kColumn = 2.0;           // pixels a point of the spectrum takes
constexpr double kSkirtHz = 150.0;        // beside the filter, its own slope: as LiveAnalyzer
constexpr double kBusyDb = 10.0;          // over the noise: a signal on the port
constexpr std::uint64_t kSaidEvery = 8;   // snapshots, of which 30 come a second

QString minus(double db, int decimals)
{
    const QString text = QString::number(std::abs(db), 'f', decimals);
    return db < 0.0 && text.toDouble() != 0.0 ? QStringLiteral("\u2212") + text : text;
}

} // namespace

TxLinearityLiveView::TxLinearityLiveView(QWidget* parent) : StageView(parent)
{
    theme::setContainer(this, QStringLiteral("txLinearity/live"));
    setAccessibleName(tr("Transmit spectrum"));
}

bool TxLinearityLiveView::hasFigures() const
{
    return m_said.figuresValid && m_now.figuresValid;
}

// Whether the spectrum is known to be the operator's signal.
bool TxLinearityLiveView::isTrusted() const
{
    return m_now.state == LiveState::Valid || m_now.state == LiveState::Held
        || m_now.state == LiveState::Collecting || m_now.state == LiveState::NoBaseline;
}

bool TxLinearityLiveView::setSnapshot(const txlin::LiveSnapshot& snapshot)
{
    const bool turned = snapshot.state != m_now.state || snapshot.source != m_now.source
        || snapshot.keyed != m_now.keyed;
    m_now = snapshot;
    const bool renewed = turned || m_now.reason != m_said.reason
        || m_now.figuresValid != m_said.figuresValid || m_now.sequence < m_said.sequence
        || m_now.sequence - m_said.sequence >= kSaidEvery;
    if (renewed) {
        m_said = m_now;
    }
    setRunning(m_now.state != LiveState::Unavailable);
    if (turned) {
        update();   // the rest is the timer's
    }
    return renewed;
}

bool TxLinearityLiveView::advance(qint64)
{
    return m_now.keyed;
}

TxLinearityLiveView::Frame TxLinearityLiveView::wantedFrame() const
{
    Frame f = m_frame;
    f.filter = m_now.filterHighHz > m_now.filterLowHz;
    if (!f.filter) {
        return f;
    }
    f.filterLowHz = m_now.filterLowHz;
    f.filterHighHz = m_now.filterHighHz;
    // FM has a constant envelope, and keying shows as clicks.
    f.orders = m_now.mode != txlin::LiveMode::Fm && m_now.mode != txlin::LiveMode::Cw;
    const double reach = txlin::liveReachHz(f.filterLowHz, f.filterHighHz);
    if (m_now.currentDb.size() < 2) {
        f.lowHz = f.filterLowHz - reach;
        f.highHz = f.filterHighHz + reach;
        return f;
    }
    const double first = m_now.startHz;
    const double last = first + static_cast<double>(m_now.currentDb.size() - 1) * m_now.stepHz;
    f.lowHz = std::max(first, m_now.filterLowHz - reach);
    f.highHz = std::min(last, m_now.filterHighHz + reach);
    if (m_now.figuresValid) {
        // A signal wider than that is shown whole.
        if (m_now.occupiedLowHz < f.lowHz || m_now.occupiedHighHz > f.highHz) {
            f.lowHz = first;
            f.highHz = last;
        }
        // The scale ends under the noise. It moves in steps, and only when the
        // noise has left its place.
        const double under = m_now.noiseFloorDb - f.floorDb;
        if (under < 4.0 || under > 24.0) {
            f.floorDb = std::clamp(10.0 * std::floor((m_now.noiseFloorDb - 6.0) / 10.0), -110.0, -50.0);
        }
        f.others = m_now.lower.otherSignals || m_now.upper.otherSignals;
    }
    return f;
}

bool TxLinearityLiveView::takeSettingsChange()
{
    const Frame wanted = wantedFrame();
    if (wanted == m_frame) {
        return false;
    }
    m_frame = wanted;
    return true;
}

// ── Places ──────────────────────────────────────────────────────────────

QRectF TxLinearityLiveView::plot() const
{
    const double top = kReadingsHeight + kTopInset;
    return {kAxisWidth, top, std::max(1.0, width() - kAxisWidth - 4.0),
            std::max(1.0, height() - top - kFootHeight)};
}

double TxLinearityLiveView::xFor(double hz) const
{
    const QRectF f = plot();
    return f.left() + f.width() * (hz - m_frame.lowHz) / std::max(1.0, m_frame.highHz - m_frame.lowHz);
}

double TxLinearityLiveView::yFor(double db) const
{
    const QRectF f = plot();
    return f.top() + f.height() * std::clamp((kTopDb - db) / (kTopDb - m_frame.floorDb), 0.0, 1.0);
}

// ── Words ───────────────────────────────────────────────────────────────

QString TxLinearityLiveView::headline() const
{
    switch (m_now.state) {
    case LiveState::Unavailable: return tr("Nothing to measure");
    case LiveState::Idle:        return tr("Transmit to see your signal");
    case LiveState::Collecting:  return tr("Keep talking");
    case LiveState::NoSignal:
        return tr("No signal from the radio");
    case LiveState::TooLow:      return tr("Too weak to measure");
    case LiveState::Overloaded:  return tr("Too strong to measure");
    case LiveState::NoBaseline:  return tr("Pause for a second");
    case LiveState::Valid:
    case LiveState::Held:        break;
    }
    return {};
}

QString TxLinearityLiveView::spokenState() const
{
    if (!hasFigures()) {
        return headline();
    }
    const auto side = [](const txlin::SpillSide& s) {
        return !s.valid ? tr("not measured")
            : s.limitedByFloor ? tr("nothing above the noise")
                               : tr("%1 dB").arg(minus(s.shoulderDb, 0));
    };
    QString text = tr("99 % of the power in %1 Hz. Spill below your filter: %2. Above: %3")
                             .arg(qRound(m_said.occupiedHz())).arg(side(m_said.lower), side(m_said.upper));
    if (isTrusted()) {
        // What the picture paints red.
        const QRegion over = overLimits();
        const QPolygonF signal = outline(shownDb());
        if (std::ranges::any_of(signal, [&](const QPointF& at) { return over.contains(at.toPoint()); })) {
            text += tr(". Some of it is over the limit lines");
        }
    }
    return m_now.state == LiveState::Held ? tr("Last transmission. %1").arg(text) : text;
}

// ── Painting ────────────────────────────────────────────────────────────

void TxLinearityLiveView::paintStill(QPainter& p, const Palette& c)
{
    const QRectF f = plot();
    const bool lit = isRunning();
    drawField(p, c, f, QPointF(xFor(0.5 * (m_frame.filterLowHz + m_frame.filterHighHz)), f.top()));

    QFont small = font();
    small.setPixelSize(10);
    p.setFont(small);
    for (int db = 0; db > static_cast<int>(m_frame.floorDb); db -= 20) {
        const double y = yFor(db);
        p.setPen(QPen(withAlpha(c.line, 0.55), 1.0));
        p.drawLine(QPointF(f.left(), y), QPointF(f.right(), y));
        p.setPen(c.muted);
        p.drawText(QRectF(0.0, y - 7.0, kAxisWidth - 5.0, 14.0), Qt::AlignRight | Qt::AlignVCenter,
                   minus(db, 0));
    }
    const auto mark = [&](double hz, const QString& text) {
        const double x = xFor(hz);
        p.setPen(QPen(withAlpha(c.line, 0.55), 1.0));
        p.drawLine(QPointF(x, f.top()), QPointF(x, f.bottom()));
        p.setPen(c.muted);
        p.drawText(QRectF(x - 24.0, f.bottom() + 1.0, 48.0, kFootHeight - 1.0), Qt::AlignCenter, text);
    };
    const double span = m_frame.highHz - m_frame.lowHz;
    const double tick = span > 30000.0 ? 10000.0 : span > 15000.0 ? 5000.0 : 2000.0;
    for (double hz = std::ceil(m_frame.lowHz / tick) * tick; hz <= m_frame.highHz; hz += tick) {
        mark(hz, std::abs(hz) < 1.0 ? tr("0 kHz") : minus(hz / 1000.0, 0));
    }

    // The filter's two walls.
    if (m_frame.filter) {
        paintOrders(p, c);
        for (const double hz : {m_frame.filterLowHz, m_frame.filterHighHz}) {
            const double x = xFor(hz);
            drawLight(p, QPolygonF{QPointF(x, f.bottom()), QPointF(x, f.top())}, lit ? c.ink : c.muted, c.accent, 1.4,
                      lit ? 0.7 : 0.0);
        }
    }

    const QRectF row(0.0, kReadingsHeight, width(), kTopInset - 3.0);
    const Key inside{tr("Your signal"), tr("Signal"), c.bright, 8.0};
    const Key outside{tr("Spill outside your filter"), tr("Spill"), c.ink, 8.0};
    const Key peaks{tr("Peaks"), tr("Peaks"), c.muted, 1.2};
    QList<Key> keys{inside, outside, peaks};
    if (m_frame.filter && m_frame.orders) {
        keys << Key{tr("ARRL limit"), tr("Limit"), c.accent, 2.0};
    }
    if (m_frame.others) {
        keys << Key{tr("Others, left out"), tr("Others"), withAlpha(c.muted, 0.6), 8.0};
    }
    drawKeys(p, c, row, keys);
}

// How far each order of distortion can reach on either side. Where they
// overlap, speech cannot tell one from another, so these carry no level.
void TxLinearityLiveView::paintOrders(QPainter& p, const Palette& c) const
{
    const QRectF f = plot();
    const double wide = m_frame.filterHighHz - m_frame.filterLowHz;
    const double slot = xFor(wide) - xFor(0.0);
    const QFontMetricsF metrics(p.font());
    const bool whole = slot >= metrics.horizontalAdvance(tr("IMD%1").arg(7)) + 8.0;
    if (!m_frame.orders || slot < metrics.horizontalAdvance(QStringLiteral("7")) + 8.0) {
        return;
    }
    for (int i = 1; i <= 3; ++i) {
        const int order = 2 * i + 1;
        const QString text = whole ? tr("IMD%1").arg(order) : QString::number(order);
        for (const double side : {-1.0, 1.0}) {
            const double hz = side < 0.0 ? m_frame.filterLowHz - i * wide : m_frame.filterHighHz + i * wide;
            const double x = xFor(hz);
            if (x < f.left() || x > f.right()) {
                continue;
            }
            p.setPen(QPen(withAlpha(c.soft, 0.6), 1.0, Qt::DotLine));
            p.drawLine(QPointF(x, f.top() + 2.0), QPointF(x, f.bottom()));
            // On the side of the filter: it reaches from there to here.
            p.setPen(c.soft);
            p.drawText(QRectF(side < 0.0 ? x + 4.0 : x - slot, f.top() + 2.0, slot - 4.0, 12.0),
                       (side < 0.0 ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter, text);
        }
    }
}

std::vector<TxLinearityLiveView::Limit> TxLinearityLiveView::limits() const
{
    std::vector<Limit> out;
    if (!m_frame.filter || !m_frame.orders) {
        return out;
    }
    const double wide = m_frame.filterHighHz - m_frame.filterLowHz;
    for (int i = 1; i <= 3; ++i) {
        const double from = i == 1 ? std::min(kSkirtHz, wide) : (i - 1) * wide;
        const double db = txlin::csiLimitDbcPerTone(2 * i + 1);
        out.push_back({m_frame.filterLowHz - i * wide, m_frame.filterLowHz - from, db});
        out.push_back({m_frame.filterHighHz + from, m_frame.filterHighHz + i * wide, db});
    }
    return out;
}

void TxLinearityLiveView::paintLimits(QPainter& p, const Palette& c) const
{
    const QRectF f = plot();
    p.setPen(QPen(c.accent, 1.6));
    for (const Limit& limit : limits()) {
        const double left = std::max(f.left(), xFor(limit.lowHz));
        const double right = std::min(f.right(), xFor(limit.highHz));
        if (right > left) {
            p.drawLine(QPointF(left, yFor(limit.db)), QPointF(right, yFor(limit.db)));
        }
    }
}

const std::vector<float>& TxLinearityLiveView::shownDb() const
{
    const bool calm = m_now.state == LiveState::Held || isMotionReduced();
    return calm && !m_now.averageDb.empty() ? m_now.averageDb : m_now.currentDb;
}

QRegion TxLinearityLiveView::overLimits() const
{
    const QRectF f = plot();
    QRegion out;
    // The line from the last column clear of the filter climbs its slope.
    const double wallLow = xFor(m_frame.filterLowHz - kSkirtHz) - 1.5 * kColumn;
    const double wallHigh = xFor(m_frame.filterHighHz + kSkirtHz) + 1.5 * kColumn;
    const auto add = [&](double lowHz, double highHz, double db) {
        const bool below = highHz < m_frame.filterLowHz;
        const int left = qCeil(std::max(below ? f.left() : wallHigh, xFor(lowHz)));
        const int right = qFloor(std::min(below ? wallLow : f.right(), xFor(highHz)));
        const int top = qRound(f.top());
        const int foot = qRound(yFor(db));
        if (right > left && foot > top) {
            out += QRect(left, top, right - left, foot - top);
        }
    };
    for (const Limit& limit : limits()) {
        add(limit.lowHz, limit.highHz, limit.db);
    }
    if (m_frame.others && hasFigures()) {
        const double half = 0.5 * m_now.stepHz + 50.0;
        for (std::size_t i = 0; i < m_now.baselineDb.size(); ++i) {
            if (m_now.baselineDb[i] > m_now.noiseFloorDb + kBusyDb) {
                const double hz = m_now.startHz + static_cast<double>(i) * m_now.stepHz;
                const int left = qFloor(xFor(hz - half));
                out -= QRect(left, 0, qCeil(xFor(hz + half)) - left + 1, height());
            }
        }
    }
    return out;
}

QPolygonF TxLinearityLiveView::outline(const std::vector<float>& db) const
{
    QPolygonF line;
    if (db.size() < 2 || m_now.stepHz <= 0.0) {
        return line;
    }
    // The strongest of the points that share a column, in its middle: a narrow
    // one is never skipped.
    double column = -1.0;
    float best = 0.0f;
    const QRectF f = plot();
    for (std::size_t i = 0; i < db.size(); ++i) {
        const double hz = m_now.startHz + static_cast<double>(i) * m_now.stepHz;
        if (hz < m_frame.lowHz || hz > m_frame.highHz) {
            continue;
        }
        const double at = std::floor((xFor(hz) - f.left()) / kColumn);
        if (at != column) {
            if (column >= 0.0) {
                line << QPointF(f.left() + (column + 0.5) * kColumn, yFor(static_cast<double>(best)));
            }
            column = at;
            best = db[i];
        } else {
            best = std::max(best, db[i]);
        }
    }
    if (column >= 0.0) {
        line << QPointF(f.right(), yFor(static_cast<double>(best)));
    }
    return line;
}

void TxLinearityLiveView::paintLive(QPainter& p, const Palette& c)
{
    const QRectF f = plot();
    const bool held = m_now.state == LiveState::Held;
    const bool shows = !m_now.currentDb.empty() && m_frame.filter
        && (m_now.keyed || held) && m_now.state != LiveState::NoSignal;
    if (shows) {
        const auto fill = [&](const QPolygonF& line, const QBrush& brush) {
            if (line.size() < 2) {
                return;
            }
            QPolygonF area = line;
            area << QPointF(line.last().x(), f.bottom()) << QPointF(line.first().x(), f.bottom());
            p.setPen(Qt::NoPen);
            p.setBrush(brush);
            p.drawPolygon(area);
            p.setBrush(Qt::NoBrush);
        };
        // The average stands still enough for reduced motion and for a signal
        // that is over; otherwise the signal as it is now.
        const QPolygonF signal = outline(shownDb());
        const QPolygonF peaks = outline(m_now.heldDb);
        const double low = std::clamp(xFor(m_frame.filterLowHz), f.left(), f.right());
        const double high = std::clamp(xFor(m_frame.filterHighHz), f.left(), f.right());
        const bool trusted = isTrusted();
        const double strength = held ? 0.55 : 1.0;
        const auto part = [&](const QRectF& clip, const QColor& color, double foot) {
            if (clip.width() < 1.0) {
                return;
            }
            p.save();
            p.setClipRect(clip);
            QLinearGradient light(f.topLeft(), f.bottomLeft());
            light.setColorAt(0.0, withAlpha(color, 0.75 * strength));
            light.setColorAt(1.0, withAlpha(color, foot * strength));
            // Each zone from its own points, one more on each side.
            const auto within = [&](const QPolygonF& line) {
                const auto left = [](const QPointF& at, double x) { return at.x() < x; };
                auto from = std::lower_bound(line.begin(), line.end(), clip.left(), left);
                auto to = std::lower_bound(from, line.end(), clip.right(), left);
                from -= from == line.begin() ? 0 : 1;
                to += to == line.end() ? 0 : 1;
                return QPolygonF(QList<QPointF>(from, to));
            };
            const QPolygonF here = within(signal);
            fill(here, light);
            drawTrace(p, within(peaks), mixed(c.ground, trusted ? color : c.muted, 0.6), 1.0);
            drawTrace(p, here, withAlpha(color, held ? 0.75 : 1.0), 1.6);
            p.restore();
        };
        const QColor inside = trusted ? c.bright : c.muted;
        const QColor outside = trusted ? c.ink : c.muted;
        part({f.left(), f.top(), low - f.left(), f.height()}, outside, 0.30);
        part({high, f.top(), f.right() - high, f.height()}, outside, 0.30);
        part({low, f.top(), high - low, f.height()}, inside, 0.10);
        paintLimits(p, c);
        if (const QRegion over = trusted ? overLimits() : QRegion(); !over.isEmpty()) {
            p.save();
            p.setClipRegion(over);
            drawTrace(p, signal, withAlpha(c.danger, held ? 0.75 : 1.0), 2.2);
            p.restore();
        }

        // What was on the port before, where it is more than noise.
        if (m_frame.others && hasFigures()) {
            QPolygonF others = outline(m_now.baselineDb);
            const double quiet = yFor(m_now.noiseFloorDb + kBusyDb);
            for (QPointF& at : others) {
                if (at.y() > quiet) {
                    at.setY(f.bottom());
                }
            }
            fill(others, mixed(c.ground, c.muted, 0.6));
        }
    } else {
        paintLimits(p, c);
    }

    if (hasFigures()) {
        // Weaker than this cannot be seen.
        const double y = yFor(m_now.noiseFloorDb);
        p.fillRect(QRectF(QPointF(f.left(), y), f.bottomRight()), withAlpha(c.ground, 0.72));
        p.setPen(QPen(c.soft, 1.0, Qt::DashLine));
        p.drawLine(QPointF(f.left(), y), QPointF(f.right(), y));
        QFont small = font();
        small.setPixelSize(10);
        p.setFont(small);
        p.setPen(c.soft);
        if (f.bottom() - y >= 11.0) {
            p.drawText(QRectF(f.left() + 6.0, y, f.width() - 12.0, 12.0), Qt::AlignRight | Qt::AlignVCenter,
                       tr("Noise"));
        }

        // The width that holds 99 %, and the strongest spill on each side:
        // where the numbers on top were read.
        const double left = std::max(f.left(), xFor(m_said.occupiedLowHz));
        const double right = std::min(f.right(), xFor(m_said.occupiedHighHz));
        const double at = yFor(3.0);
        p.setPen(QPen(c.bright, 1.4));
        p.drawLine(QPointF(left, at), QPointF(right, at));
        p.drawLine(QPointF(left, at - 4.0), QPointF(left, at + 4.0));
        p.drawLine(QPointF(right, at - 4.0), QPointF(right, at + 4.0));
        for (const txlin::SpillSide& side : {m_said.lower, m_said.upper}) {
            if (side.valid && !side.limitedByFloor) {
                const QPointF spot(xFor(side.shoulderHz), yFor(side.shoulderDb));
                p.setPen(QPen(c.ink, 1.4));
                p.setBrush(c.ground);
                p.drawEllipse(spot, 3.4, 3.4);
                p.setBrush(Qt::NoBrush);
            }
        }
    }
    paintReadings(p, c);
    paintHeadline(p, c);
}

// Below, width, above: over the parts of the picture they were read from.
void TxLinearityLiveView::paintReadings(QPainter& p, const Palette& c) const
{
    const bool figures = hasFigures();
    const double third = (width() - 8.0) / 3.0;
    QFont big = font();
    big.setPixelSize(third < 110.0 ? 16 : 19);
    big.setWeight(QFont::DemiBold);
    QFont small = font();
    small.setPixelSize(10);
    const QFontMetricsF bigMetrics(big);
    const QFontMetricsF smallMetrics(small);
    const auto reading = [&](int column, const QString& number, const QString& unit, const QString& caption,
                             const QColor& color) {
        const QRectF box(4.0 + column * third, 0.0, third, kReadingsHeight);
        const double base = 2.0 + bigMetrics.capHeight();
        const double wide = bigMetrics.horizontalAdvance(number)
            + (unit.isEmpty() ? 0.0 : 4.0 + smallMetrics.horizontalAdvance(unit));
        const double x = box.center().x() - 0.5 * wide;
        p.setFont(big);
        p.setPen(figures ? color : c.muted);
        p.drawText(QPointF(x, base), number);
        p.setFont(small);
        p.setPen(isRunning() ? c.soft : c.muted);
        p.drawText(QPointF(x + bigMetrics.horizontalAdvance(number) + 4.0, base), unit);
        p.drawText(QRectF(box.left(), base + 3.0, third, 13.0), Qt::AlignCenter, caption);
    };
    const bool brief = third < 140.0;
    const auto spill = [&](int column, const txlin::SpillSide& side, const QString& caption) {
        const bool known = figures && side.valid;
        const QString number = !known ? QStringLiteral("--")
            : side.limitedByFloor ? QStringLiteral("< ") + minus(side.shoulderDb, 0)
                                  : minus(side.shoulderDb, 0);
        reading(column, number, known ? tr("dB") : QString(), caption, c.ink);
    };
    spill(0, m_said.lower, brief ? tr("Spill below") : tr("Spill below your filter"));
    reading(1, figures ? QString::number(m_said.occupiedHz() / 1000.0, 'f', 1) : QStringLiteral("--"),
            figures ? tr("kHz") : QString(),
            brief ? tr("99 % of power") : tr("Holds 99 % of your power"), c.bright);
    spill(2, m_said.upper, brief ? tr("Spill above") : tr("Spill above your filter"));
}

void TxLinearityLiveView::paintHeadline(QPainter& p, const Palette& c) const
{
    const QString text = headline();
    if (text.isEmpty()) {
        return;
    }
    const QRectF f = plot();
    QFont words = font();
    words.setPixelSize(f.width() < 300.0 ? 13 : 16);
    words.setWeight(QFont::DemiBold);
    const QFontMetricsF metrics(words);
    const bool collecting = m_now.state == LiveState::Collecting && m_now.neededSeconds > 0.0;
    const double wide = metrics.horizontalAdvance(text) + 28.0;
    const QRectF plate(f.center().x() - 0.5 * wide, f.center().y() - 15.0, wide, collecting ? 36.0 : 30.0);
    p.setPen(QPen(c.line, 1.0));
    p.setBrush(withAlpha(c.ground, 0.90));
    p.drawRoundedRect(plate, 8.0, 8.0);
    p.setBrush(Qt::NoBrush);
    p.setFont(words);
    p.setPen(isRunning() ? c.ink : c.soft);
    p.drawText(QRectF(plate.left(), plate.top(), plate.width(), 30.0), Qt::AlignCenter, text);
    if (collecting) {
        // How much of the speech it needs has been heard.
        const QRectF bar(plate.left() + 14.0, plate.bottom() - 9.0, plate.width() - 28.0, 3.0);
        p.fillRect(bar, c.line);
        p.fillRect(QRectF(bar.topLeft(), QSizeF(bar.width()
                       * std::clamp(m_now.speechSeconds / m_now.neededSeconds, 0.0, 1.0), bar.height())), c.bright);
    }
}

} // namespace AetherSDR
