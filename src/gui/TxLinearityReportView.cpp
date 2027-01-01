#include "TxLinearityReportView.h"

#include "core/ThemeManager.h"

#include <QFontMetricsF>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

using namespace stagelight;

namespace {

constexpr double kMargin = 6.0;
constexpr double kGap = 14.0;
constexpr double kTop = 12.0;   // of the voice's scale, dB

// Printed with a true minus.
QString typeset(QString text)
{
    for (qsizetype i = 0; i + 1 < text.size(); ++i) {
        if (text[i] == QLatin1Char('-') && text[i + 1].isDigit() && (i == 0 || !text[i - 1].isLetterOrNumber())) {
            text[i] = QChar(0x2212);
        }
    }
    return text;
}

void panel(QPainter& p, const Palette& c, const QRectF& box, const QColor& edge = {})
{
    QLinearGradient fill(box.topLeft(), box.bottomLeft());
    fill.setColorAt(0.0, mixed(c.ground, c.ink, 0.075));
    fill.setColorAt(1.0, mixed(c.ground, c.ink, 0.025));
    p.setPen(QPen(edge.isValid() ? edge : c.line, 1.0));
    p.setBrush(fill);
    p.drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), 9.0, 9.0);
    p.setBrush(Qt::NoBrush);
}

// A dark field with light in it, as on the stage pages.
void field(QPainter& p, const Palette& c, const QRectF& box, double bloomX)
{
    p.save();
    QPainterPath shape;
    shape.addRoundedRect(box, 6.0, 6.0);
    p.setClipPath(shape);
    p.fillRect(box, mixed(c.ground, c.ink, 0.02));
    QRadialGradient bloom(QPointF(bloomX, box.top()), 0.75 * box.width());
    bloom.setColorAt(0.0, withAlpha(c.accent, 0.16));
    bloom.setColorAt(1.0, withAlpha(c.accent, 0.0));
    p.fillRect(box, bloom);
    p.restore();
    drawGlassLip(p, c, box, 6.0);
}

} // namespace

TxLinearityReportView::TxLinearityReportView(QWidget* parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("txLinearityReportView"));
    setAccessibleName(tr("TX Linearity report"));
    QSizePolicy policy(QSizePolicy::Expanding, QSizePolicy::MinimumExpanding);
    policy.setHeightForWidth(true);
    setSizePolicy(policy);
}

void TxLinearityReportView::setReport(const TxLinearityReport& report)
{
    const int before = heightForWidth(width());
    m_report = report;
    setAccessibleDescription(m_report.text());
    if (heightForWidth(width()) != before || minimumHeight() == 0) {
        setMinimumHeight(heightForWidth(width()));
    }
    update();
}

void TxLinearityReportView::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    setMinimumHeight(heightForWidth(width()));
}

int TxLinearityReportView::heightForWidth(int width) const
{
    return int(std::ceil(layOut(nullptr, {}, width)));
}

QSize TxLinearityReportView::sizeHint() const { return {720, heightForWidth(720)}; }
QSize TxLinearityReportView::minimumSizeHint() const { return {400, 200}; }

QFont TxLinearityReportView::sized(int pixels, bool strong) const
{
    QFont f = font();
    f.setPixelSize(pixels);
    f.setWeight(strong ? QFont::DemiBold : QFont::Normal);
    return f;
}

QColor TxLinearityReportView::colorOf(const Palette& c, qsizetype side) const
{
    return side == 0 ? c.accent : c.peak;
}

void TxLinearityReportView::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    (void)layOut(&p, paletteFor(this), width());
}

double TxLinearityReportView::layOut(QPainter* p, const Palette& c, double width) const
{
    QRectF area(kMargin, 4.0, std::max(200.0, width - 2.0 * kMargin), 0.0);
    for (const auto part : {&TxLinearityReportView::paintCards, &TxLinearityReportView::paintTiles,
                            &TxLinearityReportView::paintSpectra, &TxLinearityReportView::paintProducts,
                            &TxLinearityReportView::paintTable, &TxLinearityReportView::paintNotes}) {
        const double end = (this->*part)(p, c, area);
        if (end > area.top()) {
            area.moveTop(end + kGap);
        }
    }
    return area.top();
}

double TxLinearityReportView::paintTitle(QPainter* p, const Palette& c, const QRectF& area, const QString& text) const
{
    if (p) {
        p->setFont(sized(13, true));
        p->setPen(c.ink);
        p->drawText(QRectF(area.left(), area.top(), area.width(), 18.0), Qt::AlignLeft | Qt::AlignVCenter, text);
    }
    return area.top() + 24.0;
}

// ── Who is compared ─────────────────────────────────────────────────────

double TxLinearityReportView::paintCards(QPainter* p, const Palette& c, const QRectF& area) const
{
    constexpr double kHeight = 92.0;
    const auto count = double(m_report.sides.size());
    if (!p || count == 0.0) {
        return area.top() + (count > 0.0 ? kHeight : 0.0);
    }
    const double wide = (area.width() - (count - 1.0) * 12.0) / count;
    for (qsizetype i = 0; i < m_report.sides.size(); ++i) {
        const TxLinearityReport::Side& s = m_report.sides[i];
        const QRectF box(area.left() + double(i) * (wide + 12.0), area.top(), wide, kHeight);
        const bool there = s.run.has_value();
        const QColor color = there || s.recording ? colorOf(c, i) : c.muted;
        panel(*p, c, box, withAlpha(color, there ? 0.65 : 0.35));
        double left = box.left() + 14.0;
        if (!s.badge.isEmpty()) {
            const QPointF at(box.left() + 34.0, box.top() + 34.0);
            QRadialGradient glow(at, 34.0);
            glow.setColorAt(0.0, withAlpha(color, there ? 0.40 : 0.12));
            glow.setColorAt(1.0, withAlpha(color, 0.0));
            p->setPen(Qt::NoPen);
            p->setBrush(glow);
            p->drawEllipse(at, 34.0, 34.0);
            p->setPen(QPen(color, 2.0));
            p->setBrush(there ? mixed(c.ground, color, 0.22) : c.ground);
            p->drawEllipse(at, 19.0, 19.0);
            p->setBrush(Qt::NoBrush);
            p->setFont(sized(20, true));
            p->setPen(there ? c.ink : c.muted);
            p->drawText(QRectF(at.x() - 19.0, at.y() - 19.0, 38.0, 38.0), Qt::AlignCenter, s.badge);
            left = box.left() + 66.0;
        }
        const auto line = [&](double y, const QFont& f, const QColor& ink, const QString& text) {
            p->setFont(f);
            p->setPen(ink);
            const double room = box.right() - 10.0 - left;
            p->drawText(QRectF(left, box.top() + y, room, 16.0), Qt::AlignLeft | Qt::AlignVCenter,
                        QFontMetricsF(f).elidedText(text, Qt::ElideRight, room));
        };
        line(8.0, sized(14, true), there ? c.ink : c.soft, s.name);
        line(25.0, sized(11), s.recording ? c.danger : c.soft, s.when);
        line(41.0, sized(11), c.soft, s.path);
        line(56.0, sized(11), c.soft, s.settings);
        line(71.0, sized(11), there ? c.ink : c.muted, s.chain);
    }
    return area.top() + kHeight;
}

// ── The answer in a few numbers ─────────────────────────────────────────

double TxLinearityReportView::paintTiles(QPainter* p, const Palette& c, const QRectF& area) const
{
    const qsizetype count = std::min<qsizetype>(4, m_report.tiles.size());
    if (count == 0) {
        return area.top();
    }
    double y = area.top();
    if (m_report.compares()) {
        y = paintTitle(p, c, area, tr("From A to B"));
    }
    const double kHeight = m_report.compares() || !m_report.tiles.first().detail.isEmpty() ? 76.0 : 62.0;
    if (p) {
        const double wide = (area.width() - double(count - 1) * 10.0) / double(count);
        for (qsizetype i = 0; i < count; ++i) {
            const TxLinearityReport::Tile& t = m_report.tiles[i];
            const QRectF box(area.left() + double(i) * (wide + 10.0), y, wide, kHeight);
            panel(*p, c, box);
            // A line of light along the top.
            QLinearGradient light(box.topLeft(), box.topRight());
            light.setColorAt(0.0, withAlpha(c.bright, 0.0));
            light.setColorAt(0.5, withAlpha(c.bright, 0.9));
            light.setColorAt(1.0, withAlpha(c.bright, 0.0));
            p->fillRect(QRectF(box.left() + 10.0, box.top(), box.width() - 20.0, 1.6), light);
            QFont big = sized(wide < 130.0 ? 20 : 25, true);
            const QFont small = sized(11);
            const QString value = typeset(t.value);
            const double number = QFontMetricsF(big).horizontalAdvance(value);
            const double unit = QFontMetricsF(small).horizontalAdvance(t.unit) + 4.0;
            const double x = box.center().x() - 0.5 * (number + unit);
            p->setFont(big);
            p->setPen(c.bright);
            p->drawText(QPointF(x, box.top() + 31.0), value);
            p->setFont(small);
            p->setPen(c.soft);
            p->drawText(QPointF(x + number + 4.0, box.top() + 31.0), t.unit);
            p->setPen(c.ink);
            p->drawText(QRectF(box.left(), box.top() + 38.0, box.width(), 15.0), Qt::AlignCenter, t.caption);
            p->setFont(sized(10));
            p->setPen(c.soft);
            p->drawText(QRectF(box.left() + 3.0, box.top() + 54.0, box.width() - 6.0, 14.0), Qt::AlignCenter,
                        QFontMetricsF(p->font()).elidedText(typeset(t.detail), Qt::ElideRight, box.width() - 6.0));
        }
    }
    return y + kHeight;
}

void TxLinearityReportView::paintKeys(QPainter& p, const Palette& c, const QRectF& area) const
{
    if (!m_report.compares()) {
        return;
    }
    p.setFont(sized(11));
    double x = area.right();
    for (qsizetype i = m_report.sides.size() - 1; i >= 0; --i) {
        const QString& name = m_report.sides[i].name;
        x -= p.fontMetrics().horizontalAdvance(name);
        p.setPen(c.soft);
        p.drawText(QRectF(x, area.top(), 100.0, 18.0), Qt::AlignLeft | Qt::AlignVCenter, name);
        x -= 15.0;
        p.fillRect(QRectF(x, area.top() + 5.0, 9.0, 9.0), colorOf(c, i));
        x -= 14.0;
    }
}

// ── Both voices over each other ─────────────────────────────────────────

double TxLinearityReportView::paintSpectra(QPainter* p, const Palette& c, const QRectF& area) const
{
    struct Trace {
        const Run* run;
        qsizetype side;
        std::vector<float> db;
    };
    std::vector<Trace> traces;
    for (qsizetype i = 0; i < m_report.sides.size(); ++i) {
        const auto& run = m_report.sides[i].run;
        if (run && run->hasVoice() && run->stepHz > 0.0) {
            traces.push_back({&*run, i, p ? run->spectrumDb() : std::vector<float>{}});
        }
    }
    if (traces.empty()) {
        return area.top();
    }
    constexpr double kHeight = 220.0;
    const double y = paintTitle(p, c, area, tr("Voice spectrum"));
    if (!p) {
        return y + kHeight;
    }
    paintKeys(*p, c, area);
    double low = 0.0;
    double high = 0.0;
    double floor = 0.0;
    for (const Trace& t : traces) {
        const double reach = txlin::liveReachHz(t.run->filterLowHz, t.run->filterHighHz);
        const double last = t.run->startHz + double(t.db.size()) * t.run->stepHz;
        low = std::min(low, std::max(t.run->startHz, t.run->filterLowHz - reach));
        high = std::max(high, std::min(last, t.run->filterHighHz + reach));
        floor = std::min(floor, t.run->noiseFloorDb.mean());
    }
    floor = std::clamp(10.0 * std::floor((floor - 4.0) / 10.0), -110.0, -40.0);
    const QRectF box(area.left() + 30.0, y, area.width() - 30.0, kHeight - 18.0);
    const auto xFor = [&](double hz) { return box.left() + box.width() * (hz - low) / std::max(1.0, high - low); };
    const auto yFor = [&](double db) {
        return box.top() + box.height() * std::clamp((kTop - db) / (kTop - floor), 0.0, 1.0);
    };
    field(*p, c, box, xFor(0.5 * (traces[0].run->filterLowHz + traces[0].run->filterHighHz)));
    p->setFont(sized(10));
    for (int db = 0; db > int(floor); db -= 20) {
        p->setPen(QPen(withAlpha(c.line, 0.55), 1.0));
        p->drawLine(QPointF(box.left(), yFor(db)), QPointF(box.right(), yFor(db)));
        p->setPen(c.muted);
        p->drawText(QRectF(area.left(), yFor(db) - 7.0, 25.0, 14.0), Qt::AlignRight | Qt::AlignVCenter,
                    typeset(QString::number(db)));
    }
    const double tick = high - low > 30000.0 ? 10000.0 : high - low > 15000.0 ? 5000.0 : 2000.0;
    for (double hz = std::ceil(low / tick) * tick; hz <= high; hz += tick) {
        p->setPen(QPen(withAlpha(c.line, 0.55), 1.0));
        p->drawLine(QPointF(xFor(hz), box.top()), QPointF(xFor(hz), box.bottom()));
        p->setPen(c.muted);
        p->drawText(QRectF(xFor(hz) - 30.0, box.bottom() + 2.0, 60.0, 14.0), Qt::AlignCenter,
                    std::abs(hz) < 1.0 ? tr("0 kHz") : typeset(QString::number(hz / 1000.0)));
    }
    p->save();
    p->setClipRect(box);
    for (const double hz : {traces[0].run->filterLowHz, traces[0].run->filterHighHz}) {
        p->setPen(QPen(withAlpha(c.ink, 0.75), 1.2));
        p->drawLine(QPointF(xFor(hz), box.top()), QPointF(xFor(hz), box.bottom()));
    }
    for (const Trace& t : traces) {
        QPolygonF line;
        // The strongest of the points that share a pixel.
        double column = -1.0;
        float best = 0.0f;
        for (std::size_t i = 0; i < t.db.size(); ++i) {
            const double x = std::floor(xFor(t.run->startHz + double(i) * t.run->stepHz));
            if (x < box.left() || x > box.right()) {
                continue;
            }
            if (x != column) {
                if (column >= 0.0) {
                    line << QPointF(column, yFor(double(best)));
                }
                column = x;
                best = t.db[i];
            } else {
                best = std::max(best, t.db[i]);
            }
        }
        if (line.size() < 2) {
            continue;
        }
        const QColor color = colorOf(c, t.side);
        QPolygonF under = line;
        under << QPointF(line.last().x(), box.bottom()) << QPointF(line.first().x(), box.bottom());
        QLinearGradient light(box.topLeft(), box.bottomLeft());
        light.setColorAt(0.0, withAlpha(color, 0.42));
        light.setColorAt(1.0, withAlpha(color, 0.04));
        p->setPen(Qt::NoPen);
        p->setBrush(light);
        p->drawPolygon(under);
        p->setBrush(Qt::NoBrush);
        drawTrace(*p, line, color, 1.6);
    }
    p->restore();
    return y + kHeight;
}

// ── The two-tone products against their limits ──────────────────────────

double TxLinearityReportView::paintProducts(QPainter* p, const Palette& c, const QRectF& area) const
{
    const bool any = std::any_of(m_report.sides.begin(), m_report.sides.end(),
                                 [](const TxLinearityReport::Side& s) { return s.run && s.run->hasTones(); });
    if (!any) {
        return area.top();
    }
    constexpr double kHeight = 190.0;
    constexpr double kFloor = -100.0;
    const double y = paintTitle(p, c, area, tr("Two-tone distortion"));
    if (!p) {
        return y + kHeight;
    }
    paintKeys(*p, c, area);
    const QRectF box(area.left() + 30.0, y, area.width() - 30.0, kHeight - 20.0);
    const auto yFor = [&](double db) { return box.top() + box.height() * std::clamp(db / kFloor, 0.0, 1.0); };
    field(*p, c, box, box.center().x());
    p->setFont(sized(10));
    for (int db = -20; db > int(kFloor); db -= 20) {
        p->setPen(QPen(withAlpha(c.line, 0.55), 1.0));
        p->drawLine(QPointF(box.left(), yFor(db)), QPointF(box.right(), yFor(db)));
        p->setPen(c.muted);
        p->drawText(QRectF(area.left(), yFor(db) - 7.0, 25.0, 14.0), Qt::AlignRight | Qt::AlignVCenter,
                    typeset(QString::number(db)));
    }
    const double third = box.width() / 3.0;
    const double bar = std::min(54.0, 0.26 * third);
    for (int i = 0; i < 3; ++i) {
        const int order = 3 + 2 * i;
        const double middle = box.left() + (double(i) + 0.5) * third;
        const auto count = double(m_report.sides.size());
        for (qsizetype s = 0; s < m_report.sides.size(); ++s) {
            const auto& run = m_report.sides[s].run;
            if (!run || !run->hasTones()) {
                continue;
            }
            const txlin::ImdProduct* worst = nullptr;
            for (const txlin::ImdProduct& product : run->tones.products) {
                if (product.order == order && (!worst || product.dbcPerTone > worst->dbcPerTone)) {
                    worst = &product;
                }
            }
            if (!worst) {
                continue;
            }
            const double x = middle + (double(s) - 0.5 * count) * (bar + 10.0) + 5.0;
            const QRectF column(QPointF(x, yFor(worst->dbcPerTone)), QPointF(x + bar, box.bottom()));
            const QColor color = colorOf(c, s);
            p->setFont(sized(11, true));
            if (worst->limitedByNoiseFloor) {
                p->setPen(QPen(c.muted, 1.0, Qt::DashLine));
                p->drawRect(column);
                p->setPen(c.soft);
                p->setFont(sized(10));
                p->drawText(QRectF(x - 10.0, column.top() - 16.0, bar + 20.0, 14.0), Qt::AlignCenter, tr("noise"));
                continue;
            }
            QLinearGradient light(column.topLeft(), column.bottomLeft());
            light.setColorAt(0.0, color);
            light.setColorAt(1.0, withAlpha(color, 0.25));
            p->fillRect(column.adjusted(-4.0, 0.0, 4.0, 0.0), withAlpha(color, 0.12));
            p->fillRect(column, light);
            p->setPen(c.ink);
            p->drawText(QRectF(x - 10.0, column.top() - 16.0, bar + 20.0, 14.0), Qt::AlignCenter,
                        typeset(QString::number(worst->dbcPerTone, 'f', 1)));
        }
        const double limit = txlin::csiLimitDbcPerTone(order);
        const double half = bar + 18.0;
        p->setPen(QPen(c.danger, 2.0));
        p->drawLine(QPointF(middle - half, yFor(limit)), QPointF(middle + half, yFor(limit)));
        p->setFont(sized(10));
        p->setPen(c.soft);
        p->drawText(QRectF(middle + half + 4.0, yFor(limit) - 7.0, 0.5 * third - half - 4.0, 14.0),
                    Qt::AlignLeft | Qt::AlignVCenter, tr("limit"));
        p->setPen(c.ink);
        p->setFont(sized(11));
        p->drawText(QRectF(middle - 0.5 * third, box.bottom() + 3.0, third, 15.0), Qt::AlignCenter,
                    tr("IMD%1").arg(order));
    }
    return y + kHeight;
}

// ── Every figure ────────────────────────────────────────────────────────

double TxLinearityReportView::paintTable(QPainter* p, const Palette& c, const QRectF& area) const
{
    constexpr double kLine = 15.0;
    constexpr double kPad = 6.0;
    const bool two = m_report.compares();
    // Label, A, B, change.
    const double label = (two ? 0.30 : 0.42) * area.width();
    const double change = two ? 0.16 * area.width() : 0.0;
    const double cell = (area.width() - label - change - 20.0) / (two ? 2.0 : 1.0);
    const QFont text = sized(12);
    const QFont strong = sized(12, true);
    const QFontMetricsF metrics(text);
    const auto wrapped = [&](double width, const QString& s) {
        return metrics.boundingRect(QRectF(0.0, 0.0, width - 10.0, 1000.0), Qt::TextWordWrap, s).height();
    };
    double y = area.top();
    for (const TxLinearityReport::Section& s : m_report.sections) {
        QList<double> heights;
        double all = 0.0;
        for (const TxLinearityReport::Row& r : s.rows) {
            const double lines = std::max({kLine, wrapped(label, r.label), wrapped(cell, r.a), wrapped(cell, r.b)});
            heights << lines + kPad;
            all += heights.last();
        }
        const QRectF box(area.left(), y, area.width(), 30.0 + all + 6.0);
        if (p) {
            panel(*p, c, box);
            const double left = box.left() + 12.0;
            p->setFont(sized(13, true));
            p->setPen(c.ink);
            p->drawText(QRectF(left, y + 7.0, label, 18.0), Qt::AlignLeft | Qt::AlignVCenter, s.title);
            const auto head = [&](double x, double w, const QString& name, const QColor& color, Qt::Alignment at) {
                p->setFont(strong);
                p->setPen(color);
                p->drawText(QRectF(x, y + 7.0, w, 18.0), at | Qt::AlignVCenter, name);
            };
            if (two) {
                for (qsizetype i = 0; i < 2; ++i) {
                    const double x = left + label + double(i) * cell;
                    p->fillRect(QRectF(x, y + 12.0, 8.0, 8.0), colorOf(c, i));
                    head(x + 13.0, cell - 13.0, m_report.sides[i].name, c.ink, Qt::AlignLeft);
                }
                head(box.right() - 10.0 - change, change, tr("B \u2212 A"), c.soft, Qt::AlignRight);
            }
            double at = y + 30.0;
            for (qsizetype i = 0; i < s.rows.size(); ++i) {
                const TxLinearityReport::Row& r = s.rows[i];
                p->setPen(QPen(withAlpha(c.line, 0.7), 1.0));
                p->drawLine(QPointF(left, at), QPointF(box.right() - 12.0, at));
                const auto write = [&](double x, double w, const QString& words, const QFont& f, const QColor& ink,
                                       Qt::Alignment side) {
                    p->setFont(f);
                    p->setPen(ink);
                    p->drawText(QRectF(x, at + 0.5 * kPad, w, heights[i] - kPad + 2.0),
                                int(side | Qt::AlignVCenter) | Qt::TextWordWrap, typeset(words));
                };
                write(left, label - 10.0, r.label, text, c.soft, Qt::AlignLeft);
                write(left + label, cell - 10.0, r.a, text, c.ink, Qt::AlignLeft);
                if (two) {
                    write(left + label + cell, cell - 10.0, r.b, text, c.ink, Qt::AlignLeft);
                    write(box.right() - 10.0 - change, change, r.change, strong, c.bright, Qt::AlignRight);
                }
                at += heights[i];
            }
        }
        y = box.bottom() + kGap;
    }
    return m_report.sections.isEmpty() ? area.top() : y - kGap;
}

double TxLinearityReportView::paintNotes(QPainter* p, const Palette& c, const QRectF& area) const
{
    if (m_report.notes.isEmpty()) {
        return area.top();
    }
    const QString text = typeset(m_report.notes.join(QLatin1Char('\n')));
    const QFont f = sized(11);
    const double height = QFontMetricsF(f).boundingRect(QRectF(0.0, 0.0, area.width(), 1000.0), Qt::TextWordWrap, text)
                              .height() + 2.0;
    if (p) {
        p->setFont(f);
        p->setPen(c.soft);
        p->drawText(QRectF(area.left(), area.top(), area.width(), height), Qt::TextWordWrap, text);
    }
    return area.top() + height;
}

} // namespace AetherSDR
