#include "EqView.h"

#include "SmartMtrStyle.h"

#include <QElapsedTimer>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <QResizeEvent>

#include <algorithm>
#include <cmath>
#include <tuple>

namespace AetherSDR {

using namespace stagelight;

// The editor canvas as the picture's hands: its geometry, gestures, menus,
// spectrum bookkeeping and bridge counters, and nothing drawn.
class LightEqCanvas final : public ClientEqEditorCanvas {
public:
    explicit LightEqCanvas(QWidget* parent)
        : ClientEqEditorCanvas(parent)
    {
        setMinimumHeight(60);
        m_peakHoldFrameMs = StageView::kFrameMs;
    }

    using ClientEqEditorCanvas::countPaint;
    using ClientEqEditorCanvas::dbToY;
    using ClientEqEditorCanvas::freqToX;
    using ClientEqEditorCanvas::xToFreq;

    [[nodiscard]] const std::vector<float>& outBins() const { return m_fftBinsDbSmoothed; }
    [[nodiscard]] const std::vector<float>& peakBins() const { return m_peakHoldDbSmoothed; }
    [[nodiscard]] bool holdsPeaks() const { return m_peakHoldFrozen; }

protected:
    void paintEvent(QPaintEvent*) override {}
};

namespace {

constexpr qint64 kFlowHoldMs = 300;
constexpr float kFloorDb = -70.0f;   // the foot of the spectra
constexpr double kStep = 2.0;        // px between points
constexpr float kFlatDb = 0.05f;

constexpr float kGridHz[] = {20.0f, 50.0f, 100.0f, 200.0f, 500.0f,
                             1000.0f, 2000.0f, 5000.0f, 10000.0f, 20000.0f};

QString hzText(float hz)
{
    return hz >= 1000.0f ? QString::number(static_cast<double>(hz) / 1000.0, 'g', 2) + QLatin1Char('k')
                         : QString::number(qRound(hz));
}

double luminance(const QColor& color)
{
    const auto linear = [](double v) {
        return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF())
        + 0.0722 * linear(color.blueF());
}

// `color`, moved toward the ink until it reads as text on `ground`.
QColor readable(const QColor& color, const QColor& ground, const QColor& ink)
{
    const double under = luminance(ground);
    for (double share = 0.0; share < 1.0; share += 0.1) {
        const QColor tried = mixed(color, ink, share);
        const double over = luminance(tried);
        if ((std::max(over, under) + 0.05) / (std::min(over, under) + 0.05) >= 4.8) {
            return tried;
        }
    }
    return ink;
}

float meanDb(const std::vector<float>& samples)
{
    double sum = 0.0;
    for (const float s : samples) {
        sum += static_cast<double>(s) * static_cast<double>(s);
    }
    return static_cast<float>(10.0 * std::log10(sum / static_cast<double>(samples.size()) + 1e-12));
}

bool isSlope(const ClientEq::BandParams& band)
{
    return band.type == ClientEq::FilterType::LowPass || band.type == ClientEq::FilterType::HighPass;
}

}  // namespace

EqView::EqView(QWidget* parent)
    : StageView(parent)
    , m_canvas(new LightEqCanvas(this))
    , m_ordered(EqLive::kSamples)
{
    setReceiving(false);
}

void EqView::setReceiving(bool receiving)
{
    StageView::setReceiving(receiving);
    if (receiving) {
        setAccessibleName(tr("What the EQ does to the received audio"));
        setToolTip(tr("The bright curve is what the EQ boosts and cuts at each frequency. Behind "
                      "it, the received audio before and after; while the EQ is off, as it is. "
                      "Drag a dot to change a band; right-click it for its type."));
    } else {
        setAccessibleName(tr("What the EQ does to your voice"));
        setToolTip(tr("The bright curve is what the EQ boosts and cuts at each frequency. Behind it, "
                      "your voice before and after; while the EQ is off, your voice as it is. Drag a dot to change a band; right-click it for "
                      "its type."));
    }
}

EqView::~EqView() = default;

ClientEqEditorCanvas* EqView::canvas() const
{
    return m_canvas;
}

void EqView::setEq(ClientEq* eq)
{
    m_eq = eq;
    m_canvas->setEq(eq);
    settle();
    invalidateStill();
}

QRectF EqView::plot() const
{
    return {0.0, kTopInset, static_cast<double>(width()),
            static_cast<double>(height() - kTopInset - ClientEqCurveWidget::kAudioBandStripPx)};
}

float EqView::ribbonDb(float hz) const
{
    if (!m_eq) {
        return 0.0f;
    }
    float sum = 0.0f;
    for (int i = 0; i < m_set.count; ++i) {
        const auto& band = m_set.bands[static_cast<std::size_t>(i)];
        if (band.enabled) {
            sum += ClientEq::bandMagnitudeDb(band, hz, m_eq->sampleRate(), m_set.family);
        }
    }
    return sum;
}

float EqView::voiceInDb(float hz) const
{
    const auto bin = static_cast<std::size_t>(std::lround(static_cast<double>(hz) / m_rate
                                                          * ClientEqFftAnalyzer::kFftSize));
    return bin < m_inBins.size() ? m_inBins[bin] : ClientEqFftAnalyzer::kFloorDb;
}

float EqView::voiceOutDb(float hz) const
{
    const auto bin = static_cast<std::size_t>(std::lround(static_cast<double>(hz) / m_rate
                                                          * ClientEqFftAnalyzer::kFftSize));
    return bin < m_canvas->outBins().size() ? m_canvas->outBins()[bin]
                                            : ClientEqFftAnalyzer::kFloorDb;
}

// ── Readings ────────────────────────────────────────────────────────────

void EqView::offerVoice(const std::vector<float>& samples, double rate)
{
    if (!isRunning() && samples.size() == m_ordered.size() && rate > 0.0) {
        m_offeredRate = rate;
        m_ordered = samples;
        m_offered = true;
    }
}

bool EqView::advanceWhileOff(qint64 nowMs)
{
    if (m_offered) {
        m_offered = false;
        m_flowMs = nowMs;
    } else if (!isHearing() || nowMs - m_flowMs > kFlowHoldMs) {
        return false;
    }
    if (!isHearing() && !sounds(m_ordered, kFloorDb)) {
        return false;
    }
    m_rate = m_offeredRate;
    m_inDb = m_outDb = meanDb(m_ordered);
    m_out.update(m_ordered.data(), static_cast<int>(m_ordered.size()));
    m_canvas->setFftBinsDb(m_out.magnitudesDb(), m_rate);
    return showsVoice();
}

// Something still stands above the foot of the picture.
bool EqView::showsVoice() const
{
    const auto shows = [](const std::vector<float>& bins) {
        return std::any_of(bins.begin(), bins.end(), [](float db) { return db > kFloorDb; });
    };
    return shows(m_inBins) || shows(m_canvas->outBins())
        || (isRunning() && !m_canvas->holdsPeaks() && shows(m_canvas->peakBins()));
}

bool EqView::advance(qint64 nowMs)
{
    if (!isRunning()) {
        return advanceWhileOff(nowMs);
    }
    EqLive live;
    if (!m_eq || !m_eq->readLive(live)) {
        return isHearing();
    }
    if (live.frames != m_frames) {
        m_frames = live.frames;
        m_flowMs = nowMs;
    } else if (nowMs - m_flowMs > kFlowHoldMs) {
        return false;
    }
    // Nothing is analyzed at rest. The spectra then start at the first sound
    // and not on their way up from the silence.
    if (!isHearing() && !sounds(live.input, kFloorDb) && !sounds(live.output, kFloorDb)) {
        return false;
    }
    m_rate = live.rate;  // a KiwiSDR's is not the stage's own
    const auto take = [&](const std::array<float, EqLive::kSamples>& ring) {
        const auto start = static_cast<std::ptrdiff_t>(live.frames % EqLive::kSamples);
        std::rotate_copy(ring.begin(), ring.begin() + start, ring.end(), m_ordered.begin());
        return meanDb(m_ordered);
    };
    m_inDb = take(live.input);
    m_in.update(m_ordered.data(), EqLive::kSamples);
    m_outDb = take(live.output);
    m_out.update(m_ordered.data(), EqLive::kSamples);
    m_inBins = ClientEqCurveWidget::applyFractionalOctaveSmoothing(
        m_in.magnitudesDb(), m_rate, m_canvas->smoothingOctaveFraction());
    m_canvas->setFftBinsDb(m_out.magnitudesDb(), m_rate);

    return showsVoice();
}

void EqView::settle()
{
    m_in.reset();
    m_out.reset();
    m_inBins.clear();
    m_offered = false;
    m_inDb = m_outDb = -120.0f;
    // Peaks that are held stay until they are released or the page is left.
    if (isVisible() && m_canvas->holdsPeaks() && !m_canvas->peakBins().empty()) {
        const std::vector<float> silent(m_canvas->peakBins().size(), ClientEqFftAnalyzer::kFloorDb);
        m_canvas->setFftBinsDb(silent, m_rate);
    } else {
        m_canvas->setFftBinsDb({}, m_rate);
    }
}

bool EqView::takeSettingsChange()
{
    Settings now;
    if (m_eq) {
        now.count = std::clamp(m_eq->activeBandCount(), 0, ClientEq::kMaxBands);
        for (int i = 0; i < now.count; ++i) {
            now.bands[static_cast<std::size_t>(i)] = m_eq->band(i);
        }
        now.family = m_eq->filterFamily();
    }
    now.selected = m_canvas->selectedBand();
    now.filterLowHz = m_canvas->filterLowCutHz();
    now.filterHighHz = m_canvas->filterHighCutHz();
    now.reference = m_canvas->referenceCurvePreset();
    now.holdsPeaks = m_canvas->holdsPeaks();
    const auto key = [](const Settings& s) {
        return std::tie(s.count, s.family, s.selected, s.filterLowHz, s.filterHighHz, s.reference,
                        s.holdsPeaks);
    };
    const bool same = key(now) == key(m_set)
        && std::equal(now.bands.begin(), now.bands.end(), m_set.bands.begin(),
                      [](const auto& a, const auto& b) {
                          return a.freqHz == b.freqHz && a.gainDb == b.gainDb && a.q == b.q
                              && a.type == b.type && a.enabled == b.enabled
                              && a.slopeDbPerOct == b.slopeDbPerOct;
                      });
    if (same) {
        return false;
    }
    m_set = now;
    return true;
}

QString EqView::spokenState() const
{
    if (!isRunning()) {
        return !isHearing() ? tr("EQ off")
            : (isReceiving() ? tr("EQ off. Audio at %1 dB") : tr("EQ off. Voice at %1 dB")).arg(qRound(m_inDb));
    }
    // Where the voice is, from 100 Hz to 6 kHz.
    float high = 0.0f;
    float low = 0.0f;
    float highHz = 0.0f;
    float lowHz = 0.0f;
    for (float hz = 100.0f; hz <= 6000.0f; hz *= 1.03f) {
        const float db = ribbonDb(hz);
        if (db > high) {
            high = db;
            highHz = hz;
        }
        if (db < low) {
            low = db;
            lowHz = hz;
        }
    }
    const auto at = [](float hz) {
        return hz >= 1000.0f ? tr("%1 kHz").arg(static_cast<double>(hz) / 1000.0, 0, 'f', 1)
                             : tr("%1 Hz").arg(qRound(hz / 10.0f) * 10);
    };
    QStringList parts;
    if (high >= 0.1f) {
        parts << tr("Boosts up to %1 dB at %2").arg(static_cast<double>(high), 0, 'f', 1).arg(at(highHz));
    }
    if (low <= -0.1f) {
        parts << tr("Cuts up to %1 dB at %2").arg(static_cast<double>(-low), 0, 'f', 1).arg(at(lowHz));
    }
    if (parts.isEmpty()) {
        parts << tr("Flat");
    }
    parts << (isHearing() ? (isReceiving() ? tr("Audio in %1 dB, out %2 dB") : tr("Voice in %1 dB, out %2 dB"))
                                .arg(qRound(m_inDb)).arg(qRound(m_outDb))
                          : tr("No audio"));
    return parts.join(QStringLiteral(". "));
}

EqRowColors EqView::rowColors(const Palette& c)
{
    EqRowColors colors;
    for (std::size_t i = 0; i < colors.band.size(); ++i) {
        colors.band[i] = readable(ClientEqCurveWidget::bandColor(static_cast<int>(i)), c.ground, c.ink);
    }
    colors.off = c.muted;
    colors.ink = c.ink;
    colors.field = c.control;
    colors.focus = c.accent;
    colors.cell = c.control;
    colors.cellLine = c.line;
    return colors;
}

// ── Drawing ─────────────────────────────────────────────────────────────

void EqView::resizeEvent(QResizeEvent* event)
{
    StageView::resizeEvent(event);
    m_canvas->setGeometry(0, kTopInset, width(), std::max(0, height() - kTopInset));
}

void EqView::paintEvent(QPaintEvent* event)
{
    QElapsedTimer timer;
    timer.start();
    m_rebuilt = false;
    StageView::paintEvent(event);
    m_canvas->countPaint(static_cast<quint64>(timer.nsecsElapsed() / 1000), m_rebuilt);
}

void EqView::paintFrequencies(QPainter& p, const Palette& c) const
{
    const QRectF field = plot();
    for (const float hz : kGridHz) {
        const double x = static_cast<double>(m_canvas->freqToX(hz));
        p.setPen(QPen(withAlpha(c.line, 0.8), 1.0));
        p.drawLine(QPointF(x, field.top() + 4.0), QPointF(x, field.bottom()));
    }
    for (const float db : {-12.0f, -6.0f, 0.0f, 6.0f, 12.0f}) {
        const double y = field.top() + static_cast<double>(m_canvas->dbToY(db));
        p.setPen(QPen(withAlpha(db == 0.0f ? c.lineHi : c.line, db == 0.0f ? 1.0 : 0.6), 1.0));
        p.drawLine(QPointF(0.0, y), QPointF(field.right(), y));
    }

    QFont small = font();
    small.setPixelSize(9);
    p.setFont(small);
    const QFontMetricsF metrics(small);

    // What the radio's filter lets through, and where it ends.
    const auto edge = [&](int hz) { return static_cast<double>(m_canvas->freqToX(static_cast<float>(hz))); };
    const double from = m_set.filterLowHz > 0 ? edge(m_set.filterLowHz) : 0.0;
    const double to = m_set.filterHighHz > 0 ? edge(m_set.filterHighHz) : field.right();
    p.setPen(Qt::NoPen);
    p.setBrush(withAlpha(c.ground, 0.55));
    if (from > 0.0) {
        p.drawRect(QRectF(0.0, field.top(), from, field.height()));
    }
    if (to < field.right()) {
        p.drawRect(QRectF(to, field.top(), field.right() - to, field.height()));
    }
    p.setPen(QPen(isRunning() ? c.soft : c.muted, 1.0, Qt::DashLine));
    if (m_set.filterLowHz > 0) {
        p.drawLine(QPointF(from, field.top()), QPointF(from, field.bottom()));
    }
    if (m_set.filterHighHz > 0) {
        p.drawLine(QPointF(to, field.top()), QPointF(to, field.bottom()));
        const QString text = isReceiving() ? tr("RX filter") : tr("TX filter");
        const double wide = metrics.horizontalAdvance(text);
        const bool right = to + wide + 8.0 < field.right();
        p.setPen(isRunning() ? c.soft : c.muted);
        p.drawText(QPointF(right ? to + 4.0 : to - wide - 4.0, field.top() + 12.0), text);
    }

    // The band plan: which modes carry what.
    struct Part { float low, high; QRgb color; const char* name; };
    static constexpr Part kParts[] = {
        {20.0f, 100.0f, 0xff3060ffu, "E-SSB"},
        {100.0f, 3000.0f, 0xffff8000u, "SSB"},
        {3000.0f, 6000.0f, 0xff3060ffu, "E-SSB"},
        {6000.0f, 20000.0f, 0xffc03030u, "AM / FM"},
    };
    small.setWeight(QFont::DemiBold);
    p.setFont(small);
    for (const Part& part : kParts) {
        const double x = static_cast<double>(m_canvas->freqToX(part.low));
        const QRectF cell(x + 0.5, field.bottom() + 2.0,
                          static_cast<double>(m_canvas->freqToX(part.high)) - x - 1.0,
                          ClientEqCurveWidget::kAudioBandStripPx - 2.0);
        p.setPen(Qt::NoPen);
        p.setBrush(mixed(c.ground, QColor(part.color), isRunning() ? 0.24 : 0.10));
        p.drawRoundedRect(cell, 2.0, 2.0);
        p.setPen(isRunning() ? c.soft : c.muted);
        p.drawText(cell, Qt::AlignCenter, QLatin1String(part.name));
    }
}

void EqView::paintRibbon(QPainter& p, const Palette& c) const
{
    const QRectF field = plot();
    const bool lit = isRunning();
    p.save();
    p.setClipRect(field);

    // The reference curve, if one is chosen, by its name.
    const QList<QPointF> reference = ClientEqCurveWidget::referenceCurve(m_set.reference);
    if (!reference.isEmpty()) {
        QPolygonF line;
        QPointF top(0.0, field.bottom());
        for (const QPointF& point : reference) {
            const QPointF at(static_cast<double>(m_canvas->freqToX(static_cast<float>(point.x()))),
                             field.top() + static_cast<double>(m_canvas->dbToY(static_cast<float>(point.y()))));
            line << at;
            if (at.y() < top.y()) {
                top = at;
            }
        }
        p.setPen(QPen(lit ? c.soft : c.muted, 1.4, Qt::DotLine));
        p.setBrush(Qt::NoBrush);
        p.drawPolyline(line);
        QFont small = font();
        small.setPixelSize(10);
        p.setFont(small);
        p.drawText(QRectF(top.x() - 60.0, std::max(field.top() + 2.0, top.y() - 17.0), 120.0, 13.0),
                   Qt::AlignCenter, m_set.reference);
    }

    // The bands' shares, point by point.
    const int points = static_cast<int>(field.width() / kStep) + 2;
    QPolygonF curve;
    std::array<QPolygonF, ClientEq::kMaxBands> own;
    std::vector<QColor> colors;
    std::array<QColor, ClientEq::kMaxBands> ink;
    for (std::size_t i = 0; i < ink.size(); ++i) {
        ink[i] = readable(ClientEqCurveWidget::bandColor(static_cast<int>(i)), c.ground, c.ink);
    }
    const double rate = m_eq ? m_eq->sampleRate() : 48000.0;
    const auto y = [&](float db) { return field.top() + static_cast<double>(m_canvas->dbToY(db)); };
    for (int n = 0; n < points; ++n) {
        const double x = std::min(n * kStep, field.right());
        const float hz = m_canvas->xToFreq(static_cast<float>(x));
        float sum = 0.0f;
        double weight = 1e-6;
        double red = weight * c.bright.redF();
        double green = weight * c.bright.greenF();
        double blue = weight * c.bright.blueF();
        for (int i = 0; i < m_set.count; ++i) {
            const auto slot = static_cast<std::size_t>(i);
            if (!m_set.bands[slot].enabled) {
                continue;
            }
            const float db = ClientEq::bandMagnitudeDb(m_set.bands[slot], hz, rate, m_set.family);
            sum += db;
            own[slot] << QPointF(x, y(db));
            const double share = std::min(18.0, std::abs(static_cast<double>(db)));
            weight += share;
            red += share * ink[slot].redF();
            green += share * ink[slot].greenF();
            blue += share * ink[slot].blueF();
        }
        curve << QPointF(x, y(sum));
        colors.push_back(QColor::fromRgbF(static_cast<float>(red / weight), static_cast<float>(green / weight),
                                          static_cast<float>(blue / weight)));
    }

    const auto brush = [&](double alpha, double toInk) {
        QLinearGradient g(0.0, 0.0, std::max(1.0, field.right()), 0.0);
        const std::size_t step = std::max<std::size_t>(1, colors.size() / 48);
        for (std::size_t n = 0; n < colors.size(); n += step) {
            g.setColorAt(std::min(1.0, static_cast<double>(n) * kStep / field.right()),
                         withAlpha(lit ? mixed(colors[n], c.hot, toInk) : c.muted, alpha));
        }
        return g;
    };
    QPolygonF ribbon = curve;
    ribbon << QPointF(field.right(), y(0.0f)) << QPointF(0.0, y(0.0f));
    p.setPen(Qt::NoPen);
    // What is boosted shines; what is cut away is fainter.
    for (const bool boost : {true, false}) {
        p.save();
        p.setClipRect(boost ? QRectF(field.topLeft(), QPointF(field.right(), y(0.0f)))
                            : QRectF(QPointF(0.0, y(0.0f)), field.bottomRight()),
                      Qt::IntersectClip);
        p.setBrush(brush(!lit ? 0.12 : boost ? 0.50 : 0.24, 0.0));
        p.drawPolygon(ribbon);
        p.restore();
    }

    int working = 0;
    for (int i = 0; i < m_set.count; ++i) {
        const auto& band = m_set.bands[static_cast<std::size_t>(i)];
        working += band.enabled && (isSlope(band) || std::abs(band.gainDb) > kFlatDb) ? 1 : 0;
    }
    if (working > 1 && lit) {
        p.setBrush(Qt::NoBrush);
        for (int i = 0; i < m_set.count; ++i) {
            const auto slot = static_cast<std::size_t>(i);
            if (!own[slot].isEmpty()) {
                p.setPen(QPen(withAlpha(ink[slot], 0.45), 1.0));
                p.drawPolyline(own[slot]);
            }
        }
    }
    drawLight(p, curve, brush(1.0, lit ? 0.45 : 0.0),
              lit ? withAlpha(c.bright, 0.30) : withAlpha(c.muted, 0.0), 2.4, 1.0);
    p.restore();
}

void EqView::paintNodes(QPainter& p, const Palette& c) const
{
    const QRectF field = plot();
    QFont small = font();
    small.setPixelSize(9);
    p.setFont(small);
    p.setPen(isRunning() ? c.soft : c.muted);
    const QFontMetricsF metrics(small);
    for (const float hz : kGridHz) {
        const QString text = hzText(hz);
        const double wide = metrics.horizontalAdvance(text);
        const double x = std::clamp(static_cast<double>(m_canvas->freqToX(hz)) - 0.5 * wide, 3.0,
                                    field.right() - wide - 3.0);
        p.drawText(QPointF(x, field.bottom() - 4.0), text);
    }
    for (int i = 0; i < m_set.count; ++i) {
        const auto& band = m_set.bands[static_cast<std::size_t>(i)];
        const bool selected = i == m_set.selected;
        const QPointF at(static_cast<double>(m_canvas->freqToX(band.freqHz)),
                         field.top() + static_cast<double>(m_canvas->dbToY(isSlope(band) ? 0.0f : band.gainDb)));
        const QColor color = readable(ClientEqCurveWidget::bandColor(i), c.ground, c.ink);
        const bool lit = isRunning() && band.enabled;
        if (selected) {
            QLinearGradient beam(0.0, field.top(), 0.0, field.bottom());
            beam.setColorAt(0.0, withAlpha(color, 0.0));
            beam.setColorAt(0.5, withAlpha(color, 0.30));
            beam.setColorAt(1.0, withAlpha(color, 0.0));
            p.setPen(Qt::NoPen);
            p.setBrush(beam);
            p.drawRect(QRectF(at.x() - 8.0, field.top(), 16.0, field.height()));
        }
        if (lit) {
            QRadialGradient halo(at, 13.0);
            halo.setColorAt(0.0, withAlpha(color, 0.60));
            halo.setColorAt(1.0, withAlpha(color, 0.0));
            p.setPen(Qt::NoPen);
            p.setBrush(halo);
            p.drawEllipse(at, 13.0, 13.0);
            p.setBrush(c.ground);
            p.drawEllipse(at, 6.5, 6.5);
            p.setBrush(color);
            p.drawEllipse(at, 4.8, 4.8);
        } else {
            p.setPen(QPen(c.muted, 1.4));
            p.setBrush(c.ground);
            p.drawEllipse(at, 4.0, 4.0);
        }
        if (selected) {
            p.setPen(QPen(c.ink, 1.5));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(at, 8.5, 8.5);
        }
    }
}

void EqView::paintStill(QPainter& p, const Palette& c)
{
    m_rebuilt = true;
    const QRectF field = plot();
    if (field.height() < 4.0) {
        return;
    }
    drawField(p, c, field, {field.center().x(), field.bottom()});
    paintFrequencies(p, c);
    const QRectF keys(0.0, 0.0, static_cast<double>(width()), kTopInset - 3.0);
    if (!isRunning()) {
        const QString name = isReceiving() ? tr("Audio") : tr("Voice");
        const Key voice{name, name, c.muted, 1.0};
        if (m_set.holdsPeaks) {
            drawKeys(p, c, keys, {voice, {tr("Peaks"), tr("Peaks"), c.muted, 1.0}});
        } else {
            drawKeys(p, c, keys, {voice});
        }
    } else {
        // The key's strokes are the lines' own: thin before, bold after.
        drawKeys(p, c, keys,
                 {{tr("EQ curve"), tr("EQ"), c.ink, 3.0},
                  {isReceiving() ? tr("Audio in") : tr("Voice in"), tr("In"), c.accent, 1.0},
                  {isReceiving() ? tr("Audio out") : tr("Voice out"), tr("Out"), c.bright, 2.4},
                  {tr("Peaks"), tr("Peaks"), c.peak, 1.0}});
    }

    const qreal dpr = devicePixelRatioF();
    m_front = QPixmap((QSizeF(size()) * dpr).toSize());
    m_front.setDevicePixelRatio(dpr);
    m_front.fill(Qt::transparent);
    QPainter front(&m_front);
    front.setRenderHint(QPainter::Antialiasing);
    front.setFont(font());
    paintRibbon(front, c);
    paintNodes(front, c);
}

QPolygonF EqView::spectrum(const std::vector<float>& bins) const
{
    QPolygonF line;
    if (bins.size() < 3) {
        return line;
    }
    const QRectF field = plot();
    const double perHz = ClientEqFftAnalyzer::kFftSize / m_rate;
    const auto last = static_cast<double>(bins.size() - 1);
    const auto y = [&](float db) {
        return field.bottom() - static_cast<double>(std::clamp((db - kFloorDb) / -kFloorDb, 0.0f, 1.0f))
            * field.height();
    };
    // The loudest bin under each step; between bins, where they are wider
    // apart than the steps, on the line from one to the next.
    double before = static_cast<double>(m_canvas->xToFreq(0.0f)) * perHz;
    for (double x = 0.0; x <= field.right(); x += kStep) {
        const double bin = static_cast<double>(m_canvas->xToFreq(static_cast<float>(x + kStep))) * perHz;
        if (bin >= last) {
            break;
        }
        const auto low = static_cast<std::size_t>(before);
        const auto high = static_cast<std::size_t>(bin);
        float db;
        if (high <= low + 1) {
            const auto part = static_cast<float>(before - static_cast<double>(low));
            db = bins[low] + part * (bins[low + 1] - bins[low]);
        } else {
            db = *std::max_element(bins.begin() + static_cast<std::ptrdiff_t>(low + 1),
                                   bins.begin() + static_cast<std::ptrdiff_t>(high + 1));
        }
        line << QPointF(x, y(db));
        before = bin;
    }
    return line;
}

void EqView::paintLive(QPainter& p, const Palette& c)
{
    const QRectF field = plot();
    if (field.height() < 4.0) {
        return;
    }
    const auto body = [&](QPolygonF line, const QColor& color, double alpha) {
        if (line.isEmpty()) {
            return;
        }
        line << QPointF(line.last().x(), field.bottom()) << QPointF(line.first().x(), field.bottom());
        QLinearGradient fill(0.0, field.top(), 0.0, field.bottom());
        fill.setColorAt(0.0, withAlpha(color, alpha));
        fill.setColorAt(1.0, withAlpha(color, 0.15 * alpha));
        p.setPen(Qt::NoPen);
        p.setBrush(fill);
        p.drawPolygon(line);
    };
    const QPolygonF in = spectrum(m_inBins);
    const QPolygonF out = spectrum(m_canvas->outBins());
    const QColor after = isRunning() ? c.bright : c.muted;
    body(out, after, 0.42);
    p.setBrush(Qt::NoBrush);
    if (isRunning() || m_set.holdsPeaks) {
        p.setPen(QPen(isRunning() ? c.peak : c.muted, 0.0));
        p.drawPolyline(spectrum(m_canvas->peakBins()));
    }
    p.setPen(QPen(c.accent, 0.0));
    p.drawPolyline(in);
    p.setPen(QPen(after, isRunning() ? 1.4 : 1.0));
    p.drawPolyline(out);
    p.drawPixmap(0, 0, m_front);
}

// ── Output fader ────────────────────────────────────────────────────────

void LightEqOutputFader::paintEvent(QPaintEvent*)
{
    using namespace SmartMtrUnits;
    const Palette c = paletteFor(this);
    const QRectF hole = holeRect();
    const auto x = [&](double units) { return hole.left() + units * hole.width() / kHoleW; };
    m_stripOrigin = static_cast<int>(x(kScaleMin));
    m_stripLength = std::max(1, static_cast<int>(x(kScaleMax) - x(kScaleMin)));

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const double y = hole.center().y();
    const double left = x(kScaleMin);
    const double right = x(kScaleMax);

    QFont small = font();
    small.setPixelSize(9);
    p.setFont(small);
    for (const int db : {-60, -50, -40, -30, -20, -12, -6, 0, 6, 12}) {
        const double at = x(posUnitsForDb(db));
        p.setPen(QPen(db > 0 ? withAlpha(c.danger, 0.7) : c.lineHi, 1.0));
        p.drawLine(QPointF(at, y - 9.0), QPointF(at, y - 5.0));
        p.setPen(db > 0 ? c.danger : c.muted);
        p.drawText(QRectF(at - 16.0, y - 21.0, 32.0, 11.0), Qt::AlignCenter,
                   db > 0 ? QStringLiteral("+%1").arg(db) : QString::number(db));
    }

    p.setPen(QPen(c.lineHi, 4.0, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(QPointF(left, y), QPointF(right, y));
    const double level = x(posUnitsForDb(static_cast<double>(m_smoothedPeak)));
    if (level > left + 0.5) {
        p.setPen(QPen(withAlpha(c.bright, 0.22), 10.0, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(left, y), QPointF(level, y));
        p.setPen(QPen(c.bright, 4.0, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(left, y), QPointF(level, y));
    }
    if (m_extremes.hasData() && m_smoothedPeak > kMeterMinDb) {
        const double peak = x(m_extremes.maxPosUnits());
        p.setPen(QPen(c.peak, 2.0));
        p.drawLine(QPointF(peak, y - 5.0), QPointF(peak, y + 5.0));
    }

    if (!m_gainControl) {
        return;
    }
    const auto gainX = [&](double db) {
        return m_stripOrigin + (std::clamp(db, double(kGainMinDb), double(kGainMaxDb)) - double(kGainMinDb))
            / double(kGainMaxDb - kGainMinDb) * m_stripLength;
    };
    // Where the handle stands at 0 dB.
    p.setPen(QPen(c.soft, 1.4));
    p.drawLine(QPointF(gainX(0.0), y + 7.0), QPointF(gainX(0.0), y + 11.0));
    const double at = gainX(20.0 * std::log10(std::max(static_cast<double>(m_gain), 1e-6)));
    QRadialGradient glow(QPointF(at, y), 14.0);
    glow.setColorAt(0.0, withAlpha(c.accent, 0.45));
    glow.setColorAt(1.0, withAlpha(c.accent, 0.0));
    p.setPen(Qt::NoPen);
    p.setBrush(glow);
    p.drawEllipse(QPointF(at, y), 14.0, 14.0);
    p.setPen(QPen(c.accent, 1.4));
    p.setBrush(c.hot);
    p.drawRoundedRect(QRectF(at - 3.0, y - 8.0, 6.0, 16.0), 3.0, 3.0);
}

}  // namespace AetherSDR
