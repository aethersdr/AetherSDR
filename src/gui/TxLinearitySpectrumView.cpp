#include "TxLinearitySpectrumView.h"

#include "core/ThemeManager.h"
#include "core/txlinearity/ReferenceLimits.h"

#include <QFontMetricsF>
#include <QLinearGradient>
#include <QPainter>
#include <QPolygonF>

#include <algorithm>
#include <cmath>
#include <vector>

namespace AetherSDR {

using namespace stagelight;

namespace {

constexpr double kTopDb = 6.0;         // over one tone
constexpr double kLabelHeight = 26.0;  // the products' names and numbers
constexpr double kFootHeight = 15.0;
constexpr double kAxisWidth = 28.0;
constexpr double kColumn = 2.0;        // pixels a point of the spectrum takes

QString minus(double db, int decimals)
{
    const QString text = QString::number(std::abs(db), 'f', decimals);
    return db < 0.0 && text.toDouble() != 0.0 ? QStringLiteral("\u2212") + text : text;
}

}  // namespace

TxLinearitySpectrumView::TxLinearitySpectrumView(QWidget* parent) : StageView(parent)
{
    theme::setContainer(this, QStringLiteral("txLinearity/spectrum"));
    setAccessibleName(tr("TX linearity spectrum"));
}

void TxLinearitySpectrumView::clear()
{
    if (!m_hasResult && m_result.invalidReason.empty()) {
        return;
    }
    m_hasResult = false;
    m_result = txlin::LinearityResult{};
    setRunning(m_run.transmitting);
    invalidateStill();
}

void TxLinearitySpectrumView::clearReferenceResult()
{
    if (!m_hasReference) {
        return;
    }
    m_hasReference = false;
    m_reference = txlin::LinearityResult{};
    invalidateStill();
}

void TxLinearitySpectrumView::setReferenceResult(const txlin::LinearityResult& result)
{
    m_reference = result;
    m_hasReference = result.valid;
    invalidateStill();
}

void TxLinearitySpectrumView::setResult(const txlin::LinearityResult& result)
{
    m_result = result;
    m_hasResult = result.valid;
    if (m_hasResult) {
        m_centerHz = 0.5 * (result.tone1.freqHz + result.tone2.freqHz);
        // The widest product and half a spacing more, so that nothing is cut
        // off and the end of the row is seen.
        double reach = result.toneSpacingHz * 1.5;
        for (const txlin::ImdProduct& p : result.products) {
            reach = std::max(reach, std::abs(p.freqHz - m_centerHz) + 0.5 * result.toneSpacingHz);
        }
        m_spanHz = std::min(reach, result.sampleRateHz / 2.0);
        m_floorDb = std::clamp(10.0 * std::floor((result.noiseFloorDb - toneDb(result) - 6.0) / 10.0),
                               -140.0, -50.0);
    }
    setRunning(m_hasResult || m_run.transmitting);
    invalidateStill();
}

void TxLinearitySpectrumView::setRun(const Run& run)
{
    if (run == m_run) {
        return;
    }
    const bool turned = run.transmitting != m_run.transmitting || run.measured != m_run.measured;
    m_run = run;
    setRunning(m_hasResult || m_run.transmitting);
    if (turned) {
        invalidateStill();
    } else {
        update();
    }
}

double TxLinearitySpectrumView::toneDb(const txlin::LinearityResult& result) const
{
    return 0.5 * (result.tone1.powerDb + result.tone2.powerDb);
}

QString TxLinearitySpectrumView::spokenState() const
{
    if (m_run.transmitting) {
        return tr("Transmitting two tones");
    }
    if (!m_hasResult) {
        return m_result.invalidReason.empty() ? tr("No measurement yet.")
                                              : QString::fromStdString(m_result.invalidReason);
    }
    QString text = tr("Two tones %1 hertz apart. ").arg(QString::number(m_result.toneSpacingHz, 'f', 0));
    for (const txlin::ImdProduct& p : m_result.products) {
        if (p.order != 3) {
            continue;
        }
        const QString side = p.upper ? tr("Upper") : tr("Lower");
        text += p.limitedByNoiseFloor
            ? tr("%1 IMD3 below the noise floor. ").arg(side)
            : tr("%1 IMD3 %2 dB below one tone. ").arg(side, QString::number(-p.dbcPerTone, 'f', 1));
    }
    return text + tr("Noise floor %1 dB from one tone.")
                      .arg(QString::number(m_result.noiseFloorDb - toneDb(m_result), 'f', 1));
}

// ── Places ──────────────────────────────────────────────────────────────

QRectF TxLinearitySpectrumView::plot() const
{
    const double top = kTopInset + kLabelHeight;
    return {kAxisWidth, top, std::max(1.0, width() - kAxisWidth - 4.0),
            std::max(1.0, height() - top - kFootHeight)};
}

double TxLinearitySpectrumView::xFor(double hz) const
{
    const QRectF f = plot();
    return f.center().x() + 0.5 * f.width() * (hz - m_centerHz) / std::max(1.0, m_spanHz);
}

double TxLinearitySpectrumView::yFor(double db) const
{
    const QRectF f = plot();
    return f.top() + f.height() * std::clamp((kTopDb - db) / (kTopDb - m_floorDb), 0.0, 1.0);
}

// ── Painting ────────────────────────────────────────────────────────────

void TxLinearitySpectrumView::paintStill(QPainter& p, const Palette& c)
{
    const QRectF f = plot();
    if (waiting() || !m_hasResult) {
        const QRectF whole = f.adjusted(-kAxisWidth, -kTopInset - kLabelHeight, 4.0, kFootHeight);
        drawField(p, c, whole, whole.center());
        if (!waiting()) {
            paintMessage(p, c, m_result.invalidReason.empty() ? tr("No test yet")
                                                              : QString::fromStdString(m_result.invalidReason));
        }
        return;
    }
    drawField(p, c, f, QPointF(f.center().x(), f.top()));
    QFont small = font();
    small.setPixelSize(10);
    p.setFont(small);
    for (int db = 0; db > static_cast<int>(m_floorDb); db -= 20) {
        const double y = yFor(db);
        p.setPen(QPen(withAlpha(c.line, 0.55), 1.0));
        p.drawLine(QPointF(f.left(), y), QPointF(f.right(), y));
        p.setPen(c.muted);
        p.drawText(QRectF(0.0, y - 7.0, kAxisWidth - 5.0, 14.0), Qt::AlignRight | Qt::AlignVCenter,
                   minus(db, 0));
    }
    const double step = m_spanHz > 12000.0 ? 5000.0 : 2000.0;
    for (double off = -std::floor(m_spanHz / step) * step; off <= m_spanHz; off += step) {
        const double x = xFor(m_centerHz + off);
        p.setPen(c.muted);
        p.drawText(QRectF(x - 24.0, f.bottom() + 1.0, 48.0, kFootHeight - 1.0), Qt::AlignCenter,
                   std::abs(off) < 1.0 ? tr("0 kHz") : minus(off / 1000.0, 0));
    }

    const QRectF row(0.0, 0.0, width(), kTopInset - 3.0);
    const Key tones{tr("The two tones"), tr("Tones"), c.bright, 8.0};
    const Key limit{tr("ARRL limit"), tr("Limit"), c.accent, 2.0};
    if (m_hasReference) {
        drawKeys(p, c, row, {tones,
                             {tr("Distortion, APD off"), tr("Off"), withAlpha(c.muted, 0.7), 8.0},
                             {tr("on"), tr("On"), c.ink, 8.0}, limit});
    } else {
        drawKeys(p, c, row, {tones, {tr("Distortion"), tr("Distortion"), c.ink, 8.0}, limit});
    }
    paintSpectrum(p, c);
    paintBeams(p, c);
}

void TxLinearitySpectrumView::paintSpectrum(QPainter& p, const Palette& c) const
{
    if (m_result.spectrumDb.empty() || m_result.binHz <= 0.0) {
        return;
    }
    const QRectF f = plot();
    // The strongest of the bins that share a column: a narrow product is never
    // skipped.
    const int n = static_cast<int>(m_result.spectrumDb.size());
    const auto binAt = [&](double hz) {
        return std::clamp(static_cast<int>(std::lround(hz / m_result.binHz)) + n / 2, 0, n - 1);
    };
    std::vector<double> strongest(static_cast<std::size_t>(f.width() / kColumn) + 1, -1e30);
    for (int k = binAt(m_centerHz - m_spanHz); k <= binAt(m_centerHz + m_spanHz); ++k) {
        const double x = xFor(static_cast<double>(k - n / 2) * m_result.binHz) - f.left();
        const auto at = static_cast<std::size_t>(
            std::clamp(x / kColumn, 0.0, static_cast<double>(strongest.size() - 1)));
        strongest[at] = std::max(strongest[at],
                                 static_cast<double>(m_result.spectrumDb[static_cast<std::size_t>(k)]));
    }
    const double tone = toneDb(m_result);
    QPolygonF line;
    for (std::size_t i = 0; i < strongest.size(); ++i) {
        if (strongest[i] > -1e29) {
            line << QPointF(f.left() + static_cast<double>(i) * kColumn, yFor(strongest[i] - tone));
        }
    }
    if (line.size() < 2) {
        return;
    }
    QPolygonF area = line;
    area << QPointF(line.last().x(), f.bottom()) << QPointF(line.first().x(), f.bottom());
    p.setPen(Qt::NoPen);
    p.setBrush(withAlpha(c.accent, 0.16));
    p.drawPolygon(area);
    p.setBrush(Qt::NoBrush);
    drawTrace(p, line, withAlpha(c.accent, 0.55), 1.0);
}

void TxLinearitySpectrumView::paintBeams(QPainter& p, const Palette& c) const
{
    const QRectF f = plot();
    const double tone = toneDb(m_result);
    const double noise = yFor(m_result.noiseFloorDb - tone);
    p.fillRect(QRectF(QPointF(f.left(), noise), f.bottomRight()), withAlpha(c.ground, 0.72));

    const double slot = 0.5 * f.width() * m_result.toneSpacingHz / std::max(1.0, m_spanHz);
    const double wide = std::clamp(slot * 0.22, 4.0, 14.0);
    if (m_hasReference) {
        // Behind, and wider, so that both show where one hides the other.
        const double was = toneDb(m_reference);
        for (const txlin::ImdProduct& product : m_reference.products) {
            if (!product.limitedByNoiseFloor) {
                const double x = xFor(product.freqHz);
                p.fillRect(QRectF(QPointF(x - wide, yFor(product.powerDb - was)), QPointF(x + wide, noise)),
                           withAlpha(c.muted, 0.55));
            }
        }
    }
    for (const txlin::TonePeak& peak : {m_result.tone1, m_result.tone2}) {
        if (peak.valid) {
            const double x = xFor(peak.freqHz);
            drawLightBar(p, {x, noise}, {x, yFor(peak.powerDb - tone)}, c.bright, wide);
            drawGlow(p, {x, yFor(peak.powerDb - tone)}, 0.8, true);
        }
    }

    QFont name = font();
    name.setPixelSize(slot < 44.0 ? 9 : 10);
    QFont number = font();
    number.setPixelSize(slot < 44.0 ? 11 : 13);
    number.setWeight(QFont::DemiBold);
    const QRectF labels(f.left(), kTopInset, f.width(), kLabelHeight);
    for (const txlin::ImdProduct& product : m_result.products) {
        const double x = xFor(product.freqHz);
        if (x < f.left() || x > f.right()) {
            continue;
        }
        // Below the noise there is no level to draw, and none to print.
        const bool known = !product.limitedByNoiseFloor;
        if (known) {
            drawLightBar(p, {x, noise}, {x, yFor(product.dbcPerTone)}, c.ink, wide);
        }
        if (const double limit = txlin::csiLimitDbcPerTone(product.order); limit < 0.0) {
            p.setPen(QPen(c.accent, 2.0));
            p.drawLine(QPointF(x - wide * 1.4, yFor(limit)), QPointF(x + wide * 1.4, yFor(limit)));
        }
        const QRectF box(x - 0.5 * slot, labels.top(), slot, labels.height());
        p.setFont(name);
        p.setPen(c.soft);
        p.drawText(QRectF(box.left(), box.top(), box.width(), 11.0), Qt::AlignCenter,
                   slot < 44.0 ? QString::number(product.order) : tr("IMD%1").arg(product.order));
        p.setFont(known ? number : name);
        p.setPen(known ? c.ink : c.soft);
        p.drawText(QRectF(box.left(), box.top() + 10.0, box.width(), 15.0), Qt::AlignCenter,
                   known ? minus(product.dbcPerTone, slot < 44.0 ? 0 : 1) : tr("noise"));
    }

    p.setPen(QPen(c.soft, 1.0, Qt::DashLine));
    p.drawLine(QPointF(f.left(), noise), QPointF(f.right(), noise));
    if (f.bottom() - noise >= 11.0) {
        QFont small = font();
        small.setPixelSize(10);
        p.setFont(small);
        p.drawText(QRectF(f.left() + 6.0, noise, f.width() - 12.0, 12.0), Qt::AlignRight | Qt::AlignVCenter,
                   tr("Noise"));
    }
}

void TxLinearitySpectrumView::paintMessage(QPainter& p, const Palette& c, const QString& text) const
{
    QFont words = font();
    words.setPixelSize(width() < 300 ? 13 : 15);
    words.setWeight(QFont::DemiBold);
    p.setFont(words);
    p.setPen(c.soft);
    p.drawText(QRectF(rect()).adjusted(14.0, 6.0, -14.0, -6.0), Qt::AlignCenter | Qt::TextWordWrap, text);
}

void TxLinearitySpectrumView::paintLive(QPainter& p, const Palette& c)
{
    if (m_run.transmitting) {
        paintRun(p, c);
    }
}

// The time until the test ends by itself, running out: large until there is
// something measured, then along the top of the picture.
void TxLinearitySpectrumView::paintRun(QPainter& p, const Palette& c) const
{
    const QString left =
        tr("%1 s").arg(static_cast<double>(std::max<qint64>(0, m_run.remainingMs)) / 1000.0, 0, 'f', 1);
    const double share = m_run.limitMs > 0
        ? std::clamp(static_cast<double>(m_run.remainingMs) / static_cast<double>(m_run.limitMs), 0.0, 1.0)
        : 0.0;
    if (!waiting()) {
        const QRectF f = plot();
        p.fillRect(QRectF(f.left(), f.top(), f.width(), 2.0), c.line);
        p.fillRect(QRectF(f.left(), f.top(), f.width() * share, 2.0), c.accent);
        QFont time = font();
        time.setPixelSize(13);
        time.setWeight(QFont::DemiBold);
        p.setFont(time);
        p.setPen(c.ink);
        p.drawText(QRectF(f.left() + 6.0, f.top() + 5.0, 60.0, 16.0), Qt::AlignLeft | Qt::AlignVCenter, left);
        return;
    }
    const QRectF area = QRectF(rect()).adjusted(16.0, 8.0, -16.0, -8.0);
    const double middle = area.center().y();
    QFont big = font();
    big.setPixelSize(std::clamp(qRound(area.height() * 0.24), 20, 40));
    big.setWeight(QFont::DemiBold);
    QFont words = font();
    words.setPixelSize(12);
    p.setFont(big);
    p.setPen(c.ink);
    p.drawText(QRectF(area.left(), middle - 52.0, area.width(), 44.0), Qt::AlignHCenter | Qt::AlignBottom, left);
    const double half = 0.5 * std::min(area.width(), 360.0);
    p.fillRect(QRectF(area.center().x() - half, middle, 2.0 * half, 4.0), c.line);
    p.fillRect(QRectF(area.center().x() - half * share, middle, 2.0 * half * share, 4.0), c.accent);
    p.setFont(words);
    p.setPen(c.soft);
    p.drawText(QRectF(area.left(), middle + 10.0, area.width(), 16.0), Qt::AlignCenter,
               tr("%1 of %2").arg(m_run.averages).arg(std::max(1, m_run.targetAverages)));
}

}  // namespace AetherSDR
