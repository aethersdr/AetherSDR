#include "TubeView.h"

#include "MeterSmoother.h"

#include <QLinearGradient>
#include <QPainter>
#include <QVarLengthArray>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

namespace AetherSDR {

using namespace stagelight;

namespace {

constexpr float kVoicePeak = 0.0018f;  // -55 dBFS: above this is audio to show
constexpr qint64 kVoiceHoldMs = 250;
constexpr double kWaveMs = 12.0;       // what the waveform shows
constexpr float kFaintestDb = -60.0f;  // the harmonics' scale ends here

double dbToLin(double db)
{
    return std::pow(10.0, db / 20.0);
}

}  // namespace

TubeView::TubeView(QWidget* parent)
    : StageView(parent)
    , m_live(std::make_unique<TubeLive>())
{
    setMinimumSize(230, 140);
    m_harmonics.fill(kFaintestDb);
}

void TubeView::setTube(ClientTube* tube)
{
    m_tube = tube;
    takeSettingsChange();
    m_driveDb = m_shownDb = static_cast<float>(setDriveDb());
    invalidateStill();
}

// ── The curve ───────────────────────────────────────────────────────────

double TubeView::setDriveDb() const
{
    // No upper end: above 20 dB, Drive is the tube's own ceiling.
    return std::max(static_cast<double>(m_set.driveDb),
                    20.0 * std::log10(static_cast<double>(ClientTube::kMinDriveLin)));
}

double TubeView::outputFor(double input, double driveDb) const
{
    const double wet = static_cast<double>(ClientTube::shape(
        m_set.model, m_set.bias, static_cast<float>(input * dbToLin(driveDb))));
    const double mix = static_cast<double>(m_set.dryWet);
    return input * (1.0 - mix) + wet * mix;
}

TubeView::Harmonics TubeView::harmonicsFor(double peak, double driveDb) const
{
    constexpr int kSteps = 64;
    std::array<double, kSteps> wave;
    for (int i = 0; i < kSteps; ++i) {
        wave[static_cast<std::size_t>(i)] =
            outputFor(peak * std::sin(2.0 * std::numbers::pi * i / kSteps), driveDb);
    }
    const auto partial = [&](int order) {
        double re = 0.0;
        double im = 0.0;
        for (int i = 0; i < kSteps; ++i) {
            const double a = 2.0 * std::numbers::pi * (order * i % kSteps) / kSteps;
            re += wave[static_cast<std::size_t>(i)] * std::cos(a);
            im += wave[static_cast<std::size_t>(i)] * std::sin(a);
        }
        return std::hypot(re, im);
    };
    Harmonics db;
    db.fill(kFaintestDb);
    const double first = partial(1);
    if (first < 1e-9) {
        return db;
    }
    for (int i = 0; i < kHarmonics; ++i) {
        const double ratio = partial(kFirstHarmonic + i) / first;
        db[static_cast<std::size_t>(i)] =
            std::max(kFaintestDb, static_cast<float>(20.0 * std::log10(std::max(ratio, 1e-6))));
    }
    return db;
}

bool TubeView::takeSettingsChange()
{
    if (!m_tube) {
        return false;
    }
    const Settings now{m_tube->model(), m_tube->driveDb(), m_tube->biasAmount(), m_tube->dryWet()};
    if (now == m_set) {
        return false;
    }
    m_set = now;
    // Room for everything the curve can give, and full scale at the least.
    double highest = 1.0;
    for (int i = -20; i <= 20; ++i) {
        highest = std::max(highest, std::abs(outputFor(i / 20.0, setDriveDb())));
    }
    m_reach = highest * 1.1;
    if (!isHearing()) {
        m_driveDb = m_shownDb = static_cast<float>(setDriveDb());
    }
    return true;
}

// ── Readings ────────────────────────────────────────────────────────────

void TubeView::settle()
{
    m_lastVoiceMs = -1;
    m_level = m_light = 0.0f;
    m_driveDb = m_shownDb = static_cast<float>(setDriveDb());
    m_harmonics.fill(kFaintestDb);
}

bool TubeView::advance(qint64 nowMs)
{
    if (!m_tube) {
        return false;
    }
    float peak = 0.0f;
    if (m_tube->readLive(*m_live) && m_live->updates != m_updates) {
        m_updates = m_live->updates;
        for (const float x : m_live->input) {
            peak = std::max(peak, std::abs(x));
        }
        if (peak > kVoicePeak) {
            m_lastVoiceMs = nowMs;
            m_driveDb = toward(m_driveDb, m_live->driveDb, 0.6f, 0.3f);
        }
    }
    const bool voice = m_lastVoiceMs >= 0 && nowMs - m_lastVoiceMs <= kVoiceHoldMs;
    m_light = toward(m_light, voice ? 1.0f : 0.0f, 0.5f, 0.15f);
    m_level = toward(m_level, std::min(peak, 1.0f), 0.8f, 0.12f);
    if (nowMs - m_shownMs >= kMeterReadoutUpdateMs) {
        m_shownDb = m_driveDb;
        m_shownMs = nowMs;
    }
    const Harmonics now = harmonicsFor(static_cast<double>(m_level), static_cast<double>(m_driveDb));
    for (std::size_t i = 0; i < now.size(); ++i) {
        m_harmonics[i] = toward(m_harmonics[i], now[i], 0.6f, 0.25f);
    }
    return voice || m_light > 0.02f;
}

QString TubeView::spokenState() const
{
    if (!m_tube || !isRunning()) {
        return tr("Tube off");
    }
    if (!isHearing()) {
        return tr("No audio");
    }
    const auto strongest = std::max_element(m_harmonics.begin(), m_harmonics.end());
    const QString drive = tr("Driving at %1 dB").arg(static_cast<double>(m_shownDb), 0, 'f', 1);
    if (*strongest <= kFaintestDb + 1.0f) {
        return drive;
    }
    return drive + tr(", strongest harmonic %1 at %2 dB")
                       .arg(kFirstHarmonic + (strongest - m_harmonics.begin()))
                       .arg(static_cast<double>(*strongest), 0, 'f', 0);
}

// ── Geometry ────────────────────────────────────────────────────────────

QRectF TubeView::field() const
{
    return QRectF(rect()).adjusted(1.0, kTopInset, -1.0, -18.0);
}

QRectF TubeView::curveRect() const
{
    QRectF r = field();
    r.setWidth(r.width() * 0.60);
    return r;
}

QRectF TubeView::waveRect() const
{
    const QRectF r = field();
    return QRectF(QPointF(curveRect().right(), r.top()), r.bottomRight());
}

QRectF TubeView::harmonicRect() const
{
    // The corner under the curve that no curve reaches.
    const QRectF r = curveRect();
    return QRectF(r.center().x() + r.width() * 0.10, r.center().y() + r.height() * 0.13,
                  r.width() * 0.35, r.height() * 0.37 - 17.0);
}

double TubeView::yFor(double output) const
{
    const QRectF r = field();
    return r.center().y() - output / m_reach * r.height() / 2.0;
}

QPointF TubeView::at(double input, double output) const
{
    const QRectF r = curveRect();
    return {r.center().x() + input * r.width() / 2.0, yFor(output)};
}

QPolygonF TubeView::curve(double from, double to, double driveDb) const
{
    constexpr int kSteps = 96;
    QPolygonF points;
    points.reserve(kSteps + 1);
    for (int i = 0; i <= kSteps; ++i) {
        const double x = std::lerp(from, to, static_cast<double>(i) / kSteps);
        points << at(x, outputFor(x, driveDb));
    }
    return points;
}

// ── Painting ────────────────────────────────────────────────────────────

void TubeView::paintStill(QPainter& p, const Palette& c)
{
    const QRectF r = field();
    const QRectF xy = curveRect();
    const bool on = isRunning();
    drawField(p, c, r, xy.center());

    const qreal dpr = devicePixelRatioF();
    m_dot = QPixmap(QSize(1, 1) * qCeil(3.0 * dpr));
    m_dot.fill(Qt::transparent);
    QPainter dot(&m_dot);
    dot.setRenderHint(QPainter::Antialiasing);
    dot.setPen(Qt::NoPen);
    dot.setBrush(c.bright);
    dot.drawEllipse(QRectF(m_dot.rect()).center(), 1.25 * dpr, 1.25 * dpr);
    dot.end();

    // Nothing in, nothing out, and full scale either way.
    p.setPen(QPen(c.line, 1.0));
    for (const double y : {-1.0, 1.0}) {
        p.drawLine(QPointF(r.left(), yFor(y)), QPointF(r.right(), yFor(y)));
    }
    p.setPen(QPen(withAlpha(c.lineHi, 0.6), 1.0));
    p.drawLine(QPointF(r.left(), yFor(0.0)), QPointF(r.right(), yFor(0.0)));
    p.drawLine(QPointF(xy.center().x(), r.top()), QPointF(xy.center().x(), r.bottom()));
    p.setPen(QPen(c.line, 1.0));
    p.drawLine(QPointF(xy.right(), r.top()), QPointF(xy.right(), r.bottom()));
    // The straight line a tube that did nothing would give.
    p.setPen(QPen(withAlpha(c.lineHi, 0.6), 1.0));
    p.drawLine(at(-1.0, -1.0), at(1.0, 1.0));

    const QPolygonF line = curve(-1.0, 1.0, setDriveDb());
    if (on) {
        drawLight(p, line, withAlpha(c.accent, 0.80), c.accent, 1.8, 0.7);
    } else {
        p.setPen(QPen(withAlpha(c.muted, 0.8), 1.8));
        p.drawPolyline(line);
    }

    QFont small = font();
    small.setPixelSize(10);
    p.setFont(small);
    const QRectF bars = harmonicRect();
    for (int i = 0; i < kHarmonics; ++i) {
        const double x = bars.left() + (i + 0.5) * bars.width() / kHarmonics;
        p.setPen(QPen(withAlpha(c.lineHi, 0.7), 1.0));
        p.drawLine(QPointF(x, bars.top()), QPointF(x, bars.bottom()));
        p.setPen(c.muted);
        p.drawText(QRectF(x - 10.0, bars.bottom() + 2.0, 20.0, 12.0), Qt::AlignCenter,
                   QString::number(kFirstHarmonic + i));
    }
    p.setPen(on ? c.soft : c.muted);
    const auto under = [&](const QRectF& over, const QString& text) {
        p.drawText(QRectF(over.left(), r.bottom() + 3.0, over.width(), 14.0), Qt::AlignCenter, text);
    };
    under(QRectF(xy.left(), 0.0, xy.width() / 2.0, 1.0), tr("Input to output"));
    under(QRectF(xy.center().x(), 0.0, xy.width() / 2.0, 1.0), tr("Added harmonics"));
    drawKeys(p, c, QRectF(waveRect().left(), r.bottom() + 3.0, waveRect().width(), 14.0),
             {{isReceiving() ? tr("Audio in") : tr("Voice in"), tr("In"), c.accent, 1.0},
              {isReceiving() ? tr("Audio out") : tr("Voice out"), tr("Out"), c.bright, 2.4}});
}

void TubeView::paintLive(QPainter& p, const Palette& c)
{
    const QRectF r = field();
    const double boxHeight = std::clamp(r.height() * 0.24, 38.0, 78.0);
    const QRectF box(r.left() + 14.0, r.top() + 12.0, 0.0, boxHeight);
    const auto number = [&] {
        drawNumeral(p, c, box, QString::number(static_cast<double>(m_shownDb), 'f', 1), tr("dB"),
                    tr("Drive"));
    };
    if (!isHearing()) {
        number();
        return;
    }
    const double light = static_cast<double>(m_light);

    p.save();
    p.setClipRect(r);

    // The curve, lit as far as the voice reaches, where the drive has it now.
    const double level = static_cast<double>(m_level);
    const double drive = static_cast<double>(m_driveDb);
    QLinearGradient reach(at(-level, 0.0), at(level, 0.0));
    reach.setColorAt(0.0, c.hot);
    reach.setColorAt(0.5, withAlpha(c.accent, 0.8));
    reach.setColorAt(1.0, c.hot);
    if (level > 0.01) {
        p.setOpacity(light);
        drawLight(p, curve(-level, level, drive), reach, c.accent, 2.2);
        p.setOpacity(1.0);
    }

    // The voice's samples, the newest brightest. Tone moves them off the line.
    constexpr int kAges = 4;
    std::array<QPainter::PixmapFragment, TubeLive::kPoints> dots;
    const double dotScale = 1.0 / devicePixelRatioF();
    for (int k = 0; k < TubeLive::kPoints; ++k) {
        const auto i = static_cast<std::size_t>(k);
        dots[i] = QPainter::PixmapFragment::create(
            at(static_cast<double>(m_live->input[i]), static_cast<double>(m_live->output[i])),
            QRectF(m_dot.rect()), dotScale, dotScale, 0.0,
            light * (0.15 + 0.20 * (k * kAges / TubeLive::kPoints)));
    }
    p.drawPixmapFragments(dots.data(), TubeLive::kPoints, m_dot);

    // The waveform, from a rise through zero so that it stands still.
    const QRectF wave = waveRect();
    const int shown = std::clamp(static_cast<int>(static_cast<double>(m_live->pointRate) * kWaveMs / 1000.0),
                                 2, TubeLive::kPoints - 1);
    int from = TubeLive::kPoints - 1 - shown;
    for (int i = from; i > 0; --i) {
        if (m_live->input[static_cast<std::size_t>(i - 1)] <= 0.0f
            && m_live->input[static_cast<std::size_t>(i)] > 0.0f) {
            from = i;
            break;
        }
    }
    std::vector<QPointF> in;
    std::vector<QPointF> out;
    in.reserve(static_cast<std::size_t>(shown) + 1);
    out.reserve(static_cast<std::size_t>(shown) + 1);
    for (int i = 0; i <= shown; ++i) {
        const auto k = static_cast<std::size_t>(from + i);
        const double x = wave.left() + static_cast<double>(i) / shown * wave.width();
        in.emplace_back(x, yFor(static_cast<double>(m_live->input[k])));
        out.emplace_back(x, yFor(static_cast<double>(m_live->output[k])));
    }
    // Its halo is drawn small and enlarged, which softens it and costs a
    // thirtieth of a wide pen on a line this busy.
    constexpr double kHaloScale = 0.5;
    const QSize haloSize = (wave.size() * kHaloScale).toSize();
    if (m_halo.size() != haloSize) {
        m_halo = QImage(haloSize, QImage::Format_ARGB32_Premultiplied);
    }
    m_halo.fill(Qt::transparent);
    {
        QPainter h(&m_halo);
        h.setRenderHint(QPainter::Antialiasing);
        h.scale(m_halo.width() / wave.width(), m_halo.height() / wave.height());
        h.translate(-wave.topLeft());
        h.setPen(QPen(c.bright, 0.0));
        h.drawPolyline(out.data(), static_cast<int>(out.size()));
    }
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.setOpacity(0.34 * light);
    p.drawImage(wave, m_halo);
    p.setOpacity(1.0);
    p.setRenderHint(QPainter::SmoothPixmapTransform, false);
    // Lines one by one in opaque colors, fading to the right in steps.
    const auto trace = [&](const std::vector<QPointF>& points, const QColor& color, double width,
                           double first, double last, int stride) {
        constexpr int kSteps = 12;
        QVarLengthArray<QLineF, TubeLive::kPoints> lines;
        const int count = static_cast<int>(points.size());
        for (int step = 0; step < kSteps; ++step) {
            lines.clear();
            const int end = (count - 1) * (step + 1) / kSteps;
            for (int i = (count - 1) * step / kSteps; i < end; i += stride) {
                lines.append(QLineF(points[static_cast<std::size_t>(i)],
                                    points[static_cast<std::size_t>(std::min(i + stride, end))]));
            }
            const double share = std::lerp(first, last, static_cast<double>(step) / (kSteps - 1));
            p.setPen(QPen(mixed(c.ground, color, share * light), width));
            p.drawLines(lines.constData(), static_cast<int>(lines.size()));
        }
    };
    trace(in, c.accent, 1.1, 0.55, 0.40, 2);
    trace(out, c.bright, 1.6, 1.0, 0.45, 1);

    // The harmonics: even ones, which make a tube warm, in the output's mint.
    const QRectF bars = harmonicRect();
    for (int i = 0; i < kHarmonics; ++i) {
        const double share = 1.0 - static_cast<double>(m_harmonics[static_cast<std::size_t>(i)])
                                       / static_cast<double>(kFaintestDb);
        if (share < 0.01) {
            continue;
        }
        const bool even = (kFirstHarmonic + i) % 2 == 0;
        const QColor color = even ? c.bright : c.accent;
        const double x = bars.left() + (i + 0.5) * bars.width() / kHarmonics;
        const QPointF top(x, bars.bottom() - std::min(share, 1.0) * bars.height());
        drawLightBar(p, QPointF(x, bars.bottom()), top, color, 2.4, light);
        drawGlow(p, top, 0.8 * light, even);
        p.setPen(Qt::NoPen);
        p.setBrush(withAlpha(c.hot, light));
        p.drawEllipse(top, 2.2, 2.2);
        p.setBrush(Qt::NoBrush);
    }

    // How far the voice reaches, over to the waveform.
    if (level > 0.01) {
        const QPointF rider = at(level, outputFor(level, drive));
        QLinearGradient across(rider, QPointF(r.right(), rider.y()));
        across.setColorAt(0.0, withAlpha(c.bright, 0.75 * light));
        across.setColorAt(1.0, withAlpha(c.bright, 0.10 * light));
        p.setPen(QPen(across, 1.0));
        p.drawLine(rider, QPointF(r.right(), rider.y()));
        drawGlow(p, rider, light);
        p.setPen(Qt::NoPen);
        p.setBrush(withAlpha(c.hot, light));
        p.drawEllipse(rider, 3.4, 3.4);
        p.setBrush(Qt::NoBrush);
    }
    p.restore();
    number();
}

}  // namespace AetherSDR
