#include "MultibandView.h"

#include "core/ThemeManager.h"

#include <QFontMetricsF>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QtMath>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

using namespace stagelight;

namespace {

constexpr double kLowHz = 40.0;
constexpr double kHighHz = 8000.0;
constexpr double kFloorDb = -60.0;
constexpr double kHeadHeight = 38.0;  // a band's name and number, over its cell
constexpr double kFoot = 6.0;         // the lines' ends; CrossoverStrip follows
constexpr double kHeldHalfDb = 9.0;   // the held dB that use half of the height
constexpr double kReach = 7.0;        // how near the mouse takes a line
constexpr qint64 kFlowHoldMs = 300;
constexpr qint64 kNumberMs = 200;
constexpr float kNoHoldDb = 0.05f;

}  // namespace

QString MultibandView::bandName(int band)
{
    switch (band) {
    case 0:  return tr("Low");
    case 1:  return tr("Low-mid");
    case 2:  return tr("High-mid");
    default: return tr("High");
    }
}

MultibandView::MultibandView(QWidget* parent)
    : StageView(parent)
{
    setToolTip(tr("Your voice in four parts, low tones left and high tones right. Gold comes down "
                  "on a part by as much as it is held back. Drag the lines between the parts to "
                  "move them, or the line across a part to change where holding back begins. Click a part to "
                  "see its settings."));
    setMouseTracking(true);
}

void MultibandView::setMultiband(ClientMultiband* multiband)
{
    m_multiband = multiband;
    settle();
    invalidateStill();
}

void MultibandView::setSelectedBand(int band)
{
    m_selected = std::clamp(band, 0, kBands - 1);
    syncSettings();
}

float MultibandView::voiceDb(int band) const
{
    return m_shown[static_cast<std::size_t>(band)].voiceDb;
}

float MultibandView::heldDb(int band) const
{
    return m_shown[static_cast<std::size_t>(band)].heldDb;
}

float MultibandView::heldNumberDb(int band) const
{
    return m_shown[static_cast<std::size_t>(band)].number;
}

bool MultibandView::isHeard(int band) const
{
    return solo() != Solo::Listening || m_set.solo[static_cast<std::size_t>(band)];
}

// ── Where things are ────────────────────────────────────────────────────

QRectF MultibandView::field() const
{
    const double top = kTopInset + kHeadHeight;
    return {1.0, top, width() - 2.0, std::max(1.0, height() - top - kFoot)};
}

double MultibandView::xFor(double hz) const
{
    const QRectF f = field();
    return f.left()
        + f.width() * std::log(std::clamp(hz, kLowHz, kHighHz) / kLowHz) / std::log(kHighHz / kLowHz);
}

double MultibandView::crossoverX(int index) const
{
    return xFor(static_cast<double>(m_set.crossoverHz[static_cast<std::size_t>(index)]));
}

QRectF MultibandView::cell(int band) const
{
    const QRectF f = field();
    const double left = band == 0 ? f.left() : crossoverX(band - 1) + 1.0;
    const double right = band == kBands - 1 ? f.right() : crossoverX(band) - 1.0;
    return {left, f.top(), std::max(1.0, right - left), f.height()};
}

double MultibandView::yForLevel(double db) const
{
    const QRectF f = field();
    return f.top() + f.height() * std::clamp(db / kFloorDb, 0.0, 1.0);
}

double MultibandView::yForHeld(double db) const
{
    const QRectF f = field();
    const double held = std::max(db, 0.0);
    return f.top() + f.height() * held / (held + kHeldHalfDb);
}

// ── Readings ────────────────────────────────────────────────────────────

bool MultibandView::advance(qint64 nowMs)
{
    MultibandLive live;
    if (!m_multiband || !m_multiband->readLive(live)) {
        return isHearing();
    }
    const std::uint32_t passed = live.hops - m_hops;
    const bool fresh = passed != 0;
    if (fresh) {
        m_hops = live.hops;
        m_flowMs = nowMs;
    } else if (nowMs - m_flowMs > kFlowHoldMs) {
        m_outputDb = -120.0f;
        return false;
    }

    // A solo that the audio does not follow: this station is transmitting. The
    // first readings after a click may be from before it.
    const bool any = std::any_of(m_set.solo.begin(), m_set.solo.end(), [](bool on) { return on; });
    if (fresh) {
        m_unsoloed = any && live.soloHeard == 0 ? m_unsoloed + 1 : 0;
        const bool onAir = m_unsoloed >= 4 || (m_onAir && m_unsoloed > 0);
        if (onAir != m_onAir) {
            m_onAir = onAir;
            syncSettings();
        }
    }

    if (fresh) {
        m_outputDb = -120.0f;
        for (std::uint32_t i = 1; i <= std::min<std::uint32_t>(passed, MultibandLive::kHops); ++i) {
            m_outputDb = std::max(m_outputDb, live.recent[(live.hops - i) % MultibandLive::kHops].outputDb);
        }
    }

    bool shows = false;
    const bool number = nowMs - m_numberMs >= kNumberMs;
    if (number) {
        m_numberMs = nowMs;
    }
    for (std::size_t b = 0; b < kBands; ++b) {
        Shown& s = m_shown[b];
        if (fresh) {
            // The loudest and the most held back since the last look.
            float voice = -120.0f;
            float held = 0.0f;
            const auto hops = std::min<std::uint32_t>(passed, MultibandLive::kHops);
            for (std::uint32_t i = 1; i <= hops; ++i) {
                const auto& band = live.recent[(live.hops - i) % MultibandLive::kHops].bands[b];
                voice = std::max(voice, band.detectorDb);
                held = std::max(held, -band.gainDb);
            }
            s.voiceDb = toward(std::max(s.voiceDb, static_cast<float>(kFloorDb)),
                               std::max(voice, static_cast<float>(kFloorDb)), 0.75f, 0.35f);
            s.heldDb = toward(s.heldDb, held, 0.75f, 0.35f);
            if (held < 0.01f && s.heldDb < 0.01f) {
                s.heldDb = 0.0f;
            }
            s.highest = std::max(s.highest, held);
        }
        if (number) {
            s.number = s.highest;
            s.highest = 0.0f;
        }
        shows = shows || s.voiceDb > static_cast<float>(kFloorDb) + 0.5f || s.heldDb > kNoHoldDb
            || s.number > kNoHoldDb;
    }
    if (number) {
        emit numbersChanged();
    }
    return shows;
}

void MultibandView::settle()
{
    m_shown.fill({});
    m_outputDb = -120.0f;
    emit numbersChanged();
    m_unsoloed = 0;
    if (m_onAir) {
        m_onAir = false;
        syncSettings();
    }
}

bool MultibandView::takeSettingsChange()
{
    Settings now;
    if (m_multiband) {
        for (int i = 0; i < ClientMultiband::kCrossovers; ++i) {
            now.crossoverHz[static_cast<std::size_t>(i)] = m_multiband->crossoverHz(i);
        }
        for (int b = 0; b < kBands; ++b) {
            now.bands[static_cast<std::size_t>(b)] = m_multiband->band(b);
            now.solo[static_cast<std::size_t>(b)] = m_multiband->solo(b);
        }
    }
    now.selected = m_selected;
    now.onAir = m_onAir;
    if (now == m_set) {
        return false;
    }
    const bool moved = now.crossoverHz != m_set.crossoverHz;
    m_set = now;
    if (moved) {
        emit linesMoved();
    }
    return true;
}

// ── Words ───────────────────────────────────────────────────────────────

MultibandView::Solo MultibandView::solo() const
{
    if (std::none_of(m_set.solo.begin(), m_set.solo.end(), [](bool on) { return on; })) {
        return Solo::Off;
    }
    if (!isRunning()) {
        return Solo::StageOff;
    }
    return m_set.onAir ? Solo::OnAir : Solo::Listening;
}

QString MultibandView::soloText(bool brief) const
{
    switch (solo()) {
    case Solo::Off:
        return {};
    case Solo::StageOff:
        return brief ? tr("Solo waits: Multiband is off")
                     : tr("Solo does nothing while Multiband is off");
    case Solo::OnAir:
        return brief ? tr("On the air: all four parts go out")
                     : tr("Solo waits: on the air, all four parts go out");
    case Solo::Listening:
        break;
    }
    QStringList names;
    for (int b = 0; b < kBands; ++b) {
        if (m_set.solo[static_cast<std::size_t>(b)]) {
            names << bandName(b);
        }
    }
    const QString only = names.join(QStringLiteral(" + "));
    return brief ? tr("Solo: REC and PLAY give only %1").arg(only)
                 : tr("Solo: REC and PLAY give only %1. On the air, all four go out").arg(only);
}

QString MultibandView::spokenState() const
{
    QStringList parts;
    const QString about = soloText(false);
    if (!about.isEmpty()) {
        parts << about;
    }
    if (!isRunning()) {
        parts << tr("Multiband off");
    } else if (!isHearing()) {
        parts << tr("No audio");
    } else {
        QStringList held;
        for (int b = 0; b < kBands; ++b) {
            const auto at = static_cast<std::size_t>(b);
            held << (m_set.bands[at].bypass
                         ? tr("%1 bypassed").arg(bandName(b))
                         : tr("%1 %2 dB").arg(bandName(b))
                               .arg(static_cast<double>(m_shown[at].number), 0, 'f', 1));
        }
        parts << tr("Held back: %1").arg(held.join(QStringLiteral(", ")));
    }
    return parts.join(QStringLiteral(". "));
}

// ── Drawing ─────────────────────────────────────────────────────────────

void MultibandView::paintKeys(QPainter& p, const Palette& c) const
{
    drawKeys(p, c, {0.0, 0.0, static_cast<double>(width()), kTopInset - 3.0},
             {{tr("Your voice"), tr("Voice"), c.accent, 3.0},
              {tr("Held back"), tr("Held"), c.peak, 3.0},
              {tr("Threshold"), tr("Threshold"), c.ink, 1.2}});
}

// A solo takes the place of the keys, as a bar no one can miss.
void MultibandView::paintSolo(QPainter& p, const Palette& c) const
{
    const bool listening = solo() == Solo::Listening;
    const QRectF bar(1.0, 0.0, width() - 2.0, kTopInset - 1.0);
    QFont text = font();
    text.setPixelSize(11);
    text.setWeight(QFont::DemiBold);
    p.setFont(text);
    p.setPen(listening ? Qt::NoPen : QPen(isRunning() ? c.accent : c.lineHi, 1.0));
    p.setBrush(listening ? QBrush(c.accent) : QBrush(Qt::NoBrush));
    p.drawRoundedRect(bar.adjusted(0.5, 0.5, -0.5, -0.5), 5.0, 5.0);
    p.setPen(listening ? ThemeManager::instance().color(this, QStringLiteral("color.canon.onAccent"))
                       : isRunning() ? c.accent : c.soft);
    const bool brief =
        QFontMetricsF(text).horizontalAdvance(soloText(false)) > bar.width() - 12.0;
    p.drawText(bar, Qt::AlignCenter, soloText(brief));
}

void MultibandView::paintStill(QPainter& p, const Palette& c)
{
    const QRectF f = field();
    const bool lit = isRunning();
    drawField(p, c, {f.left(), kTopInset, f.width(), f.bottom() - kTopInset},
              {f.center().x(), f.bottom()});
    if (solo() == Solo::Off) {
        paintKeys(p, c);
    } else {
        paintSolo(p, c);
    }

    QFont name = font();
    name.setPixelSize(11);
    name.setWeight(QFont::DemiBold);
    QFont small = font();
    small.setPixelSize(10);
    for (int b = 0; b < kBands; ++b) {
        const auto at = static_cast<std::size_t>(b);
        const QRectF part = cell(b);
        const QRectF whole(part.left(), kTopInset, part.width(), part.bottom() - kTopInset);
        const bool selected = m_set.selected == b;
        const bool heard = isHeard(b);
        if (selected) {
            p.setPen(QPen(lit ? withAlpha(c.accent, 0.75) : c.lineHi, 1.0));
            p.setBrush(withAlpha(lit ? c.accent : c.muted, 0.07));
            p.drawRoundedRect(whole.adjusted(1.5, 0.5, -1.5, -0.5), 6.0, 6.0);
        }
        const QString text = bandName(b);
        QFont fitted = name;  // a narrow band's name shrinks into its cell, or stays out
        const double full = QFontMetricsF(name).horizontalAdvance(text);
        if (full > whole.width() - 4.0) {
            fitted.setPixelSize(std::max(9, qFloor(name.pixelSize() * (whole.width() - 4.0) / full)));
        }
        p.setFont(fitted);
        if (QFontMetricsF(fitted).horizontalAdvance(text) <= whole.width() - 2.0) {
            p.setPen(!heard || !lit ? c.muted : selected ? c.accent : c.soft);
            p.drawText(QRectF(whole.left(), whole.top() + 2.0, whole.width(), 14.0),
                       Qt::AlignCenter, text);
        }
        if (!heard) {
            // Not in REC and PLAY: dark, and said so.
            p.setPen(Qt::NoPen);
            p.setBrush(withAlpha(c.ground, 0.85));
            p.drawRect(part);
            p.setFont(name);
            p.setPen(c.muted);
            p.drawText(QRectF(whole.left(), whole.top() + 16.0, whole.width(), 20.0),
                       Qt::AlignCenter, tr("Silent"));
            continue;
        }
        if (m_set.bands[at].bypass) {
            p.setFont(small);
            p.setPen(c.muted);
            p.drawText(QRectF(whole.left(), whole.top() + 16.0, whole.width(), 20.0),
                       Qt::AlignCenter, tr("Bypassed"));
        }
    }

    // The lines between the parts.
    for (int i = 0; i < ClientMultiband::kCrossovers; ++i) {
        const double x = crossoverX(i);
        p.setPen(QPen(lit ? withAlpha(c.soft, 0.75) : c.lineHi, 1.0));
        p.drawLine(QPointF(x, kTopInset + 3.0), QPointF(x, f.bottom() - 5.0));
        if (lit) {
            drawGlow(p, {x, f.bottom()}, 0.8);
        }
        p.setPen(QPen(lit ? c.accent : c.muted, 1.4));
        p.setBrush(lit ? c.hot : c.ground);
        p.drawEllipse(QPointF(x, f.bottom()), 4.0, 4.0);
        p.setBrush(Qt::NoBrush);
    }
}

void MultibandView::paintLive(QPainter& p, const Palette& c)
{
    const QRectF f = field();
    const bool lit = isRunning();
    const QColor goldText =
        ThemeManager::instance().color(this, QStringLiteral("color.meter.gainReductionText"));
    QFont number = font();
    number.setPixelSize(20);
    number.setWeight(QFont::DemiBold);
    number.setLetterSpacing(QFont::PercentageSpacing, 96.0);
    QFont unit = font();
    unit.setPixelSize(10);

    const double dpr = devicePixelRatioF();
    const auto snap = [dpr](double v) { return std::round(v * dpr) / dpr; };
    for (int b = 0; b < kBands; ++b) {
        if (!isHeard(b)) {
            continue;
        }
        const auto at = static_cast<std::size_t>(b);
        const Shown& s = m_shown[at];
        const ClientMultiband::Band& set = m_set.bands[at];
        const QRectF part = cell(b).adjusted(5.0, 0.0, -5.0, -1.0);
        if (part.width() < 4.0) {
            continue;
        }
        p.setRenderHint(QPainter::Antialiasing, false);
        const double left = snap(part.left());
        const double wide = snap(part.width());

        // The voice, from the floor.
        const QColor voice = set.bypass ? c.muted : c.accent;
        const double top = snap(yForLevel(static_cast<double>(s.voiceDb)));
        if (top < part.bottom() - 1.0) {
            QLinearGradient light(0.0, top, 0.0, part.bottom());
            light.setColorAt(0.0, withAlpha(voice, 0.62));
            light.setColorAt(1.0, withAlpha(voice, 0.10));
            p.fillRect(QRectF(left, top, wide, part.bottom() - top), light);
            p.fillRect(QRectF(left, top - 2.0, wide, 2.0), withAlpha(voice, 0.25));
            p.fillRect(QRectF(left, top, wide, 2.0), mixed(voice, c.hot, set.bypass ? 0.0 : 0.35));
        }

        // What is held back, from the top.
        if (!set.bypass) {
            const double down = snap(yForHeld(static_cast<double>(s.heldDb)));
            if (down > f.top() + 1.0) {
                QLinearGradient light(0.0, f.top(), 0.0, down);
                light.setColorAt(0.0, withAlpha(c.peak, 0.18));
                light.setColorAt(1.0, withAlpha(c.peak, 0.72));
                p.fillRect(QRectF(left, f.top(), wide, down - f.top()), light);
                p.fillRect(QRectF(left, down, wide, 4.0), withAlpha(c.peak, 0.22));
                p.fillRect(QRectF(left, down - 1.0, wide, 2.5), c.peak);
            }
        }
        p.setRenderHint(QPainter::Antialiasing, true);

        // Where holding back begins.
        if (!set.bypass) {
            const double y = std::round(yForLevel(static_cast<double>(set.thresholdDb))) + 0.5;
            QPen dashes(lit ? c.ink : c.muted, 1.2);
            dashes.setDashPattern({4.0, 3.0});
            p.setPen(dashes);
            p.drawLine(QPointF(part.left() - 3.0, y), QPointF(part.right() + 3.0, y));

            const double held = static_cast<double>(s.number);
            const QString digits = QString::number(held, 'f', 1);
            QFont fitted = number;  // a very narrow band's shrinks into its cell
            const double full = QFontMetricsF(number).horizontalAdvance(digits);
            if (full > part.width() + 6.0) {
                fitted.setPixelSize(std::max(9, qFloor(20.0 * (part.width() + 6.0) / full)));
            }
            const QFontMetricsF numberMetrics(fitted);
            const QFontMetricsF unitMetrics(unit);
            const double digitsWide = numberMetrics.horizontalAdvance(digits);
            const double unitWide = 3.0 + unitMetrics.horizontalAdvance(tr("dB"));
            const bool withUnit = digitsWide + unitWide <= part.width() + 8.0;
            const double x = part.center().x() - 0.5 * (digitsWide + (withUnit ? unitWide : 0.0));
            const double base = kTopInset + 18.0 + numberMetrics.capHeight();
            const QColor ink = !lit || s.number < kNoHoldDb ? c.muted : goldText;
            p.setPen(ink);
            p.setFont(fitted);
            p.drawText(QPointF(x, base), digits);
            if (withUnit) {
                p.setFont(unit);
                p.drawText(QPointF(x + digitsWide + 3.0, base), tr("dB"));
            }
        }
    }
}

void MultibandView::resizeEvent(QResizeEvent* event)
{
    StageView::resizeEvent(event);
    emit linesMoved();
}

// ── Mouse ───────────────────────────────────────────────────────────────

MultibandView::Grab MultibandView::grabAt(const QPointF& pos) const
{
    if (!m_multiband || pos.y() < kTopInset) {
        return {};
    }
    Grab grab;
    double nearest = kReach;
    for (int i = 0; i < ClientMultiband::kCrossovers; ++i) {
        const double away = std::abs(pos.x() - crossoverX(i));
        if (away <= nearest) {
            nearest = away;
            grab = {Grab::Crossover, i, crossoverX(i) - pos.x()};
        }
    }
    if (grab.what != Grab::Nothing || pos.y() > field().bottom()) {
        return grab;
    }
    for (int b = 0; b < kBands; ++b) {
        const QRectF part = cell(b);
        if (pos.x() < part.left() || pos.x() > part.right()) {
            continue;
        }
        const ClientMultiband::Band& set = m_set.bands[static_cast<std::size_t>(b)];
        const double off = yForLevel(static_cast<double>(set.thresholdDb)) - pos.y();
        const bool onLine = !set.bypass && isHeard(b) && std::abs(off) <= kReach;
        return {onLine ? Grab::Threshold : Grab::Cell, b, off};
    }
    return {};
}

void MultibandView::mousePressEvent(QMouseEvent* event)
{
    m_drag = event->button() == Qt::LeftButton ? grabAt(event->position()) : Grab{};
    switch (m_drag.what) {
    case Grab::Nothing:
        QWidget::mousePressEvent(event);
        break;
    case Grab::Crossover:
        break;
    case Grab::Threshold:
    case Grab::Cell:
        emit bandPicked(m_drag.index);
        break;
    }
}

void MultibandView::mouseMoveEvent(QMouseEvent* event)
{
    if (m_drag.what == Grab::Nothing) {
        switch (grabAt(event->position()).what) {
        case Grab::Nothing:   setCursor(Qt::ArrowCursor); break;
        case Grab::Crossover: setCursor(Qt::SizeHorCursor); break;
        case Grab::Threshold: setCursor(Qt::SizeVerCursor); break;
        case Grab::Cell:      setCursor(Qt::PointingHandCursor); break;
        }
        QWidget::mouseMoveEvent(event);
        return;
    }
    // The page's fields and the stage keep both within their ranges.
    const QRectF f = field();
    if (m_drag.what == Grab::Crossover) {
        const double along = (event->position().x() + m_drag.off - f.left()) / f.width();
        emit crossoverDragged(m_drag.index, kLowHz * std::pow(kHighHz / kLowHz, along));
    } else if (m_drag.what == Grab::Threshold) {
        const double down = (event->position().y() + m_drag.off - f.top()) / f.height();
        emit thresholdDragged(m_drag.index, std::round(kFloorDb * down));
    }
    syncSettings();
}

void MultibandView::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_drag.what == Grab::Nothing) {
        QWidget::mouseReleaseEvent(event);
    }
    m_drag = {};
}

}  // namespace AetherSDR
