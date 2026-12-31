// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#include "Ft8WaterfallWidget.h"

#include "core/ThemeManager.h"
#include "models/Ft8Highlighter.h"

#include <QDateTime>
#include <QFontDatabase>
#include <QHelpEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QTimeZone>
#include <QToolTip>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <vector>

namespace AetherSDR {

namespace {

constexpr qint64 kMaxSlotMs = 15000;   // FT8's, the longer slot: for the history's reach
constexpr int kBracketH = 9;
constexpr int kAxisH = 22;   // the scale strip: labels, ticks and the Rx/Tx brackets

QColor token(const char* name)
{
    return ThemeManager::instance().color(QString::fromLatin1(name));
}

} // namespace

Ft8WaterfallWidget::Ft8WaterfallWidget(QWidget* parent)
    : QWidget(parent)
    , m_image(m_columns, m_rows, QImage::Format_Indexed8)
{
    m_floorAlpha = 1.0 - std::exp(-double(kRowMs) / 1000.0 / m_cfg.floorTrackS);
    setAttribute(Qt::WA_OpaquePaintEvent);
    // At this width a pixel of the default 3000 Hz is one FT8 tone (6.25 Hz), and a signal is 8 pixels to see and to click.
    // The height is the scale strip and 78 rows: small enough for a 768-high screen.
    setMinimumSize(480, 100);
    setCursor(Qt::PointingHandCursor);
    rebuildLut();
    m_image.fill(0);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this] {
        rebuildLut();
        update();
    });
}

void Ft8WaterfallWidget::rebuildLut()
{
    ThemeGradient g = ThemeManager::instance().gradient(
        this, QStringLiteral("color.waterfall.colormap.") + m_cfg.palette);
    if (g.stops.size() < 2)
        g.stops = {{0.0, QColor(0x05, 0x18, 0x3c)}, {0.55, QColor(0x3c, 0xa0, 0xff)}, {1.0, Qt::white}};
    std::sort(g.stops.begin(), g.stops.end(), [](const auto& a, const auto& b) { return a.at < b.at; });
    for (int i = 0; i < 256; ++i) {
        const qreal x = i / 255.0;
        int s = 0;
        while (s + 2 < g.stops.size() && x > g.stops[s + 1].at) ++s;
        const auto& a = g.stops[s];
        const auto& b = g.stops[s + 1];
        const qreal f = b.at > a.at ? std::clamp((x - a.at) / (b.at - a.at), 0.0, 1.0) : 0.0;
        m_lut[size_t(i)] = qRgb(int(a.color.red() + f * (b.color.red() - a.color.red())),
                                int(a.color.green() + f * (b.color.green() - a.color.green())),
                                int(a.color.blue() + f * (b.color.blue() - a.color.blue())));
    }
    // The image holds colormap indices, so this recolors the whole history.
    m_image.setColorTable(QList<QRgb>(m_lut.begin(), m_lut.end()));
}

void Ft8WaterfallWidget::setConfig(const Ft8ToolConfig::Waterfall& config)
{
    Ft8ToolConfig c;
    c.waterfall = config;
    c.normalize();
    const Ft8ToolConfig::Waterfall& w = c.waterfall;

    const bool paletteChanged = w.palette != m_cfg.palette;
    const bool geometryChanged = w.startHz != m_lowHz || w.endHz != m_highHz
        || w.timeSpanS != m_cfg.timeSpanS;
    m_cfg = w;
    m_floorAlpha = 1.0 - std::exp(-double(kRowMs) / 1000.0 / m_cfg.floorTrackS);
    if (paletteChanged) rebuildLut();
    if (geometryChanged) {
        m_lowHz = w.startHz;
        m_highHz = w.endHz;
        m_columns = std::max(1, int(std::lround((m_highHz - m_lowHz) / kColumnHz)));
        m_rows = std::max(1, int(w.timeSpanS * 1000 / kRowMs));
        m_image = QImage(m_columns, m_rows, QImage::Format_Indexed8);
        m_image.setColorTable(QList<QRgb>(m_lut.begin(), m_lut.end()));
        m_image.fill(0);
        m_newestMs = 0;
        m_haveFloor = false;
    }
    update();
}

void Ft8WaterfallWidget::setRxOffset(int hz)
{
    if (hz == m_rxHz) return;
    m_rxHz = hz;
    update();
}

void Ft8WaterfallWidget::setClicksEnabled(bool enabled)
{
    m_clicksEnabled = enabled;
    setCursor(enabled ? Qt::PointingHandCursor : Qt::ArrowCursor);
}

// The press must be accepted for the release to come here: an ignored press goes
// to the parent (the frameless window takes it to drag), and Qt then sends the
// release to whoever took the press. Without it, clicks did nothing in the app.
void Ft8WaterfallWidget::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton
        && rect().contains(event->position().toPoint())   // the scale strip counts, as the plot does
        && (m_clicksEnabled || (event->modifiers() & Qt::AltModifier))) {
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

// CPlotter::mouseReleaseEvent (widgets/plotter.cpp:887-916): a plain click sets Rx.
void Ft8WaterfallWidget::mouseReleaseEvent(QMouseEvent* event)
{
    const QRect plot = plotRect();
    if (event->button() != Qt::LeftButton || !rect().contains(event->position().toPoint())
        || (!m_clicksEnabled && !(event->modifiers() & Qt::AltModifier))) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    const double hz = m_lowHz + (event->position().x() - plot.left()) / plot.width() * (m_highHz - m_lowHz);
    const int clicked = std::clamp(int(hz + 0.5), m_lowHz, m_highHz);
    emit rxOffsetClicked(clicked);
}

bool Ft8WaterfallWidget::labelShown(LabelKind kind) const
{
    if (!m_cfg.showLabels) return false;
    if (m_cfg.labelKinds == QLatin1String("meOnly")) return kind == LabelKind::ToMe;
    if (m_cfg.labelKinds == QLatin1String("cqAndMe")) return kind != LabelKind::Other;
    return true;
}

void Ft8WaterfallWidget::clearLabels()
{
    m_labels.clear();
    update();
}

void Ft8WaterfallWidget::setMode(Ft8Mode mode)
{
    if (mode == m_mode) return;
    m_mode = mode;
    m_labels.clear();   // their slots and signal extent were the other mode's
    m_slotBands.clear();
    update();
}

void Ft8WaterfallWidget::clear()
{
    m_image.fill(0);
    m_labels.clear();
    m_slotBands.clear();
    m_pauses.clear();
    m_pausePending = false;
    m_newestMs = 0;
    m_haveFloor = false;
    update();
}

void Ft8WaterfallWidget::setBand(const QString& band)
{
    m_band = band;
}

void Ft8WaterfallWidget::addLine(qint64 utcMs, const QVector<float>& db, double binHz)
{
    if (m_newestMs != 0 && m_pausePending && utcMs > m_newestMs) {
        // Back from a transmission: the time since the last row is left out (pauseForTransmit), not blank rows.
        m_pauses.emplace_back(m_newestMs, utcMs - kRowMs);
        m_pausePending = false;
        pushRow(&db, binHz);
        m_newestMs = utcMs;
        const qint64 oldest = msForShown(qint64(m_rows) * kRowMs);
        while (!m_pauses.empty() && m_pauses.front().second < oldest) m_pauses.erase(m_pauses.begin());
        update();
        return;
    }
    m_pausePending = false;
    if (m_newestMs != 0) {
        if (utcMs < m_newestMs - kMaxSlotMs) {
            clear();   // the clock went backwards: start over
        } else {
            // Audio stopped for a while (a gap, a slice change): blank rows keep
            // row time and wall time in step, so the slot lines stay true.
            const qint64 missing = (utcMs - m_newestMs) / kRowMs - 1;
            if (missing >= m_rows) m_image.fill(0);   // the whole view is gap
            else
                for (qint64 i = 0; i < missing; ++i) pushRow(nullptr, binHz);
        }
    }
    pushRow(&db, binHz);
    m_newestMs = utcMs;
    // The band a slot started on (WSJT-X writes it beside the period's time: m_rxBand, plotter.cpp:264-279).
    const qint64 slotMs = Ft8ModeInfo::slotMs(m_mode);
    const qint64 slotStart = utcMs - utcMs % slotMs;
    if (!m_slotBands.contains(slotStart)) {
        m_slotBands.insert(slotStart, m_band);
        const qint64 oldest = msForShown(qint64(m_rows) * kRowMs) - slotMs;
        while (!m_slotBands.isEmpty() && m_slotBands.firstKey() < oldest) m_slotBands.erase(m_slotBands.begin());
    }
    update();
}

void Ft8WaterfallWidget::pushRow(const QVector<float>* db, double binHz)
{
    const qsizetype bpl = m_image.bytesPerLine();
    std::memmove(m_image.scanLine(1), m_image.scanLine(0), size_t(bpl) * (m_rows - 1));
    uchar* row = m_image.scanLine(0);   // one colormap index per pixel
    if (!db || db->isEmpty() || binHz <= 0) {
        std::fill(row, row + m_columns, uchar(0));
        return;
    }
    std::vector<float> v(static_cast<size_t>(m_columns));
    const double colHz = double(m_highHz - m_lowHz) / m_columns;
    for (int c = 0; c < m_columns; ++c) {
        const int bin = std::clamp(int(std::lround((m_lowHz + (c + 0.5) * colHz) / binHz)), 0, int(db->size()) - 1);
        v[size_t(c)] = (*db)[bin];
    }
    // The index is fixed at the levels in force now: a later levels change
    // does not rescale rows already drawn (WSJT-X behaves the same).
    // Auto levels: the colormap follows a noise floor, the line's 25th
    // percentile, smoothed, so a band full of signals does not drag the floor
    // up and a quiet one does not wash out. Manual levels are fixed.
    double bottomDb = m_cfg.manualBottomDb;
    double rangeDb = m_cfg.manualRangeDb;
    if (m_cfg.levelMode == QLatin1String("auto")) {
        std::vector<float> sorted = v;
        std::nth_element(sorted.begin(), sorted.begin() + m_columns / 4, sorted.end());
        const double p25 = sorted[size_t(m_columns / 4)];
        m_floorDb = m_haveFloor ? (1.0 - m_floorAlpha) * m_floorDb + m_floorAlpha * p25 : p25;
        m_haveFloor = true;
        bottomDb = m_floorDb - m_cfg.autoOffsetDb;
        rangeDb = m_cfg.autoRangeDb;
    }
    for (int c = 0; c < m_columns; ++c) {
        const double x = (v[size_t(c)] - bottomDb) / rangeDb;
        row[c] = uchar(std::clamp(int(x * 255.0), 0, 255));
    }
}

QColor Ft8WaterfallWidget::labelColor(const QColor& ruleColor)
{
    // On the label's box, which is the theme's ground.
    return ruleColor.isValid() ? Ft8Highlighter::readable(ruleColor, token("color.canon.ground"))
                               : token("color.canon.ink");
}

void Ft8WaterfallWidget::addLabel(qint64 slotStartMs, int hz, int snr, const QString& call, LabelKind kind,
                                  const QColor& color, const QString& rule)
{
    if (call.isEmpty()) return;
    for (Label& l : m_labels) {
        if (l.slotStartMs == slotStartMs && l.call == call) {
            if (kind != LabelKind::Other) {
                l.kind = kind;
                if (color.isValid()) { l.color = color; l.rule = rule; }
            } else if (!l.color.isValid()) {
                l.color = color;
                l.rule = rule;
            }
            return;
        }
    }
    m_labels.push_back({slotStartMs, hz, snr, call, kind, color, rule, {}});
    const qint64 oldest = msForShown(qint64(m_rows) * kRowMs) - kMaxSlotMs;
    while (!m_labels.empty() && m_labels.front().slotStartMs < oldest) m_labels.pop_front();
    update();
}

QRect Ft8WaterfallWidget::plotRect() const
{
    return rect().adjusted(0, kAxisH, 0, 0);
}

double Ft8WaterfallWidget::xForHz(double hz) const
{
    const QRect p = plotRect();
    return p.left() + (hz - m_lowHz) / double(m_highHz - m_lowHz) * p.width();
}

double Ft8WaterfallWidget::yForMs(qint64 utcMs) const
{
    const QRect p = plotRect();
    return p.top() + double(shownMs(utcMs)) / double(kRowMs) * (double(p.height()) / m_rows);
}

// Real time back from the newest row, less the paused spans in between (a time inside a span is drawn at its edge).
qint64 Ft8WaterfallWidget::shownMs(qint64 utcMs) const
{
    qint64 shown = m_newestMs - utcMs;
    for (const auto& [start, end] : m_pauses) {
        const qint64 lo = std::max(start, utcMs), hi = std::min(end, m_newestMs);
        if (hi > lo) shown -= hi - lo;
    }
    return shown;
}

// The inverse: walk back from the newest row through the unpaused stretches, skipping each paused span whole.
qint64 Ft8WaterfallWidget::msForShown(qint64 shown) const
{
    qint64 remaining = shown;
    qint64 cur = m_newestMs;
    for (auto it = m_pauses.rbegin(); it != m_pauses.rend(); ++it) {
        if (it->second >= cur) {   // a span reaching the current point: skip what is left of it
            cur = std::min(cur, it->first);
            continue;
        }
        const qint64 stretch = cur - it->second;   // received time between this span and the current point
        if (remaining <= stretch) return cur - remaining;
        remaining -= stretch;
        cur = it->first;
    }
    return cur - remaining;
}

void Ft8WaterfallWidget::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    update();
}

void Ft8WaterfallWidget::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    const QRect plot = plotRect();
    const QColor ink = token("color.canon.inkSoft");
    const QColor muted = token("color.canon.muted");

    // Frequency axis.
    p.fillRect(QRect(0, 0, width(), kAxisH), token("color.canon.raised"));
    QFont small = font();
    small.setPixelSize(10);
    p.setFont(small);
    const int tickHz = m_highHz - m_lowHz > 1500 ? 500 : 100;
    for (int hz = (m_lowHz / tickHz + 1) * tickHz; hz < m_highHz; hz += tickHz) {
        const int x = int(std::lround(xForHz(hz)));
        p.setPen(muted);
        p.drawLine(x, kAxisH - 4, x, kAxisH - 1);
        p.setPen(ink);
        p.drawText(QRect(x - 30, 0, 60, kAxisH - 4), Qt::AlignCenter, QString::number(hz));
    }

    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.drawImage(plot, m_image);

    // The Rx offset sits on the scale strip, over its labels: WSJT-X draws goal posts of one
    // signal's width (plotter.cpp:600-705). A translucent band keeps it readable there.
    if (m_rxHz >= m_lowHz && m_rxHz <= m_highHz) {
        const QColor color = token("color.accent.success");
        const int x0 = int(std::lround(xForHz(m_rxHz)));
        const int x1 = int(std::lround(xForHz(m_rxHz + Ft8ModeInfo::bracketHz(m_mode))));
        const int top = 1;
        p.save();
        p.setClipRect(QRect(0, 0, width(), kAxisH));
        QColor band = color;
        band.setAlpha(70);
        p.fillRect(QRect(x0, top, x1 - x0 + 1, kBracketH), band);
        p.setPen(QPen(color, 2));
        p.drawLine(x0, top, x1, top);
        p.drawLine(x0, top, x0, top + kBracketH - 1);
        p.drawLine(x1, top, x1, top + kBracketH - 1);
        p.restore();
    }

    if (m_newestMs == 0) {
        p.setPen(muted);
        p.drawText(plot, Qt::AlignCenter, tr("No audio yet."));
        return;
    }

    // Slot boundaries: a green line, as WSJT-X's period boundary row (plotter.cpp:198), with the slot's start time
    // just above it and the band it started on above that.
    p.setClipRect(plot);
    const QPen boundary(token("color.accent.success"), 1);
    const qint64 slotMs = Ft8ModeInfo::slotMs(m_mode);
    for (qint64 t = (m_newestMs / slotMs) * slotMs; shownMs(t) < qint64(m_rows) * kRowMs; t -= slotMs) {
        const int y = int(std::lround(yForMs(t)));
        p.setPen(boundary);
        p.drawLine(plot.left(), y, plot.right(), y);
        const QString hhmmss = QDateTime::fromMSecsSinceEpoch(t, QTimeZone::UTC).toString(QStringLiteral("hh:mm:ss"));
        p.setPen(ink);
        p.drawText(QRect(plot.right() - 70, y - 15, 64, 14), Qt::AlignRight | Qt::AlignVCenter, hhmmss);
        const QString band = m_slotBands.value(t);
        if (!band.isEmpty())
            p.drawText(QRect(plot.right() - 70, y - 29, 64, 14), Qt::AlignRight | Qt::AlignVCenter, band);
    }

    // Callsigns on their signals. Each slot's labels stack in rows down its
    // traces, from the newest edge (13.1 s; FT4 5.5 s) towards the start (0.5 s): the
    // most important first, each in the first row where it fits centered on
    // its signal or slid to either side (still over its own trace).
    QFont callFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    callFont.setPixelSize(m_cfg.labelFontPx);
    callFont.setBold(true);
    p.setFont(callFont);
    const QFontMetrics fm(callFont);
    const int rowH = fm.height() + 1;
    const QColor back = [] { QColor c = token("color.canon.ground"); c.setAlpha(190); return c; }();
    const auto colorFor = [](const Label& l) { return labelColor(l.color); };

    std::map<qint64, std::vector<const Label*>> bySlot;
    for (const Label& l : m_labels) {
        l.box = QRect();
        if (labelShown(l.kind)) bySlot[l.slotStartMs].push_back(&l);
    }
    const int signalHz = Ft8ModeInfo::signalHz(m_mode);
    for (auto& [start, slot] : bySlot) {
        const double yTop = yForMs(start + Ft8ModeInfo::signalEndMs(m_mode));
        const double yBottom = yForMs(start + Ft8ModeInfo::signalStartMs(m_mode));
        if (yTop > plot.bottom() || yBottom < plot.top()) continue;
        const int rows = std::max(1, int((yBottom - yTop) / rowH));
        std::sort(slot.begin(), slot.end(), [](const Label* a, const Label* b) {
            if (a->kind != b->kind)   // ToMe, then Cq, then Other
                return (a->kind == LabelKind::ToMe) || (a->kind == LabelKind::Cq && b->kind == LabelKind::Other);
            return a->snr > b->snr;
        });
        std::vector<std::vector<std::pair<int, int>>> taken(static_cast<size_t>(rows));   // x ranges per row
        for (const Label* l : slot) {
            const int w = fm.horizontalAdvance(l->call) + 6;
            const int x0 = int(std::lround(xForHz(l->hz)));
            const int x1 = int(std::lround(xForHz(l->hz + signalHz)));
            const int centered = (x0 + x1) / 2 - w / 2;
            const int candidates[] = {centered, x0 - w + (x1 - x0) / 2 + 2, x1 - (x1 - x0) / 2 - 2};
            int row = -1, x = 0;
            for (int r = 0; r < rows && row < 0; ++r) {
                for (int c : candidates) {
                    const bool clear = std::none_of(taken[size_t(r)].begin(), taken[size_t(r)].end(),
                        [&](const auto& t) { return c < t.second + 2 && t.first < c + w + 2; });
                    if (clear) { row = r; x = c; break; }
                }
            }
            if (row < 0) {
                // No room: a tick at the top of its trace; the hover still names it.
                p.fillRect(QRect(x0, int(std::lround(yTop)) + 1, std::max(2, x1 - x0), 3), colorFor(*l));
                continue;
            }
            taken[size_t(row)].push_back({x, x + w});
            const QRect box(x, int(std::lround(yTop)) + 1 + row * rowH, w, fm.height());
            l->box = box;
            p.fillRect(box, back);
            p.setPen(colorFor(*l));
            p.drawText(box, Qt::AlignCenter, l->call);
        }
    }
}

bool Ft8WaterfallWidget::event(QEvent* event)
{
    if (event->type() != QEvent::ToolTip || m_newestMs == 0) return QWidget::event(event);
    // On a callsign: its report and rule. Elsewhere, with the call, for every signal under the pointer: labels are
    // wider than their traces and may be moved aside or left out, so the call isn't always the one read there.
    const auto* help = static_cast<QHelpEvent*>(event);
    const QRect plot = plotRect();
    if (!plot.contains(help->pos())) {
        QToolTip::hideText();
        return true;
    }
    const auto text = [](const Label& l) {
        return snrText(l.snr) + QStringLiteral(" dB") + (l.rule.isEmpty() ? QString() : QStringLiteral("  ") + l.rule);
    };
    for (const Label& l : m_labels) {
        if (l.box.contains(help->pos())) {
            QToolTip::showText(help->globalPos(), text(l), this, l.box);
            return true;
        }
    }
    const double hz = m_lowHz + double(help->pos().x() - plot.left()) / plot.width() * (m_highHz - m_lowHz);
    const qint64 t = msForShown(qint64((help->pos().y() - plot.top()) * (double(m_rows) / plot.height()) * kRowMs));
    const qint64 slotMs = Ft8ModeInfo::slotMs(m_mode);
    const qint64 slotStart = t - ((t % slotMs) + slotMs) % slotMs;
    const int signalHz = Ft8ModeInfo::signalHz(m_mode);
    QStringList lines;
    for (const Label& l : m_labels)
        if (labelShown(l.kind) && l.slotStartMs == slotStart && hz >= l.hz - 4 && hz <= l.hz + signalHz + 4)
            lines << l.call + QStringLiteral("  ") + text(l);
    if (lines.isEmpty()) QToolTip::hideText();
    else QToolTip::showText(help->globalPos(), lines.join(QLatin1Char('\n')), this);
    return true;
}

} // namespace AetherSDR
