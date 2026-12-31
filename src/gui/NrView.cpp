#include "NrView.h"

#include "ClientEqCurveWidget.h"

#include <QHideEvent>
#include <QLinearGradient>
#include <QPainter>
#include <QShowEvent>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

using namespace stagelight;

namespace {

constexpr qint64 kFlowHoldMs = 300;
constexpr qint64 kNoiseMs = 4000;     // the noise is looked for in this much audio
constexpr qint64 kReadingMs = 400;
constexpr float kSpanDb = 60.0f;      // from the field's foot to its top
constexpr float kQuietestDb = -95.0f; // nothing below this is looked at
constexpr float kMostDb = 40.0f;      // a larger reduction is silence
constexpr int kOctaveShare = 12;      // the spectra are smoothed over 1/12 octave
constexpr double kLowHz = 60.0;
constexpr double kStep = 2.0;         // px between points
constexpr double kBottomInset = 14.0; // the frequencies, under the field

constexpr float kGridHz[] = {100.0f, 200.0f, 500.0f, 1000.0f, 2000.0f, 3000.0f, 5000.0f, 10000.0f};

QString hzText(float hz)
{
    return hz >= 1000.0f ? QString::number(qRound(hz / 1000.0f)) + QLatin1Char('k')
                         : QString::number(qRound(hz));
}

QString nameOf(NrMethod method)
{
    switch (method) {
    case NrMethod::Nr2:  return QStringLiteral("NR2");
    case NrMethod::Nr4:  return QStringLiteral("NR4");
    case NrMethod::Mnr:  return QStringLiteral("MNR");
    case NrMethod::Dfnr: return QStringLiteral("DFNR");
    case NrMethod::Rn2:  return QStringLiteral("RN2");
    case NrMethod::Bnr:  return QStringLiteral("BNR");
    case NrMethod::Nnr:  return QStringLiteral("NNR");
    case NrMethod::None: break;
    }
    return {};
}

float meanDb(std::span<const float> samples)
{
    double sum = 0.0;
    for (const float s : samples) {
        sum += static_cast<double>(s) * static_cast<double>(s);
    }
    return static_cast<float>(10.0 * std::log10(sum / static_cast<double>(samples.size()) + 1e-12));
}

}  // namespace

NrView::NrView(QWidget* parent)
    : StageView(parent)
{
    setObjectName(QStringLiteral("aetherNrPicture"));
    setAccessibleName(tr("What noise reduction does to the received audio"));
    setToolTip(tr("The received audio before and after noise reduction. What lies between the two "
                  "is what was removed. Each line across is 10 dB."));
}

NrView::~NrView()
{
    watch(false);
}

void NrView::setTap(NrTap* tap)
{
    watch(false);
    m_tap = tap;
    watch(isVisible());
}

void NrView::watch(bool on)
{
    if (!m_tap || on == m_watching) {
        return;
    }
    m_watching = on;
    if (on) {
        m_tap->watch();
    } else {
        m_tap->unwatch();
    }
}

void NrView::showEvent(QShowEvent* event)
{
    watch(true);
    // What the tap still holds is from the last time someone looked.
    NrLive live;
    if (m_tap && m_tap->read(live)) {
        m_blocks = live.blocks;
    }
    m_flowMs = -kFlowHoldMs - 1;
    StageView::showEvent(event);
}

void NrView::hideEvent(QHideEvent* event)
{
    watch(false);
    StageView::hideEvent(event);
}

void NrView::setFilterEdges(int lowHz, int highHz)
{
    if (lowHz == m_lowHz && highHz == m_highHz) {
        return;
    }
    m_lowHz = lowHz;
    m_highHz = highHz;
    m_edgesChanged = true;
    syncSettings();
}

bool NrView::takeSettingsChange()
{
    return std::exchange(m_edgesChanged, false);
}

// ── Readings ────────────────────────────────────────────────────────────

bool NrView::advance(qint64 nowMs)
{
    NrLive live;
    if (!m_tap || !m_tap->read(live)) {
        return isHearing() && nowMs - m_flowMs <= kFlowHoldMs;
    }
    if (live.blocks != m_blocks) {
        m_blocks = live.blocks;
        m_flowMs = nowMs;
    } else {
        // The last block again: the audio has stopped, or comes slower than
        // the picture.
        return isHearing() && nowMs - m_flowMs <= kFlowHoldMs;
    }
    if (!isHearing() && !sounds(live.before, kQuietestDb)) {
        return false;
    }
    if (live.method != m_method || live.rate != static_cast<std::uint32_t>(m_rate)) {
        settle();
        m_method = live.method;
        m_rate = live.rate;
    }
    const auto spectrumOf = [&](ClientEqFftAnalyzer& fft, const auto& samples) {
        fft.update(samples.data(), NrLive::kSamples);
        return ClientEqCurveWidget::applyFractionalOctaveSmoothing(fft.magnitudesDb(), m_rate,
                                                                   kOctaveShare);
    };
    const bool first = m_before.empty();
    m_before = spectrumOf(m_beforeFft, live.before);
    m_after = m_method == NrMethod::None ? std::vector<float>{} : spectrumOf(m_afterFft, live.after);

    // The loudest part of the input stays near the field's top.
    const float loudest = *std::ranges::max_element(m_before);
    const float top = std::clamp(loudest + 6.0f, kQuietestDb + kSpanDb, 6.0f);
    m_topDb = first ? top : toward(m_topDb, top, 0.30f, 0.012f);

    measureNoise(nowMs, live);
    return loudest > kQuietestDb;
}

void NrView::measureNoise(qint64 nowMs, const NrLive& live)
{
    if (m_method == NrMethod::None) {
        return;
    }
    m_levels.push_back({nowMs, meanDb(live.before), meanDb(live.after)});
    while (nowMs - m_levels.front().ms > kNoiseMs) {
        m_levels.pop_front();
    }
    if (nowMs - m_levels.front().ms < kNoiseMs / 4) {
        return;
    }
    // The quieter moments are the noise between the words.
    const auto quiet = [this](float Level::*side) {
        std::vector<float> levels;
        levels.reserve(m_levels.size());
        for (const Level& level : m_levels) {
            levels.push_back(level.*side);
        }
        const auto nth = levels.begin() + static_cast<std::ptrdiff_t>(levels.size() / 5);
        std::ranges::nth_element(levels, nth);
        return *nth;
    };
    const float before = quiet(&Level::before);
    if (before < kQuietestDb) {
        return;
    }
    m_lessDb = std::clamp(before - quiet(&Level::after), 0.0f, kMostDb);
    if (m_shownDb < 0.0f || nowMs - m_shownMs >= kReadingMs) {
        m_shownDb = m_lessDb;
        m_shownMs = nowMs;
    }
}

void NrView::settle()
{
    m_beforeFft.reset();
    m_afterFft.reset();
    m_before.clear();
    m_after.clear();
    m_levels.clear();
    m_method = NrMethod::None;
    m_lessDb = m_shownDb = -1.0f;
}

QString NrView::spokenState() const
{
    if (!isRunning()) {
        return tr("Noise reduction off");
    }
    if (!isHearing()) {
        return tr("No audio");
    }
    if (m_shownDb < 0.0f) {
        return nameOf(m_method);
    }
    return tr("%1. %2 dB less noise").arg(nameOf(m_method)).arg(qRound(m_shownDb));
}

// ── Drawing ─────────────────────────────────────────────────────────────

QRectF NrView::plot() const
{
    return {0.0, kTopInset, static_cast<double>(width()), std::max(0.0, height() - kTopInset - kBottomInset)};
}

// Far enough to see the filter's edge, and no farther.
double NrView::topHz() const
{
    return std::clamp(1.35 * m_highHz, 4000.0, 12000.0);
}

double NrView::xOf(double hz) const
{
    return plot().width() * std::log(std::max(hz, 1.0) / kLowHz) / std::log(topHz() / kLowHz);
}

float NrView::at(const std::vector<float>& bins, float hz) const
{
    const auto bin = static_cast<std::size_t>(
        std::lround(static_cast<double>(hz) / m_rate * ClientEqFftAnalyzer::kFftSize));
    return bin < bins.size() ? bins[bin] : ClientEqFftAnalyzer::kFloorDb;
}

QPolygonF NrView::spectrum(const std::vector<float>& bins) const
{
    QPolygonF line;
    const QRectF field = plot();
    if (bins.size() < 3 || field.width() < kStep) {
        return line;
    }
    const auto last = static_cast<double>(bins.size() - 2);
    const double octaves = std::log(topHz() / kLowHz);
    for (double x = 0.0; x <= field.right() + kStep; x += kStep) {
        const double hz = kLowHz * std::exp(octaves * x / field.width());
        const double bin = hz / m_rate * ClientEqFftAnalyzer::kFftSize;
        if (bin > last) {
            break;
        }
        const auto low = static_cast<std::size_t>(bin);
        const auto part = static_cast<float>(bin - static_cast<double>(low));
        const float db = bins[low] + part * (bins[low + 1] - bins[low]);
        const float height = std::clamp((db - m_topDb + kSpanDb) / kSpanDb, 0.0f, 1.0f);
        line << QPointF(x, field.bottom() - static_cast<double>(height) * field.height());
    }
    return line;
}

void NrView::paintStill(QPainter& p, const Palette& c)
{
    const QRectF field = plot();
    if (field.height() < 4.0) {
        return;
    }
    drawField(p, c, field, {field.center().x(), field.bottom()});
    for (int i = 1; i < 6; ++i) {
        const double y = field.top() + field.height() * i / 6.0;
        p.setPen(QPen(withAlpha(c.line, 0.6), 1.0));
        p.drawLine(QPointF(0.0, y), QPointF(field.right(), y));
    }
    for (const float hz : kGridHz) {
        const double x = xOf(static_cast<double>(hz));
        p.setPen(QPen(withAlpha(c.line, 0.8), 1.0));
        p.drawLine(QPointF(x, field.top() + 4.0), QPointF(x, field.bottom()));
    }

    // What the receive filter lets through.
    p.setPen(Qt::NoPen);
    p.setBrush(withAlpha(c.ground, 0.55));
    const double from = std::clamp(xOf(m_lowHz), 0.0, field.right());
    const double to = m_highHz > 0 ? std::clamp(xOf(m_highHz), 0.0, field.right()) : field.right();
    if (from > 0.0) {
        p.drawRect(QRectF(0.0, field.top(), from, field.height()));
    }
    if (to < field.right()) {
        p.drawRect(QRectF(to, field.top(), field.right() - to, field.height()));
    }
    p.setPen(QPen(isRunning() ? c.soft : c.muted, 1.0, Qt::DashLine));
    for (const double x : {from, to}) {
        if (x > 0.0 && x < field.right()) {
            p.drawLine(QPointF(x, field.top()), QPointF(x, field.bottom()));
        }
    }

    QFont small = font();
    small.setPixelSize(9);
    p.setFont(small);
    const QFontMetricsF metrics(small);
    double taken = 0.0;
    for (const float hz : kGridHz) {
        const double x = xOf(static_cast<double>(hz));
        if (x > field.right() - 2.0) {
            break;
        }
        const QString text = hzText(hz);
        const double wide = metrics.horizontalAdvance(text);
        const double left = std::min(x - 0.5 * wide, field.right() - wide - 3.0);
        if (left > taken) {
            p.setPen(isRunning() ? c.soft : c.muted);
            p.drawText(QPointF(left, field.bottom() + 11.0), text);
            taken = left + wide + 6.0;
        }
    }

    const QRectF keys(0.0, 0.0, static_cast<double>(width()), kTopInset - 3.0);
    if (isRunning()) {
        drawKeys(p, c, keys,
                 {{tr("Before"), tr("Before"), c.accent, 1.4},
                  {tr("After"), tr("After"), c.bright, 2.4},
                  {tr("Removed"), tr("Removed"), mixed(c.ground, c.accent, 0.42), 7.0}});
    } else {
        drawKeys(p, c, keys, {{tr("Received audio"), tr("Audio"), c.muted, 1.4}});
    }
}

void NrView::paintLive(QPainter& p, const Palette& c)
{
    const QRectF field = plot();
    if (field.height() < 4.0) {
        return;
    }
    const QPolygonF before = spectrum(m_before);
    const QPolygonF after = spectrum(m_after);
    const auto body = [&](QPolygonF line, const QColor& high, const QColor& low) {
        if (line.isEmpty()) {
            return;
        }
        line << QPointF(line.last().x(), field.bottom()) << QPointF(line.first().x(), field.bottom());
        QLinearGradient fill(0.0, field.top(), 0.0, field.bottom());
        fill.setColorAt(0.0, high);
        fill.setColorAt(1.0, low);
        p.setPen(Qt::NoPen);
        p.setBrush(fill);
        p.drawPolygon(line);
    };
    p.save();
    p.setClipRect(field);
    if (!isRunning() || after.isEmpty()) {
        const QColor quiet = isRunning() ? c.accent : c.muted;
        body(before, withAlpha(quiet, 0.30), withAlpha(quiet, 0.06));
        drawTrace(p, before, quiet, 1.4);
    } else {
        body(before, withAlpha(c.accent, 0.55), withAlpha(c.accent, 0.22));
        // Opaque, so that the light above it is what was removed.
        body(after, mixed(c.ground, c.bright, 0.46), mixed(c.ground, c.bright, 0.10));
        drawTrace(p, before, c.accent, 1.4);
        drawTrace(p, after, c.bright, 2.0);
    }
    p.restore();

    if (isRunning() && m_shownDb >= 0.0f && field.height() >= 90.0) {
        const bool most = m_shownDb >= kMostDb - 0.5f;
        const QString number = QString::number(qRound(m_shownDb)) + (most ? QStringLiteral("+") : QString());
        // On the side where a voice is weakest, clear of the filter's edge.
        const double left = std::clamp(xOf(m_lowHz), 0.0, 0.3 * field.width()) + 10.0;
        drawNumeral(p, c, QRectF(left, field.top() + 10.0, 84.0, 44.0), number,
                    tr("dB"), tr("less noise"));
    }
}

}  // namespace AetherSDR
