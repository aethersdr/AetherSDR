#include "ExciterView.h"

#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

using namespace stagelight;

namespace {

constexpr double kLowHz = 20.0;
constexpr double kHighHz = 20000.0;
constexpr float kFloorDb = -70.0f;   // a bar's foot
constexpr float kFullDb = -10.0f;    // and its full height
constexpr float kVoiceDb = -50.0f;   // quieter is a pause, not a voice
constexpr double kFoot = 15.0;       // room for the frequencies
constexpr double kMarkReach = 9.0;   // px
constexpr qint64 kFlowHoldMs = 300;


double barHz(double bar, int bars)
{
    return kLowHz * std::pow(kHighHz / kLowHz, bar / bars);
}

}  // namespace

ExciterView::ExciterView(QWidget* parent)
    : StageView(parent)
    , m_live(std::make_unique<ExciterLive>())
    , m_ordered(ExciterLive::kSamples)
{
    m_voiceBars.fill(kFloorDb);
    m_addedBars.fill(kFloorDb);
    setReceiving(false);
    setMouseTracking(true);
}

void ExciterView::setReceiving(bool receiving)
{
    StageView::setReceiving(receiving);
    if (receiving) {
        setAccessibleName(tr("What the Exciter adds to the received audio"));
        setToolTip(tr("The received audio hangs under the line, low tones left and high tones right. "
                      "What the Exciter adds to it rises over the line. Drag the two marks to tune "
                      "Body and Clarity."));
    } else {
        setAccessibleName(tr("What the Exciter adds to your voice"));
        setToolTip(tr("Your voice hangs under the line, low tones left and high tones right. What the "
                      "Exciter adds to it rises over the line. Drag the two marks to tune Body and "
                      "Clarity."));
    }
}

void ExciterView::setExciter(ClientPudu* exciter)
{
    m_exciter = exciter;
    settle();
    invalidateStill();
}

QRectF ExciterView::field() const
{
    return {1.0, kTopInset, width() - 2.0, std::max(1.0, height() - kTopInset - kFoot)};
}

double ExciterView::lineY() const
{
    return std::round(field().top() + 0.52 * field().height());
}

double ExciterView::xFor(double hz) const
{
    return field().left()
        + field().width() * std::log(std::clamp(hz, kLowHz, kHighHz) / kLowHz) / std::log(kHighHz / kLowHz);
}

// ── Readings ────────────────────────────────────────────────────────────

void ExciterView::readBars(const std::vector<float>& bins, std::array<float, kBars>& bars) const
{
    const double perHz = ClientEqFftAnalyzer::kFftSize / m_rate;
    const auto last = static_cast<double>(bins.size() - 1);
    for (int i = 0; i < kBars; ++i) {
        const double from = barHz(i, kBars) * perHz;
        const double to = barHz(i + 1, kBars) * perHz;
        double power = 0.0;
        if (to < last && to - from < 1.0) {
            // Bars closer together than the bins: on the line between two.
            const double middle = 0.5 * (from + to);
            const auto low = static_cast<std::size_t>(middle);
            const double part = middle - static_cast<double>(low);
            power = std::pow(10.0, 0.1 * ((1.0 - part) * static_cast<double>(bins[low])
                                          + part * static_cast<double>(bins[low + 1])));
        } else {
            for (auto bin = static_cast<std::size_t>(std::ceil(from));
                 static_cast<double>(bin) < std::min(to, last); ++bin) {
                power += std::pow(10.0, 0.1 * static_cast<double>(bins[bin]));
            }
        }
        bars[static_cast<std::size_t>(i)] = std::max(
            kFloorDb, static_cast<float>(10.0 * std::log10(power + 1e-12))
                          + m_voiceFft.coherentGainCorrectionDb());
    }
}

bool ExciterView::advance(qint64 nowMs)
{
    if (!m_exciter || !m_exciter->readLive(*m_live)) {
        return isHearing();
    }
    if (m_live->frames != m_frames) {
        m_frames = m_live->frames;
        m_flowMs = nowMs;
    } else if (nowMs - m_flowMs > kFlowHoldMs) {
        return false;
    }
    if (!isHearing() && !sounds(m_live->dry, kFloorDb) && !sounds(m_live->body, kFloorDb)
        && !sounds(m_live->clarity, kFloorDb)) {
        return false;
    }
    m_rate = m_live->rate;  // a KiwiSDR's is not the stage's own

    const auto level = [](const auto& samples) {
        double sum = 0.0;
        for (const float s : samples) {
            sum += static_cast<double>(s) * static_cast<double>(s);
        }
        return std::sqrt(sum / static_cast<double>(samples.size()));
    };
    const auto start = static_cast<std::ptrdiff_t>(m_live->frames % ExciterLive::kSamples);
    const auto analyze = [&](const std::array<float, ExciterLive::kSamples>& ring,
                             ClientEqFftAnalyzer& fft, std::array<float, kBars>& bars) {
        std::rotate_copy(ring.begin(), ring.begin() + start, ring.end(), m_ordered.begin());
        fft.update(m_ordered.data(), ExciterLive::kSamples);
        readBars(fft.magnitudesDb(), bars);
    };
    const double voice = level(m_live->dry);
    const double body = level(m_live->body);
    const double clarity = level(m_live->clarity);
    analyze(m_live->dry, m_voiceFft, m_voiceBars);
    std::array<float, ExciterLive::kSamples>& added = m_live->body;
    for (std::size_t i = 0; i < added.size(); ++i) {
        added[i] += m_live->clarity[i];
    }
    analyze(added, m_addedFft, m_addedBars);

    if (20.0 * std::log10(voice + 1e-9) > static_cast<double>(kVoiceDb)) {
        const auto share = [&](float& shown, double part) {
            shown = toward(shown, static_cast<float>(100.0 * part / voice), 0.12f, 0.12f);
        };
        share(m_added, level(added));
        share(m_body, body);
        share(m_clarity, clarity);
    }
    const auto shows = [](float db) { return db > kFloorDb; };
    return std::any_of(m_voiceBars.begin(), m_voiceBars.end(), shows)
        || std::any_of(m_addedBars.begin(), m_addedBars.end(), shows);
}

void ExciterView::settle()
{
    m_voiceFft.reset();
    m_addedFft.reset();
    m_voiceBars.fill(kFloorDb);
    m_addedBars.fill(kFloorDb);
    m_added = m_body = m_clarity = 0.0f;
}

bool ExciterView::takeSettingsChange()
{
    const Settings now = m_exciter
        ? Settings{m_exciter->pooTuneHz(), m_exciter->dooTuneHz()} : Settings{};
    if (now == m_set) {
        return false;
    }
    m_set = now;
    return true;
}

float ExciterView::voiceDb(double hz) const
{
    const double bar = std::log(hz / kLowHz) / std::log(kHighHz / kLowHz) * kBars;
    return m_voiceBars[static_cast<std::size_t>(std::clamp(static_cast<int>(bar), 0, kBars - 1))];
}

float ExciterView::addedDb(double hz) const
{
    const double bar = std::log(hz / kLowHz) / std::log(kHighHz / kLowHz) * kBars;
    return m_addedBars[static_cast<std::size_t>(std::clamp(static_cast<int>(bar), 0, kBars - 1))];
}

QString ExciterView::spokenState() const
{
    if (!isRunning()) {
        return tr("Exciter off");
    }
    if (!isHearing()) {
        return tr("No audio");
    }
    return (isReceiving() ? tr("Adds %1 % to the audio: body %2 %, clarity %3 %")
                          : tr("Adds %1 % to your voice: body %2 %, clarity %3 %"))
        .arg(qRound(m_added)).arg(qRound(m_body)).arg(qRound(m_clarity));
}

// ── Drawing ─────────────────────────────────────────────────────────────

void ExciterView::paintStill(QPainter& p, const Palette& c)
{
    const QRectF f = field();
    const double y = lineY();
    const bool lit = isRunning();
    drawField(p, c, f, {f.center().x(), y});

    // Where each band works.
    const double bodyX = xFor(static_cast<double>(m_set.bodyHz));
    const double clarityX = xFor(static_cast<double>(m_set.clarityHz));
    const auto zone = [&](double from, double to) {
        QLinearGradient light(0.0, f.top(), 0.0, y);
        light.setColorAt(0.0, withAlpha(lit ? c.bright : c.muted, 0.0));
        light.setColorAt(1.0, withAlpha(lit ? c.bright : c.muted, lit ? 0.16 : 0.08));
        p.setPen(Qt::NoPen);
        p.setBrush(light);
        p.drawRect(QRectF(QPointF(from, f.top()), QPointF(to, y)));
    };
    zone(f.left(), bodyX);
    zone(clarityX, f.right());

    QFont small = font();
    small.setPixelSize(10);
    p.setFont(small);
    p.setPen(lit ? c.soft : c.muted);
    p.drawText(QRectF(f.left() + 7.0, f.top() + 4.0, 80.0, 13.0), Qt::AlignLeft | Qt::AlignVCenter,
               tr("Body"));
    p.drawText(QRectF(f.right() - 87.0, f.top() + 4.0, 80.0, 13.0),
               Qt::AlignRight | Qt::AlignVCenter, tr("Clarity"));

    small.setPixelSize(9);
    p.setFont(small);
    for (const int hz : {20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000}) {
        const double x = xFor(hz);
        p.setPen(QPen(withAlpha(c.line, 0.7), 1.0));
        p.drawLine(QPointF(x, f.top() + 20.0), QPointF(x, f.bottom()));
        p.setPen(c.muted);
        // Those at the ends stay whole inside the picture.
        const int side = hz == 20 ? Qt::AlignLeft : hz == 20000 ? Qt::AlignRight : Qt::AlignHCenter;
        const double left = hz == 20 ? f.left() : hz == 20000 ? f.right() - 40.0 : x - 20.0;
        p.drawText(QRectF(left, f.bottom() + 2.0, 40.0, 12.0), side | Qt::AlignVCenter,
                   hz >= 1000 ? QStringLiteral("%1k").arg(hz / 1000) : QString::number(hz));
    }
    drawKeys(p, c, {0.0, 0.0, static_cast<double>(width()), kTopInset - 3.0},
             {{tr("Added by the Exciter"), tr("Added"), c.bright, 3.0},
              {isReceiving() ? tr("Received audio") : tr("Your voice"),
               isReceiving() ? tr("Audio") : tr("Voice"), c.accent, 3.0}});
}

void ExciterView::paintLive(QPainter& p, const Palette& c)
{
    const QRectF f = field();
    const double y = lineY();
    const bool lit = isRunning();

    // The bars, on whole pixels: cheap, and as sharp as a bar should be.
    const double dpr = devicePixelRatioF();
    const auto snap = [dpr](double v) { return std::round(v * dpr) / dpr; };
    const double up = y - f.top() - 20.0;
    const double down = f.bottom() - y - 3.0;
    const double pitch = f.width() / kBars;
    std::array<QRectF, kBars> rise;
    std::array<QRectF, kBars> hang;
    std::array<QRectF, 2 * kBars> tips;
    int rises = 0;
    int hangs = 0;
    int tip = 0;
    const auto part = [](float db) {
        return static_cast<double>(std::clamp((db - kFloorDb) / (kFullDb - kFloorDb), 0.0f, 1.0f));
    };
    // One scale for both sides, so that a bar over the line can be read
    // against the one under it.
    const double reach = std::min(up, down);
    for (int i = 0; i < kBars; ++i) {
        // Between the two bands, where the least is added.
        const double left = snap(f.left() + i * pitch + 1.0);
        const double wide = snap(f.left() + (i + 1) * pitch - 1.0) - left;
        const double added = snap(part(m_addedBars[static_cast<std::size_t>(i)]) * reach);
        const double voice = snap(part(m_voiceBars[static_cast<std::size_t>(i)]) * reach);
        if (added >= 1.0) {
            rise[static_cast<std::size_t>(rises++)] = {left, y - 1.0 - added, wide, added};
            tips[static_cast<std::size_t>(tip++)] = {left, y - 1.0 - added, wide, 1.5};
        }
        if (voice >= 1.0) {
            hang[static_cast<std::size_t>(hangs++)] = {left, y + 2.0, wide, voice};
        }
    }
    p.setRenderHint(QPainter::Antialiasing, false);
    p.setPen(Qt::NoPen);
    QLinearGradient below(0.0, y, 0.0, y + reach);
    below.setColorAt(0.0, withAlpha(c.accent, 0.80));
    below.setColorAt(1.0, withAlpha(c.accent, 0.22));
    p.setBrush(below);
    p.drawRects(hang.data(), hangs);
    QLinearGradient above(0.0, y, 0.0, y - reach);
    above.setColorAt(0.0, withAlpha(c.bright, 0.35));
    above.setColorAt(1.0, withAlpha(c.bright, 0.95));
    p.setBrush(above);
    p.drawRects(rise.data(), rises);
    p.setBrush(mixed(c.bright, c.hot, 0.5));
    p.drawRects(tips.data(), tip);
    p.setRenderHint(QPainter::Antialiasing, true);

    // The line glows with what is added.
    if (lit) {
        const double glow = std::clamp(static_cast<double>(m_added) / 40.0, 0.0, 1.0);
        p.setPen(QPen(withAlpha(c.bright, 0.10 + 0.25 * glow), 7.0));
        p.drawLine(QPointF(f.left(), y + 0.5), QPointF(f.right(), y + 0.5));
    }
    p.setPen(QPen(lit ? mixed(c.bright, c.hot, 0.4) : c.muted, 1.5));
    p.drawLine(QPointF(f.left(), y + 0.5), QPointF(f.right(), y + 0.5));

    // The marks.
    for (const float hz : {m_set.bodyHz, m_set.clarityHz}) {
        const QPointF at(xFor(static_cast<double>(hz)), y + 0.5);
        p.setPen(QPen(lit ? withAlpha(c.soft, 0.8) : c.muted, 1.0));
        p.drawLine(QPointF(at.x(), f.top() + 20.0), QPointF(at.x(), at.y() - 6.0));
        if (lit) {
            drawGlow(p, at, 0.9);
        }
        p.setPen(QPen(lit ? c.accent : c.muted, 1.4));
        p.setBrush(lit ? c.hot : c.ground);
        p.drawEllipse(at, 4.5, 4.5);
    }

    if (f.height() > 110.0) {
        const double left = xFor(480.0);
        drawNumeral(p, c, {left, f.top() + 9.0, 120.0, std::min(46.0, 0.30 * f.height())},
                    QString::number(qRound(m_added)), QStringLiteral("%"), tr("added"));
    }
}

// ── Mouse ───────────────────────────────────────────────────────────────

ExciterView::Mark ExciterView::markAt(const QPointF& pos) const
{
    if (!m_exciter || pos.y() < field().top() || pos.y() > field().bottom()) {
        return Mark::None;
    }
    if (std::abs(pos.x() - xFor(static_cast<double>(m_set.bodyHz))) <= kMarkReach) {
        return Mark::Body;
    }
    return std::abs(pos.x() - xFor(static_cast<double>(m_set.clarityHz))) <= kMarkReach
        ? Mark::Clarity : Mark::None;
}

void ExciterView::mousePressEvent(QMouseEvent* event)
{
    m_drag = event->button() == Qt::LeftButton ? markAt(event->position()) : Mark::None;
    if (m_drag == Mark::None) {
        QWidget::mousePressEvent(event);
    }
}

void ExciterView::mouseMoveEvent(QMouseEvent* event)
{
    if (m_drag == Mark::None) {
        setCursor(markAt(event->position()) == Mark::None ? Qt::ArrowCursor : Qt::SizeHorCursor);
        QWidget::mouseMoveEvent(event);
        return;
    }
    const double along = (event->position().x() - field().left()) / field().width();
    const double hz = kLowHz * std::pow(kHighHz / kLowHz, along);
    // The knobs and the exciter keep it within the range of Tune.
    if (m_drag == Mark::Body) {
        emit bodyTuneChanged(static_cast<float>(hz));
    } else {
        emit clarityTuneChanged(static_cast<float>(hz));
    }
    syncSettings();
}

void ExciterView::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_drag == Mark::None) {
        QWidget::mouseReleaseEvent(event);
    }
    m_drag = Mark::None;
}

}  // namespace AetherSDR
