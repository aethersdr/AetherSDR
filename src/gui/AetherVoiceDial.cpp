#include "AetherVoiceDial.h"

#include "core/ThemeManager.h"

#include <QAccessible>
#include <QAccessibilityHints>
#include <QAccessibleWidget>
#include <QConicalGradient>
#include <QEvent>
#include <QGuiApplication>
#include <QImage>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <QStyleHints>
#include <QTimer>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace AetherSDR {

namespace {

// Angles in degrees, counter-clockwise from 3 o'clock, as QPainter's.
constexpr double kStart = 202.0;
constexpr double kEnd = -22.0;
constexpr double kSpan = kStart - kEnd;
constexpr double kEdge = 1.0;  // a band this close to an end is drawn as the end

// Radii as fractions of the outer ring's.
constexpr double kControlR = 0.92;
constexpr double kRestR = 0.645;
constexpr double kReachOut = 0.225;  // the ribbon's furthest move, gain
constexpr double kReachIn = 0.105;   // and cut
constexpr double kScaleR = 0.435;    // frequency labels, clear of the ribbon's glow

constexpr double kFullGainDb = 30.0;       // gain or cut that uses the reach
constexpr double kEnvelopeRangeDb = 30.0;  // the ring's length
constexpr double kQuietDb = -32.0;         // band level that is dark
constexpr double kLoudDb = 8.0;            // and the one that is fully lit
constexpr qint64 kSpeechHoldMs = 320;
constexpr qint64 kPeakHoldMs = 900;
constexpr int kRibbonPoints = 120;

double radians(double degrees)
{
    return degrees * std::numbers::pi / 180.0;
}

// The ribbon's radius for a gain: straight up to about 15 dB, then easing into
// the reach so that nothing runs past it.
double radiusForGain(double gainDb)
{
    const double x = std::tanh(1.2 * gainDb / kFullGainDb) / std::tanh(1.2);
    return kRestR + std::min(x, 1.15) * (x > 0.0 ? kReachOut : kReachIn);
}

double angleForFraction(double f)
{
    return kStart - f * kSpan;
}

QColor withAlpha(QColor color, double alpha)
{
    color.setAlphaF(static_cast<float>(color.alphaF() * std::clamp(alpha, 0.0, 1.0)));
    return color;
}

void strokeArc(QPainter& p, const QRectF& circle, double fromDegrees, double toDegrees,
               const QBrush& brush, double width)
{
    p.setPen(QPen(brush, width, Qt::SolidLine, Qt::RoundCap));
    p.drawArc(circle, qRound(fromDegrees * 16.0), qRound((toDegrees - fromDegrees) * 16.0));
}

QString hzText(double hz)
{
    return hz < 1000.0 ? QString::number(qRound(hz))
                       : QStringLiteral("%1k").arg(QString::number(hz / 1000.0, 'g', 3));
}

class DialAccessible final : public QAccessibleWidget, public QAccessibleValueInterface {
public:
    explicit DialAccessible(AetherVoiceDial* dial)
        : QAccessibleWidget(dial, QAccessible::Slider) {}

    void* interface_cast(QAccessible::InterfaceType type) override
    {
        return type == QAccessible::ValueInterface
            ? static_cast<QAccessibleValueInterface*>(this)
            : QAccessibleWidget::interface_cast(type);
    }
    QString text(QAccessible::Text type) const override
    {
        return type == QAccessible::Value ? dial()->spokenValue() : QAccessibleWidget::text(type);
    }
    QVariant currentValue() const override { return dial()->value(); }
    QVariant minimumValue() const override { return dial()->minimum(); }
    QVariant maximumValue() const override { return dial()->maximum(); }
    QVariant minimumStepSize() const override { return dial()->singleStep(); }
    void setCurrentValue(const QVariant& value) override
    {
        bool ok = false;
        const int wanted = value.toInt(&ok);
        if (ok && dial()->isEnabled()) {
            dial()->setValue(wanted);
        }
    }
    QStringList actionNames() const override
    {
        return QAccessibleWidget::actionNames() << increaseAction() << decreaseAction();
    }
    void doAction(const QString& action) override
    {
        if (action != increaseAction() && action != decreaseAction()) {
            QAccessibleWidget::doAction(action);
        } else if (dial()->isEnabled()) {
            dial()->triggerAction(action == increaseAction()
                ? QAbstractSlider::SliderSingleStepAdd : QAbstractSlider::SliderSingleStepSub);
        }
    }

private:
    AetherVoiceDial* dial() const { return static_cast<AetherVoiceDial*>(widget()); }
};

}  // namespace

struct AetherVoiceDial::Palette {
    QColor ground, accent, bright, hot, peak, ink, soft, muted, line, lineHi;
};

QPointF AetherVoiceDial::Geometry::at(double degrees, double r) const
{
    return {center.x() + radius * r * std::cos(radians(degrees)),
            center.y() - radius * r * std::sin(radians(degrees))};
}

QRectF AetherVoiceDial::Geometry::circle(double r) const
{
    return {center.x() - radius * r, center.y() - radius * r, 2.0 * radius * r, 2.0 * radius * r};
}

AetherVoiceDial::AetherVoiceDial(QWidget* parent)
    : GuardedSlider(Qt::Horizontal, parent)
{
    static const bool factoryInstalled = [] {
        QAccessible::installFactory([](const QString& key, QObject* object) -> QAccessibleInterface* {
            return key == QLatin1String("AetherSDR::AetherVoiceDial")
                ? new DialAccessible(static_cast<AetherVoiceDial*>(object)) : nullptr;
        });
        return true;
    }();
    Q_UNUSED(factoryInstalled);

    setRange(0, 100);
    setSingleStep(1);
    setPageStep(10);
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setDragValuePopupEnabled(false);  // the numeral is the readout

    m_clock.start();
    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, [this]() { frame(m_clock.elapsed()); });

    const auto* hints = QGuiApplication::styleHints()->accessibility();
    setMotionPreference(hints->motionPreference());
    connect(hints, &QAccessibilityHints::motionPreferenceChanged,
            this, &AetherVoiceDial::setMotionPreference);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this]() {
        m_backdropStale = true;
        update();
    });
}

QSize AetherVoiceDial::sizeHint() const
{
    return {440, 300};
}

QSize AetherVoiceDial::minimumSizeHint() const
{
    return {240, 170};
}

void AetherVoiceDial::setSource(Source source)
{
    m_source = std::move(source);
}

void AetherVoiceDial::setRunning(bool running)
{
    if (m_running == running) {
        return;
    }
    m_running = running;
    settle();
    m_backdropStale = true;
    updateTimer();
    update();
}

void AetherVoiceDial::setBand(int lowHz, int highHz)
{
    if (highHz <= lowHz || (lowHz == m_lowHz && highHz == m_highHz)) {
        return;
    }
    m_lowHz = lowHz;
    m_highHz = highHz;
    m_backdropStale = true;
    update();
}

void AetherVoiceDial::setMotionPreference(Qt::MotionPreference preference)
{
    m_motionReduced = preference == Qt::MotionPreference::ReducedMotion;
    m_trail.fill({});
    update();
}

QString AetherVoiceDial::spokenValue() const
{
    if (value() == minimum()) {
        return tr("%1 percent, Natural").arg(value());
    }
    if (value() == maximum()) {
        return tr("%1 percent, Pile-up").arg(value());
    }
    return value() <= 50 ? tr("%1 percent, toward Natural").arg(value())
                         : tr("%1 percent, toward Pile-up").arg(value());
}

bool AetherVoiceDial::isPolling() const
{
    return m_timer->isActive();
}

bool AetherVoiceDial::isAnimating() const
{
    return m_timer->isActive() && m_timer->interval() == kFrameMs;
}

// ── Readings ────────────────────────────────────────────────────────────

// The resting state: no gain on any band, an empty ring.
void AetherVoiceDial::settle()
{
    m_hearing = false;
    m_lastSpeechMs = -1;
    m_gainDb.fill(0.0f);
    m_light.fill(0.0f);
    m_envelope = 0.0f;
    m_peak = 0.0f;
    m_trail.fill({});
}

void AetherVoiceDial::updateTimer()
{
    if (!isVisible() || !lit()) {
        m_timer->stop();
    } else if (!m_timer->isActive()) {
        m_timer->start(m_hearing ? kFrameMs : kWatchMs);
    }
}

void AetherVoiceDial::frame(qint64 nowMs)
{
    if (!lit() || !m_source.live) {
        return;
    }
    // Qt sends no hideEvent for a minimized or covered window.
    const QWindow* handle = window()->windowHandle();
    if (handle && !handle->isExposed()) {
        m_timer->setInterval(kWatchMs);
        return;
    }

    ClarityLive live;
    const bool fresh = m_source.live(live) && live.hops != m_hops && live.bands > 0;
    // Another set of bands (the filter moved, or new weights): what is kept by
    // band no longer belongs to these pitches.
    const bool relaid = fresh && (live.bands != m_bands || live.hz[0] != m_hz[0]);
    if (relaid) {
        m_trail.fill({});
    }
    if (fresh) {
        m_hops = live.hops;
        m_bands = live.bands;
        std::copy_n(live.hz.begin(), live.bands, m_hz.begin());
        setBand(live.lowHz, live.highHz);
        if (live.speech) {
            m_lastSpeechMs = nowMs;
        }
    }
    const float envelopeDb = m_source.takeEnvelopeDb ? m_source.takeEnvelopeDb() : -120.0f;
    const bool hearing = m_lastSpeechMs >= 0 && nowMs - m_lastSpeechMs <= kSpeechHoldMs;

    // Toward the reading: quickly up, slower down. Without speech there is
    // nothing to shape, so toward rest.
    const auto toward = [this](float from, float to, float up, float down) {
        return m_motionReduced ? to : from + (to > from ? up : down) * (to - from);
    };
    float moving = 0.0f;
    for (std::size_t b = 0; b < static_cast<std::size_t>(m_bands); ++b) {
        if (fresh || !hearing) {
            const float gain = hearing ? live.gainDb[b] : 0.0f;
            const float light = hearing
                ? std::clamp(static_cast<float>((static_cast<double>(live.levelDb[b]) - kQuietDb)
                                                / (kLoudDb - kQuietDb)), 0.0f, 1.0f)
                : 0.0f;
            m_gainDb[b] = relaid ? gain
                                 : toward(m_gainDb[b], gain, 0.6f, hearing ? 0.4f : 0.16f);
            m_light[b] = relaid ? light
                                : toward(m_light[b], light, 0.7f, hearing ? 0.35f : 0.16f);
        }
        moving = std::max({moving, std::abs(m_gainDb[b]) / 10.0f, m_light[b]});
    }
    const float envelope = hearing
        ? std::clamp(1.0f + envelopeDb / static_cast<float>(kEnvelopeRangeDb), 0.0f, 1.0f) : 0.0f;
    m_envelope = toward(m_envelope, envelope, 0.8f, 0.25f);
    if (envelope >= m_peak) {
        m_peak = envelope;
        m_peakMs = nowMs;
    } else if (nowMs - m_peakMs > kPeakHoldMs) {
        m_peak = m_motionReduced ? envelope : std::max(envelope, m_peak - 0.03f);
    }

    const bool wasHearing = m_hearing;
    m_hearing = hearing || moving > 0.02f || m_envelope > 0.02f || m_peak > 0.02f;
    if (!m_hearing && wasHearing) {
        settle();
    }
    if (m_hearing && !m_motionReduced) {
        m_trail[static_cast<std::size_t>(m_trailAt)] = ribbon(geometryFor(size()));
        m_trailAt = (m_trailAt + 1) % kTrail;
    }
    const int interval = m_hearing ? kFrameMs : kWatchMs;
    if (m_timer->isActive() && m_timer->interval() != interval) {
        m_timer->setInterval(interval);
    }
    if (m_hearing || wasHearing) {
        update();
    }
}

// ── Geometry ────────────────────────────────────────────────────────────

AetherVoiceDial::Geometry AetherVoiceDial::geometryFor(const QSizeF& size) const
{
    constexpr double kSide = 30.0;
    constexpr double kTop = 16.0;
    constexpr double kBottom = 26.0;
    const double drop = std::sin(radians(-kEnd));
    const double r = std::max(40.0, std::min((size.width() - 2.0 * kSide) / 2.0,
                                             (size.height() - kTop - kBottom) / (1.0 + drop)));
    const double used = r * (1.0 + drop) + kTop + kBottom;
    return {{size.width() / 2.0, (size.height() - used) / 2.0 + kTop + r}, r};
}

// The scale is closer to the ear's than a linear one, over the band the stage
// sends, so 2.4 kHz and 6 kHz both fill the arc.
double AetherVoiceDial::angleForHz(double hz) const
{
    const auto warp = [](double f) { return std::log(1.0 + std::max(f, 0.0) / 700.0); };
    const double low = warp(m_lowHz);
    const double high = warp(m_highHz);
    return angleForFraction(high > low ? (warp(hz) - low) / (high - low) : 0.0);
}

int AetherVoiceDial::samplesPerBand() const
{
    return std::max(2, kRibbonPoints / std::max(1, m_bands));
}

// The gains as a smooth line through every band inside the sent band. The
// outermost ones hold out to its edges.
QPolygonF AetherVoiceDial::ribbon(const Geometry& g) const
{
    struct Knot {
        double angle;
        double gain;
    };
    std::array<Knot, ClarityLive::kMaxBands + 4> knots{};
    std::size_t n = 0;
    const auto add = [&](double angle, double gain) { knots[n++] = {angle, gain}; };
    add(kStart + 2.0, 0.0);
    add(kStart, 0.0);
    for (std::size_t b = 0; b < static_cast<std::size_t>(m_bands); ++b) {
        const double angle = angleForHz(static_cast<double>(m_hz[b]));
        if (angle < kStart - kEdge && angle > kEnd + kEdge) {
            add(angle, static_cast<double>(m_gainDb[b]));
        }
    }
    knots[0].gain = knots[1].gain = knots[n > 2 ? 2 : 1].gain;
    const double last = knots[n - 1].gain;
    add(kEnd, last);
    add(kEnd - 2.0, last);

    const int samples = samplesPerBand();
    QPolygonF line;
    line.reserve(static_cast<qsizetype>(n) * samples + 1);
    for (std::size_t i = 1; i + 2 < n; ++i) {
        for (int s = 0; s < samples; ++s) {
            const double t = static_cast<double>(s) / samples;
            const double p0 = knots[i - 1].gain;
            const double p1 = knots[i].gain;
            const double p2 = knots[i + 1].gain;
            const double p3 = knots[i + 2].gain;
            const double gain = 0.5 * (2.0 * p1 + (p2 - p0) * t
                                       + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t * t
                                       + (3.0 * p1 - p0 - 3.0 * p2 + p3) * t * t * t);
            line << g.at(std::lerp(knots[i].angle, knots[i + 1].angle, t), radiusForGain(gain));
        }
    }
    line << g.at(kEnd, radiusForGain(last));
    return line;
}

// ── Painting ────────────────────────────────────────────────────────────

AetherVoiceDial::Palette AetherVoiceDial::palette() const
{
    const auto token = [this](const char* name) {
        return ThemeManager::instance().color(this, QString::fromLatin1(name));
    };
    return {token("color.canon.ground"), token("color.canon.cyan"), token("color.canon.aqua"),
            token("color.canon.sparkHot"), token("color.meter.gainReduction"), token("color.canon.ink"),
            token("color.canon.inkSoft"), token("color.canon.muted"), token("color.canon.line"),
            token("color.canon.lineHi")};
}

// A soft dot of light, drawn unscaled wherever a point glows.
void AetherVoiceDial::renderGlow(const Palette& c, double radius)
{
    const qreal dpr = devicePixelRatioF();
    m_glow = QPixmap(QSize(2 * qCeil(radius), 2 * qCeil(radius)) * dpr);
    m_glow.setDevicePixelRatio(dpr);
    m_glow.fill(Qt::transparent);
    QPainter p(&m_glow);
    QRadialGradient g(radius, radius, radius);
    g.setColorAt(0.0, withAlpha(c.accent, 0.95));
    g.setColorAt(0.22, withAlpha(c.accent, 0.45));
    g.setColorAt(0.55, withAlpha(c.accent, 0.12));
    g.setColorAt(1.0, withAlpha(c.accent, 0.0));
    p.fillRect(QRectF(0.0, 0.0, 2.0 * radius, 2.0 * radius), g);
}

void AetherVoiceDial::renderBackdrop()
{
    const qreal dpr = devicePixelRatioF();
    m_backdrop = QPixmap(size() * dpr);
    m_backdrop.setDevicePixelRatio(dpr);
    m_backdrop.fill(Qt::transparent);
    m_backdropStale = false;

    const Palette c = palette();
    const Geometry g = geometryFor(size());
    renderGlow(c, std::clamp(g.radius * 0.11, 12.0, 32.0));
    const bool on = lit();
    QPainter p(&m_backdrop);
    p.setRenderHint(QPainter::Antialiasing);

    // The field: a deep disc that the light sits in, dissolving toward the
    // open end of the arc.
    QImage disc(m_backdrop.size(), QImage::Format_ARGB32_Premultiplied);
    disc.setDevicePixelRatio(dpr);
    disc.fill(Qt::transparent);
    {
        QPainter d(&disc);
        d.setRenderHint(QPainter::Antialiasing);
        d.setPen(Qt::NoPen);
        QRadialGradient field(g.center, g.radius);
        field.setColorAt(0.0, withAlpha(c.ground, 0.95));
        field.setColorAt(0.50, withAlpha(c.ground, 0.85));
        field.setColorAt(1.0, withAlpha(c.ground, 0.30));
        d.setBrush(field);
        d.drawEllipse(g.circle(1.0));
        if (on) {
            QRadialGradient bloom(g.center, g.radius);
            bloom.setColorAt(0.34, withAlpha(c.accent, 0.0));
            bloom.setColorAt(kRestR, withAlpha(c.accent, 0.13));
            bloom.setColorAt(0.92, withAlpha(c.accent, 0.0));
            d.setBrush(bloom);
            d.drawEllipse(g.circle(1.0));
        }
        QLinearGradient open(QPointF(0.0, g.center.y()), g.at(kEnd, 1.0));
        open.setFinalStop(0.0, g.at(kEnd, 1.0).y() + 4.0);
        open.setColorAt(0.0, Qt::black);
        open.setColorAt(1.0, Qt::transparent);
        d.setCompositionMode(QPainter::CompositionMode_DestinationIn);
        d.fillRect(QRectF(QPointF(0.0, 0.0), QSizeF(size())), open);
    }
    p.drawImage(0, 0, disc);

    // Frequency scale: hairlines across the field, labels inside it.
    QFont small = font();
    small.setPixelSize(std::clamp(qRound(g.radius * 0.062), 10, 13));
    p.setFont(small);
    const QFontMetricsF metrics(small);
    const auto mark = [&](double hz, bool label) {
        const double angle = angleForHz(hz);
        p.setPen(QPen(withAlpha(c.lineHi, 0.35), 1.0));
        p.drawLine(g.at(angle, 0.52), g.at(angle, 0.87));
        if (label) {
            const QString text = hzText(hz);
            const QPointF at = g.at(angle, kScaleR);
            p.setPen(c.soft);
            p.drawText(QRectF(at.x() - 24.0, at.y() - 9.0, 48.0, 18.0), Qt::AlignCenter, text);
        }
    };
    if (m_highHz > m_lowHz) {
        mark(m_lowHz, true);
        mark(m_highHz, true);
        double last = angleForHz(m_lowHz);
        for (const double hz : {500.0, 1000.0, 2000.0, 3000.0, 4000.0, 5000.0}) {
            if (hz <= m_lowHz * 1.4 || hz >= m_highHz * 0.95) {
                continue;
            }
            const double angle = angleForHz(hz);
            // Labels keep clear of each other and of the top edge's.
            const double room = std::numbers::pi / 180.0 * g.radius * kScaleR;
            const double need = metrics.height() * 1.9;
            const bool label = (last - angle) * room > need
                && (angle - angleForHz(m_highHz)) * room > need;
            mark(hz, label);
            if (label) {
                last = angle;
            }
        }
    }

    // The resting arc, and the envelope ring's track.
    strokeArc(p, g.circle(kRestR), kStart, kEnd, withAlpha(c.lineHi, on ? 0.9 : 1.0), 1.0);
    strokeArc(p, g.circle(1.0), kStart, kEnd, withAlpha(c.lineHi, 0.8), 1.0);

    // The control: its track, and light up to the value.
    const double at = angleForFraction((value() - minimum())
                                       / static_cast<double>(std::max(1, maximum() - minimum())));
    strokeArc(p, g.circle(kControlR), kStart, kEnd, withAlpha(c.lineHi, 0.55), 5.0);
    if (at < kStart) {
        const QColor sweep = on ? c.accent : c.muted;
        QConicalGradient light(g.center, kEnd - 40.0);
        const auto stop = [](double degrees) { return (degrees - kEnd + 40.0) / 360.0; };
        light.setColorAt(stop(kStart), withAlpha(sweep, on ? 0.25 : 0.35));
        light.setColorAt(stop(at), withAlpha(sweep, on ? 1.0 : 0.6));
        if (on) {
            p.setOpacity(0.10);
            strokeArc(p, g.circle(kControlR), kStart, at, light, 19.0);
            p.setOpacity(0.20);
            strokeArc(p, g.circle(kControlR), kStart, at, light, 11.0);
            p.setOpacity(1.0);
        }
        strokeArc(p, g.circle(kControlR), kStart, at, light, 4.0);
    }

    // 50, where everyday DX begins, and 75, the default.
    for (const int percent : {50, 75}) {
        const double angle = angleForFraction(percent / 100.0);
        p.setPen(QPen(c.soft, 1.2));
        p.drawLine(g.at(angle, 0.955), g.at(angle, 0.985));
        const QPointF text = g.at(angle, 1.0 + 11.0 / g.radius);
        p.setPen(c.muted);
        p.drawText(QRectF(text.x() - 20.0, text.y() - 9.0, 40.0, 18.0), Qt::AlignCenter,
                   QString::number(percent));
    }

    // The thumb.
    const QPointF thumb = g.at(at, kControlR);
    if (on) {
        const double side = m_glow.width() / dpr;
        p.drawPixmap(QPointF(thumb.x() - side / 2.0, thumb.y() - side / 2.0), m_glow);
    }
    p.setPen(QPen(on ? c.accent : c.muted, 2.0));
    p.setBrush(on ? c.hot : c.ground);
    p.drawEllipse(thumb, 6.5, 6.5);
    p.setBrush(Qt::NoBrush);
    if (hasFocus()) {
        p.setPen(QPen(c.ink, 2.0));
        p.drawEllipse(thumb, 12.0, 12.0);
    }

    // The ends, in words.
    p.setPen(c.soft);
    const QPointF left = g.at(kStart, kControlR);
    const QPointF right = g.at(kEnd, kControlR);
    QFont ends = font();
    ends.setPixelSize(12);
    p.setFont(ends);
    p.drawText(QRectF(left.x() - 60.0, left.y() + 12.0, 120.0, 18.0), Qt::AlignCenter, tr("Natural"));
    p.drawText(QRectF(right.x() - 60.0, right.y() + 12.0, 120.0, 18.0), Qt::AlignCenter, tr("Pile-up"));

    // The numeral.
    QFont big = font();
    big.setPixelSize(std::max(24, qRound(g.radius * 0.33)));
    big.setWeight(QFont::DemiBold);
    big.setLetterSpacing(QFont::PercentageSpacing, 96.0);
    QFont unit = font();
    unit.setPixelSize(std::max(12, qRound(g.radius * 0.11)));
    const QString number = QString::number(value());
    const QFontMetricsF bigMetrics(big);
    const QFontMetricsF unitMetrics(unit);
    const double width = bigMetrics.horizontalAdvance(number);
    const double capTop = g.center.y() - g.radius * 0.06 - bigMetrics.capHeight() / 2.0;
    p.setFont(big);
    p.setPen(on ? c.ink : c.muted);
    p.drawText(QPointF(g.center.x() - width / 2.0, capTop + bigMetrics.capHeight()), number);
    p.setFont(unit);
    p.setPen(on ? c.accent : c.muted);
    p.drawText(QPointF(g.center.x() - unitMetrics.horizontalAdvance(QLatin1Char('%')) / 2.0,
                       capTop + bigMetrics.capHeight() + unitMetrics.capHeight() + g.radius * 0.07),
               QStringLiteral("%"));
}

void AetherVoiceDial::paintField(QPainter& p, const Geometry& g, const Palette& c)
{
    const double drive = value() / 100.0;
    if (!m_hearing) {
        // At rest: one still line of light.
        p.setOpacity(0.10);
        strokeArc(p, g.circle(kRestR), kStart, kEnd, c.accent, 9.0);
        p.setOpacity(0.75);
        strokeArc(p, g.circle(kRestR), kStart, kEnd, c.accent, 1.6);
        p.setOpacity(1.0);
        return;
    }
    const QPolygonF line = ribbon(g);

    // Where the voice was over the last frames, oldest first, one device pixel
    // wide.
    p.setBrush(Qt::NoBrush);
    for (int i = 0; i < kTrail; ++i) {
        const QPolygonF& past = m_trail[static_cast<std::size_t>((m_trailAt + i) % kTrail)];
        if (past.isEmpty()) {
            continue;
        }
        const double age = static_cast<double>(i + 1) / kTrail;
        QPen pen(withAlpha(c.accent, 0.08 + 0.34 * age * age), 1.0);
        pen.setCosmetic(true);
        p.setPen(pen);
        p.drawPolyline(past);
    }

    // The band's own voice is its light, around the arc: in the line, and
    // between the line and the resting arc, one sector from band to band.
    QConicalGradient core(g.center, kEnd - 40.0);
    const auto stop = [](double degrees) { return (degrees - kEnd + 40.0) / 360.0; };
    const auto body = [&](double light) {
        return withAlpha(c.accent, 0.05 + (0.35 + 0.20 * drive) * light);
    };
    double from = kStart;
    double fromLight = m_bands > 0 ? static_cast<double>(m_light[0]) : 0.0;
    double loudest = 0.0;
    qsizetype first = 0;
    const auto sector = [&](double to, double toLight, qsizetype lastPoint) {
        QPainterPath path(g.at(from, kRestR));
        for (qsizetype i = first; i <= lastPoint; ++i) {
            path.lineTo(line[i]);
        }
        path.arcTo(g.circle(kRestR), to, from - to);
        path.closeSubpath();
        QLinearGradient light(g.at(from, kRestR), g.at(to, kRestR));
        light.setColorAt(0.0, body(fromLight));
        light.setColorAt(1.0, body(toLight));
        p.fillPath(path, light);
        from = to;
        fromLight = toLight;
        first = lastPoint;
    };
    const int samples = samplesPerBand();
    for (std::size_t b = 0; b < static_cast<std::size_t>(m_bands); ++b) {
        const double angle = angleForHz(static_cast<double>(m_hz[b]));
        const double light = static_cast<double>(m_light[b]);
        if (angle >= kStart - kEdge) {
            fromLight = light;
        } else if (angle > kEnd + kEdge) {
            core.setColorAt(stop(angle), withAlpha(c.accent, 0.45 + 0.55 * light));
            sector(angle, light, first + samples);
            loudest = std::max(loudest, light);
        }
    }
    sector(kEnd, fromLight, line.size() - 1);

    // The line's halo, wider and brighter as the amount goes up. Too soft to
    // need every point.
    QPolygonF coarse;
    coarse.reserve(line.size() / 3 + 2);
    for (qsizetype i = 0; i < line.size(); i += 3) {
        coarse << line[i];
    }
    coarse << line.last();
    p.setPen(QPen(withAlpha(c.accent, (0.10 + 0.08 * drive) * loudest), 9.0 + 6.0 * drive,
                  Qt::SolidLine, Qt::FlatCap, Qt::BevelJoin));
    p.drawPolyline(coarse);
    p.setPen(QPen(withAlpha(c.accent, (0.24 + 0.14 * drive) * loudest), 4.5,
                  Qt::SolidLine, Qt::FlatCap, Qt::BevelJoin));
    p.drawPolyline(coarse);

    // One filament per band, its tip as bright as the voice there.
    for (std::size_t b = 0; b < static_cast<std::size_t>(m_bands); ++b) {
        const double angle = angleForHz(static_cast<double>(m_hz[b]));
        if (angle >= kStart - kEdge || angle <= kEnd + kEdge) {
            continue;
        }
        const double light = static_cast<double>(m_light[b]);
        const QPointF tip = g.at(angle, radiusForGain(static_cast<double>(m_gainDb[b])));
        p.setPen(QPen(withAlpha(c.bright, 0.12 + 0.68 * light), 1.0 + 0.5 * drive));
        p.drawLine(g.at(angle, kRestR), tip);
        const double side = m_glow.width() / m_glow.devicePixelRatio();
        p.setOpacity(light * (0.45 + 0.55 * drive));
        p.drawPixmap(QPointF(tip.x() - side / 2.0, tip.y() - side / 2.0), m_glow);
        p.setOpacity(1.0);
    }

    // The line itself, finer as the amount goes up, and the tips on it.
    p.setPen(QPen(core, 2.6 - 0.8 * drive, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPolyline(line);
    p.setPen(Qt::NoPen);
    for (std::size_t b = 0; b < static_cast<std::size_t>(m_bands); ++b) {
        const double angle = angleForHz(static_cast<double>(m_hz[b]));
        if (angle >= kStart - kEdge || angle <= kEnd + kEdge) {
            continue;
        }
        const double light = static_cast<double>(m_light[b]);
        p.setBrush(withAlpha(c.hot, 0.25 + 0.75 * light));
        const double dot = 1.1 + (0.8 + 0.6 * drive) * light;
        p.drawEllipse(g.at(angle, radiusForGain(static_cast<double>(m_gainDb[b]))), dot, dot);
    }
    p.setBrush(Qt::NoBrush);
}

void AetherVoiceDial::paintEnvelope(QPainter& p, const Geometry& g, const Palette& c) const
{
    if (!m_hearing) {
        return;
    }
    if (m_envelope > 0.0f) {
        const double to = angleForFraction(static_cast<double>(m_envelope));
        strokeArc(p, g.circle(1.0), kStart, to, withAlpha(c.bright, 0.18), 6.0);
        strokeArc(p, g.circle(1.0), kStart, to, withAlpha(c.bright, 0.95), 1.8);
    }
    if (m_peak > 0.02f) {
        const double peak = angleForFraction(static_cast<double>(m_peak));
        p.setPen(QPen(withAlpha(c.peak, 0.25), 7.0, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(g.at(peak, 0.985), g.at(peak, 1.015));
        p.setPen(QPen(c.peak, 2.4, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(g.at(peak, 0.975), g.at(peak, 1.025));
    }
}

void AetherVoiceDial::paintEvent(QPaintEvent*)
{
    if (m_backdropStale || m_backdrop.isNull()
        || m_backdrop.size() != (QSizeF(size()) * devicePixelRatioF()).toSize()
        || !qFuzzyCompare(m_backdrop.devicePixelRatio(), devicePixelRatioF())) {
        renderBackdrop();
    }
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.drawPixmap(0, 0, m_backdrop);
    if (!lit()) {
        return;
    }
    const Geometry g = geometryFor(size());
    const Palette c = palette();
    paintField(p, g, c);
    paintEnvelope(p, g, c);
}

// ── Events ──────────────────────────────────────────────────────────────

void AetherVoiceDial::showEvent(QShowEvent* event)
{
    GuardedSlider::showEvent(event);
    updateTimer();
}

void AetherVoiceDial::hideEvent(QHideEvent* event)
{
    GuardedSlider::hideEvent(event);
    settle();
    updateTimer();
}

void AetherVoiceDial::changeEvent(QEvent* event)
{
    GuardedSlider::changeEvent(event);
    if (event->type() == QEvent::EnabledChange || event->type() == QEvent::FontChange) {
        m_backdropStale = true;
        updateTimer();
    }
}

void AetherVoiceDial::focusInEvent(QFocusEvent* event)
{
    m_backdropStale = true;
    GuardedSlider::focusInEvent(event);
}

void AetherVoiceDial::focusOutEvent(QFocusEvent* event)
{
    m_backdropStale = true;
    GuardedSlider::focusOutEvent(event);
}

void AetherVoiceDial::sliderChange(SliderChange change)
{
    m_backdropStale = true;
    GuardedSlider::sliderChange(change);
}

void AetherVoiceDial::setValueFromPoint(const QPointF& point)
{
    const Geometry g = geometryFor(size());
    const QPointF d = point - g.center;
    double angle = std::atan2(-d.y(), d.x()) * 180.0 / std::numbers::pi;
    if (angle < -90.0) {
        angle += 360.0;  // the lower left belongs to the start
    }
    const double fraction = std::clamp((kStart - angle) / kSpan, 0.0, 1.0);
    setValue(minimum() + qRound(fraction * (maximum() - minimum())));
}

// The arc is the slider: a press on it, not in the field inside, takes it.
void AetherVoiceDial::mousePressEvent(QMouseEvent* event)
{
    const Geometry g = geometryFor(size());
    const QPointF d = event->position() - g.center;
    if (ControlsLock::isLocked() || event->button() != Qt::LeftButton
        || std::hypot(d.x(), d.y()) < 0.84 * g.radius) {
        event->ignore();
        return;
    }
    setSliderDown(true);
    setValueFromPoint(event->position());
    event->accept();
}

void AetherVoiceDial::mouseMoveEvent(QMouseEvent* event)
{
    if (!isSliderDown() || ControlsLock::isLocked()) {
        event->ignore();
        return;
    }
    setValueFromPoint(event->position());
    event->accept();
}

void AetherVoiceDial::mouseReleaseEvent(QMouseEvent* event)
{
    setSliderDown(false);
    event->accept();
}

}  // namespace AetherSDR
