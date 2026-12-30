#include "TxLinearityLiveView.h"

#include "core/ThemeManager.h"

#include <QPainter>
#include <QPolygonF>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {
constexpr double kTopDb = 10.0;
constexpr double kBottomDb = -90.0;
} // namespace

TxLinearityLiveView::TxLinearityLiveView(QWidget* parent) : QWidget(parent)
{
    theme::setContainer(this, QStringLiteral("txLinearity/live"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setAccessibleName(tr("Transmit spectrum"));
    setAccessibleDescription(tr("The numbers beside it say the same in words."));
}

void TxLinearityLiveView::setSnapshot(const txlin::LiveSnapshot& snapshot)
{
    m_snapshot = snapshot;
    update();
}

void TxLinearityLiveView::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    auto& theme = ThemeManager::instance();
    p.fillRect(rect(), theme.color(this, QStringLiteral("color.background.0")));
    const txlin::LiveSnapshot& s = m_snapshot;
    if (s.currentDb.size() < 2 || s.stepHz <= 0.0) {
        return;
    }
    const QRectF plot = QRectF(rect()).adjusted(34, 6, -6, -18);
    const double span = double(s.currentDb.size() - 1) * s.stepHz;
    const auto x = [&](double hz) { return plot.left() + (hz - s.startHz) / span * plot.width(); };
    const auto y = [&](double db) {
        return plot.top() + (kTopDb - std::clamp(db, kBottomDb, kTopDb)) / (kTopDb - kBottomDb)
            * plot.height();
    };

    QFont small = font();
    small.setPixelSize(10);
    p.setFont(small);
    const QColor text = theme.color(this, QStringLiteral("color.text.secondary"));
    const QColor grid = theme.color(this, QStringLiteral("color.border.subtle"));
    for (int db = 0; db > int(kBottomDb); db -= 20) {
        p.setPen(grid);
        p.drawLine(QPointF(plot.left(), y(db)), QPointF(plot.right(), y(db)));
        p.setPen(text);
        p.drawText(QRectF(0, y(db) - 7, 30, 14), Qt::AlignRight | Qt::AlignVCenter,
                   QString::number(db));
    }
    const double tick = span > 30000.0 ? 10000.0 : span > 12000.0 ? 5000.0 : 2000.0;
    for (double hz = std::ceil(s.startHz / tick) * tick; hz <= s.startHz + span; hz += tick) {
        p.setPen(grid);
        p.drawLine(QPointF(x(hz), plot.top()), QPointF(x(hz), plot.bottom()));
        p.setPen(text);
        p.drawText(QRectF(x(hz) - 30, plot.bottom() + 2, 60, 14), Qt::AlignCenter,
                   tr("%1 kHz").arg(hz / 1000.0, 0, 'f', 0));
    }

    QColor passband = theme.color(this, QStringLiteral("color.accent"));
    passband.setAlpha(28);
    p.fillRect(QRectF(QPointF(x(s.filterLowHz), plot.top()), QPointF(x(s.filterHighHz), plot.bottom())),
               passband);

    p.setRenderHint(QPainter::Antialiasing);
    const auto trace = [&](const std::vector<float>& db, const QString& token, double width,
                           Qt::PenStyle style) {
        if (db.size() != s.currentDb.size()) {
            return;
        }
        QPolygonF line;
        line.reserve(qsizetype(db.size()));
        for (std::size_t i = 0; i < db.size(); ++i) {
            line << QPointF(x(s.startHz + double(i) * s.stepHz), y(double(db[i])));
        }
        p.setPen(QPen(theme.color(this, token), width, style));
        p.drawPolyline(line);
    };
    trace(s.baselineDb, QStringLiteral("color.text.disabled"), 1.0, Qt::DotLine);
    trace(s.heldDb, QStringLiteral("color.accent.warning"), 1.0, Qt::SolidLine);
    trace(s.currentDb, QStringLiteral("color.text.secondary"), 1.0, Qt::SolidLine);
    trace(s.averageDb, QStringLiteral("color.accent"), 1.8, Qt::SolidLine);
    if (s.figuresValid) {
        p.setPen(QPen(theme.color(this, QStringLiteral("color.text.primary")), 1.0, Qt::DashLine));
        for (double hz : {s.occupiedLowHz, s.occupiedHighHz}) {
            p.drawLine(QPointF(x(hz), plot.top()), QPointF(x(hz), plot.bottom()));
        }
    }
}

} // namespace AetherSDR
