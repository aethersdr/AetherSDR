#include "StageControls.h"

#include "CanonIndicators.h"
#include "CompView.h"
#include "MeterSmoother.h"
#include "StageLight.h"
#include "Theme.h"
#include "core/ThemeManager.h"

#include <QAccessibleWidget>
#include <QLabel>
#include <QLineEdit>
#include <QLinearGradient>
#include <QPainter>
#include <QRadialGradient>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace AetherSDR {

using namespace stagelight;

namespace {

constexpr const char* kValueStyle =
    "QLineEdit { background: transparent; color: {{color.canon.ink}}; border: 1px solid transparent; "
    "border-radius: 3px; padding: 0; selection-background-color: {{color.canon.cyan}}; "
    "selection-color: {{color.canon.onAccent}}; }"
    "QLineEdit:focus { background: {{color.canon.control}}; border: 1px solid {{color.canon.cyan}}; }"
    "QLineEdit:disabled { color: {{color.canon.muted}}; }";

constexpr double kFloorDb = -60.0;

QFont sized(const QWidget* w, int px, QFont::Weight weight = QFont::Normal)
{
    QFont font = w->font();
    font.setPixelSize(px);
    font.setWeight(weight);
    return font;
}

// One vertical level: a thin track, the level as a line of light from `bottom`,
// which for a reduction is the upper end.
void drawLevel(QPainter& p, const Palette& c, double x, double top, double bottom, double levelY,
               const QColor& color)
{
    p.setPen(QPen(withAlpha(c.lineHi, 0.8), 3.0, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(QPointF(x, top), QPointF(x, bottom));
    if ((bottom > top ? bottom - levelY : levelY - bottom) <= 0.5) {
        return;
    }
    drawLightBar(p, QPointF(x, bottom), QPointF(x, levelY), color, 3.0);
}

}  // namespace

namespace stagelight {

void drawHandle(QPainter& p, const Palette& c, double x, double y, bool focused)
{
    QRadialGradient glow(QPointF(x, y), 15.0);
    glow.setColorAt(0.0, withAlpha(c.accent, 0.45));
    glow.setColorAt(1.0, withAlpha(c.accent, 0.0));
    p.setPen(Qt::NoPen);
    p.setBrush(glow);
    p.drawEllipse(QPointF(x, y), 15.0, 15.0);
    p.setPen(QPen(c.accent, 1.4));
    p.setBrush(c.hot);
    p.drawRoundedRect(QRectF(x - 9.0, y - 3.0, 18.0, 6.0), 3.0, 3.0);
    p.setBrush(Qt::NoBrush);
    if (focused) {
        p.setPen(QPen(c.ink, 2.0));
        p.drawRoundedRect(QRectF(x - 13.0, y - 7.0, 26.0, 14.0), 7.0, 7.0);
    }
}

void drawTick(QPainter& p, const Palette& c, double y, double textLeft, double textWidth,
              Qt::Alignment align, const QString& text, double lineFrom, double lineTo)
{
    p.setPen(c.muted);
    p.drawText(QRectF(textLeft, y - 7.0, textWidth, 14.0), align | Qt::AlignVCenter, text);
    p.setPen(QPen(c.lineHi, 1.0));
    p.drawLine(QPointF(lineFrom, y), QPointF(lineTo, y));
}

void styleToggle(QWidget* button)
{
    ThemeManager::instance().applyStyleSheet(button, QStringLiteral(
        "QPushButton { background: {{color.canon.key|color.canon.nested}}; color: {{color.canon.inkSoft}}; "
        "border: 1px solid {{color.canon.lineHi}}; border-radius: 6px; font-size: 11px; "
        "font-weight: 600; padding: 2px 7px; min-width: 18px; }"
        "QPushButton:hover { color: {{color.canon.aqua}}; border-color: {{color.canon.cyan}}; }"
        "QPushButton:checked { background: {{color.canon.keyOn|color.canon.control}}; "
        "color: {{color.canon.keyOnInk|color.canon.cyan}}; "
        "border: 1px solid {{color.canon.cyan}}; }"
        "QPushButton:disabled { color: {{color.canon.muted}}; border-color: {{color.canon.line}}; }"
        "QPushButton:focus { border: 2px solid {{color.canon.ink}}; padding: 1px 6px; }"));
}

void styleChip(QWidget* button, const QString& on)
{
    // Red and amber are not readable on a key lit in blue: those chips go dark.
    const bool blue = on == QLatin1String("color.canon.cyan");
    const QString fill = blue ? QStringLiteral("color.canon.keyOn") : QStringLiteral("color.canon.keyOnDark");
    const QString ink = blue ? QStringLiteral("color.canon.keyOnInk|") + on : on;
    ThemeManager::instance().applyStyleSheet(button, QStringLiteral(
        "QPushButton { background: {{color.canon.key|color.canon.nested}}; color: {{color.canon.inkSoft}}; "
        "border: 1px solid {{color.canon.lineHi}}; border-radius: 6px; font-size: 10px; "
        "font-weight: 600; padding: 1px 3px; }"
        "QPushButton:hover { color: {{color.canon.ink}}; border-color: {{color.canon.cyan}}; }"
        "QPushButton:checked { background: {{%2|color.canon.nested}}; color: {{%3}}; "
        "border: 1px solid {{%1}}; }"
        "QPushButton:focus { border: 2px solid {{color.canon.ink}}; padding: 0px 2px; }").arg(on, fill, ink));
}

void styleLamp(QWidget* lamp, bool lit, const QString& on)
{
    const QString line = lit ? on : QStringLiteral("color.canon.line");
    ThemeManager::instance().applyStyleSheet(lamp, QStringLiteral(
        // Lit is filled with dark text: told from unlit without its color.
        "* { background: %1; color: {{%2}}; border: 1px solid {{%3}}; border-radius: 6px; "
        "font-size: 10px; font-weight: 600; padding: 1px 3px; }"
        "QPushButton:focus { border: 2px solid {{color.canon.ink}}; padding: 0px 2px; }")
        .arg(lit ? QStringLiteral("{{%1}}").arg(on) : QStringLiteral("transparent"),
             lit ? QStringLiteral("color.canon.ground") : QStringLiteral("color.canon.muted"), line));
}

void styleField(QWidget* field)
{
    applyCanonSheet(field, [] {
        return QStringLiteral(
            "QAbstractSpinBox { background: {{color.canon.nested}}; color: {{color.canon.ink}}; "
            "border: 1px solid {{color.canon.line}}; border-radius: 5px; font-size: 11px; "
            "selection-background-color: {{color.canon.cyan}}; "
            "selection-color: {{color.canon.onAccent}}; }"
            "QAbstractSpinBox:hover { border-color: {{color.canon.lineHi}}; }"
            "QAbstractSpinBox:focus { border: 1px solid {{color.canon.cyan}}; }"
            "QAbstractSpinBox:disabled { color: {{color.canon.muted}}; }")
            + canonSpinArrowRules();
    });
}

void styleSlider(QWidget* slider)
{
    applyPrimarySliderStyle(slider);
    ThemeManager::instance().applyStyleSheet(slider, primarySliderStyleTemplate() + QStringLiteral(
        "QSlider::handle:horizontal:focus { width: 10px; height: 10px; margin: -5px 0; "
        "background: {{color.canon.cyan}}; border: 2px solid {{color.canon.ink}}; border-radius: 7px; }"));
}

}  // namespace stagelight

// ── Knob ────────────────────────────────────────────────────────────────

LightKnob::LightKnob(const QString& label, QWidget* parent)
    : ClientCompKnob(parent)
{
    setCenterLabelMode(true);
    setLabel(label);
    setMinimumSize(58, 66);
    setMaximumHeight(80);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    ThemeManager::instance().applyStyleSheet(findChild<QLineEdit*>(), QString::fromLatin1(kValueStyle));
}

void LightKnob::setLit(bool lit)
{
    if (m_lit != lit) {
        m_lit = lit;
        update();
    }
}

void LightKnob::setMain()
{
    m_main = true;
    setMinimumSize(88, 88);
    setMaximumHeight(QWIDGETSIZE_MAX);
    placeValue();
}

void LightKnob::paintEvent(QPaintEvent*)
{
    const Palette c = paletteFor(this);
    const bool lit = m_lit && isEnabled();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);

    // The ring keeps ClientCompKnob's place, whose value stands in its gap.
    const double diameter = std::min(width() - 4, height() - 4);
    const QPointF center(width() / 2.0, diameter / 2.0);
    const double radius = diameter / 2.0 - (m_main ? 10.0 : 6.5);
    const QRectF ring(center.x() - radius, center.y() - radius, 2.0 * radius, 2.0 * radius);
    constexpr double kFrom = 225.0;
    constexpr double kSweep = 270.0;
    const auto degreesAt = [](double norm) { return kFrom - kSweep * norm; };
    const auto stroke = [&](double from, double to, const QBrush& brush, double width) {
        p.setPen(QPen(brush, width, Qt::SolidLine, Qt::RoundCap));
        p.drawArc(ring, qRound(from * 16.0), qRound((to - from) * 16.0));
    };
    const double thick = m_main ? 1.7 : 1.0;
    stroke(degreesAt(0.0), degreesAt(1.0), withAlpha(c.lineHi, 0.75), 2.4 * thick);

    // Light from the start, or from 0 on a range that has it inside.
    const double origin = static_cast<double>(originNorm());
    const double value = static_cast<double>(norm());
    const double from = degreesAt(origin);
    const double to = degreesAt(value);
    const QColor sweep = lit ? c.accent : c.muted;
    if (std::abs(from - to) > 0.5) {
        if (lit) {
            stroke(from, to, withAlpha(sweep, 0.12), 10.0 * thick);
            stroke(from, to, withAlpha(sweep, 0.25), 6.0 * thick);
        }
        stroke(from, to, withAlpha(sweep, lit ? 1.0 : 0.6), 2.4 * thick);
    }
    if (origin > 0.0) {
        const double a = from * std::numbers::pi / 180.0;
        const QPointF way(std::cos(a), -std::sin(a));
        p.setPen(QPen(c.soft, 1.2));
        p.drawLine(center + way * (radius - 6.0), center + way * (radius - 3.0));
    }

    const double a = to * std::numbers::pi / 180.0;
    const QPointF thumb = center + QPointF(std::cos(a), -std::sin(a)) * radius;
    if (lit) {
        QRadialGradient glow(thumb, 8.0 * thick);
        glow.setColorAt(0.0, withAlpha(c.accent, 0.7));
        glow.setColorAt(1.0, withAlpha(c.accent, 0.0));
        p.setPen(Qt::NoPen);
        p.setBrush(glow);
        p.drawEllipse(thumb, 8.0 * thick, 8.0 * thick);
    }
    p.setPen(QPen(sweep, 1.6));
    p.setBrush(lit ? c.hot : c.ground);
    p.drawEllipse(thumb, 3.6 * thick, 3.6 * thick);
    p.setBrush(Qt::NoBrush);
    if (hasFocus()) {
        p.setPen(QPen(c.ink, 2.0));
        p.drawEllipse(thumb, 7.5 * thick, 7.5 * thick);
    }

    if (m_main) {
        p.setFont(sized(this, 12, QFont::DemiBold));
        p.setPen(lit ? c.soft : c.muted);
        p.drawText(QRectF(0.0, center.y() + 0.86 * radius - 8.0, width(), 16.0), Qt::AlignCenter, label());
        return;
    }

    // The name: one size for a row of knobs, less only where it would touch
    // the ring.
    QFont name = sized(this, radius < 24.0 ? 9 : 11, QFont::Medium);
    while (name.pixelSize() > 9
           && QFontMetricsF(name).horizontalAdvance(label()) > 2.0 * radius - 8.0) {
        name.setPixelSize(name.pixelSize() - 1);
    }
    // No smaller than that: a long name on a small knob is drawn narrower.
    const double room = 2.0 * radius - 6.0;
    if (const double wide = QFontMetricsF(name).horizontalAdvance(label()); wide > room) {
        name.setStretch(std::max(75, qFloor(100.0 * room / wide)));
    }
    p.setFont(name);
    p.setPen(lit ? c.soft : c.muted);
    p.drawText(ring, Qt::AlignCenter, label());

    if (!isInlineEditEnabled()) {
        p.setFont(sized(this, 11, QFont::Normal));  // as an editable one's
        p.setPen(isEnabled() ? c.ink : c.muted);
        p.drawText(valueRect(), Qt::AlignCenter, formatValue());
    }
}

void LightKnob::resizeEvent(QResizeEvent* event)
{
    ClientCompKnob::resizeEvent(event);
    placeValue();
}

void LightKnob::placeValue()
{
    auto* value = findChild<QLineEdit*>();
    if (!m_main) {
        // The whole width: "12.00 dB" must fit under a knob in the smallest window.
        value->setGeometry(valueRect());
        return;
    }
    const int diameter = std::min(width() - 4, height() - 4);
    const int px = std::clamp(diameter / 5, 18, 30);
    value->setFont(sized(value, px, QFont::DemiBold));
    const int wide = diameter - 26;
    value->setGeometry((width() - wide) / 2, diameter / 2 - px * 3 / 4, wide, px * 3 / 2);
}

// ── Threshold ───────────────────────────────────────────────────────────

LightThresholdFader::LightThresholdFader(QWidget* parent)
    : ClientCompThresholdFader(parent)
{
    ThemeManager::instance().applyStyleSheet(
        findChild<QLineEdit*>(), QString::fromLatin1(kValueStyle)
                                     + QStringLiteral("QLineEdit { font-size: 10px; font-weight: 600; }"));
    ThemeManager::instance().applyStyleSheet(findChild<QLabel*>(), QStringLiteral(
        "QLabel { color: {{color.canon.inkSoft}}; font-size: 9px; font-weight: 600; "
        "background: transparent; border: none; }"));
    setFixedWidth(width() + 6);  // for the whole value
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
            this, qOverload<>(&QWidget::update));
}

void LightThresholdFader::setInputPeakDb(float db)
{
    // The page's tick is twice the picture's frame rate: smooth on each,
    // repaint on every other one, and only for a line that moved.
    smoothInputPeak(db);
    const int px = qRound((static_cast<double>(m_smoothedPeakDb) - kFloorDb) * 4.0);
    if (++m_calls % 2 == 0 && px != m_drawnPx && (px > 0 || m_drawnPx > 0)) {
        m_drawnPx = px;
        update();
    }
}

void LightThresholdFader::paintEvent(QPaintEvent*)
{
    const Palette c = paletteFor(this);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    m_stripTop = CompView::kTopInset;
    m_stripH = std::max(1, height() - CompView::kBottomInset - m_stripTop);
    const double top = m_stripTop;
    const double bottom = m_stripTop + m_stripH;
    const auto yFor = [&](double db) { return top + std::clamp(db / kFloorDb, 0.0, 1.0) * m_stripH; };
    const double x = kLabelColW + kGap + kHandleOverhang + kBarW / 2.0;

    p.setFont(sized(this, 9));
    for (const int db : {0, -12, -24, -36, -48}) {
        drawTick(p, c, yFor(db), 0.0, kLabelColW - 2.0, Qt::AlignRight, QString::number(db),
                 kLabelColW + 1.0, kLabelColW + 6.0);
    }
    drawLevel(p, c, x, top, bottom, yFor(static_cast<double>(m_smoothedPeakDb)), c.accent);
    drawHandle(p, c, x, yFor(static_cast<double>(thresholdDb())), hasFocus());
}

// ── Output and makeup ───────────────────────────────────────────────────

namespace {

// The gain on an output meter as a slider, with its value and its range.
class GainAccessible final : public QAccessibleWidget, public QAccessibleValueInterface {
public:
    explicit GainAccessible(LightCompMeter* meter)
        : QAccessibleWidget(meter, QAccessible::Slider) {}

    void* interface_cast(QAccessible::InterfaceType type) override
    {
        return type == QAccessible::ValueInterface ? static_cast<QAccessibleValueInterface*>(this)
                                                   : QAccessibleWidget::interface_cast(type);
    }
    QString text(QAccessible::Text type) const override
    {
        return type == QAccessible::Value ? QString::asprintf("%+.1f dB", meter()->makeupDb())
                                          : QAccessibleWidget::text(type);
    }
    QVariant currentValue() const override { return meter()->makeupDb(); }
    QVariant minimumValue() const override { return meter()->lowestGainDb(); }
    QVariant maximumValue() const override { return meter()->highestGainDb(); }
    QVariant minimumStepSize() const override { return 0.5f; }
    void setCurrentValue(const QVariant& value) override
    {
        bool ok = false;
        const float db = value.toFloat(&ok);
        if (ok && std::isfinite(db)) {
            meter()->setGain(db);
        }
    }

private:
    LightCompMeter* meter() const { return static_cast<LightCompMeter*>(widget()); }
};

QAccessibleInterface* gainAccessible(const QString& key, QObject* object)
{
    if (key != QLatin1String("AetherSDR::ClientCompMeter")) {
        return nullptr;
    }
    auto* const meter = dynamic_cast<LightCompMeter*>(object);
    return meter && meter->makeupControlEnabled() ? new GainAccessible(meter) : nullptr;
}

}  // namespace

LightCompMeter::LightCompMeter(Mode mode, QWidget* parent)
    : ClientCompMeter(parent)
{
    [[maybe_unused]] static const bool installed = [] {
        QAccessible::installFactory(gainAccessible);
        return true;
    }();
    setMode(mode);
    if (mode == Mode::GainReduction) {
        // ClientCompMeter starts its peak at -120, for a reduction the most
        // there is, and needs a while to get back from there.
        m_currentDb = m_peakDb = 0.0f;
    }
    m_animTimer.setInterval(StageView::kFrameMs);
}

void LightCompMeter::setReductionReadout(float db)
{
    if (m_reductionReadout != db) {
        m_reductionReadout = db;
        update();
    }
}

void LightCompMeter::paintReduction(QPainter& p, const Palette& c)
{
    // Hangs from the top: the further down, the more is taken out.
    constexpr double kDeepestDb = -40.0;
    m_barTop = CompView::kTopInset;
    m_barH = std::max(1, height() - CompView::kTopInset - CompView::kBottomInset);
    const double top = m_barTop;
    const double bottom = m_barTop + m_barH;
    const double x = width() - 12.0;
    const auto yFor = [&](double db) {
        return top + std::clamp(db / kDeepestDb, 0.0, 1.0) * m_barH;
    };
    p.setFont(sized(this, 9, QFont::DemiBold));
    p.setPen(c.soft);
    p.drawText(QRectF(0.0, -1.0, width(), 12.0), Qt::AlignCenter, m_label.toUpper());
    p.setFont(sized(this, 9));
    for (const int db : {0, -10, -20, -30, -40}) {
        drawTick(p, c, yFor(db), 0.0, x - 11.0, Qt::AlignRight, QString::number(db), x - 9.0, x - 4.0);
    }
    drawLevel(p, c, x, bottom, top, top + static_cast<double>(m_smooth.value()) * m_barH, c.accent);
    if (m_peakDb < -0.3f && m_peakDb > -100.0f) {
        const double y = yFor(static_cast<double>(m_peakDb));
        p.setPen(QPen(c.peak, 2.0, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(x - 4.0, y), QPointF(x + 4.0, y));
    }
    p.setFont(sized(this, 10, QFont::DemiBold));
    p.setPen(c.accent);
    p.drawText(QRectF(-3.0, height() - 14.0, width() + 6.0, 13.0), Qt::AlignCenter,
               m_reductionReadout > -0.05f ? QStringLiteral("0.0 dB")
                                           : QString::asprintf("%.1f dB", m_reductionReadout));
}

void LightCompMeter::paintEvent(QPaintEvent*)
{
    const Palette c = paletteFor(this);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (mode() == Mode::GainReduction) {
        paintReduction(p, c);
        return;
    }
    m_barTop = CompView::kTopInset;
    m_barH = std::max(1, height() - CompView::kTopInset - CompView::kBottomInset);
    const double top = m_barTop;
    const double bottom = m_barTop + m_barH;
    const auto yFor = [&](double db) { return top + std::clamp(db / kFloorDb, 0.0, 1.0) * m_barH; };
    const double x = width() / 2.0 + 1.0;

    p.setFont(sized(this, 9, QFont::DemiBold));
    p.setPen(c.soft);
    p.drawText(QRectF(0.0, -1.0, width(), 12.0), Qt::AlignCenter, m_label.toUpper());

    p.setFont(sized(this, 9));
    for (const int db : {0, -12, -24, -36, -48}) {
        drawTick(p, c, yFor(db), x + 11.0, width() - x - 11.0, Qt::AlignLeft, QString::number(db),
                 x + 4.0, x + 9.0);
    }
    const double span = static_cast<double>(m_makeupMaxDb - m_makeupMinDb);
    const auto yForMakeup = [&](double db) {
        return bottom - (db - static_cast<double>(m_makeupMinDb)) / span * m_barH;
    };
    if (makeupControlEnabled()) {
        const int step = span > 24.0 ? 12 : 6;
        for (int db = qRound(m_makeupMaxDb); db >= qRound(m_makeupMinDb); db -= step) {
            drawTick(p, c, yForMakeup(db), 0.0, x - 13.0, Qt::AlignRight,
                     db > 0 ? QStringLiteral("+%1").arg(db) : QString::number(db), x - 10.0,
                     db == 0 ? x + 3.0 : x - 5.0);
        }
    }

    drawLevel(p, c, x, top, bottom, bottom - static_cast<double>(m_smooth.value()) * m_barH, c.bright);
    if (m_ceilingDb <= 0.0f) {
        const double y = yFor(static_cast<double>(m_ceilingDb));
        const bool pressing = m_limGrDb < -0.05f;
        p.setPen(QPen(pressing ? c.peak : c.soft, pressing ? 2.4 : 1.2));
        p.drawLine(QPointF(x - 7.0, y), QPointF(x + 7.0, y));
        if (pressing) {
            const double reach = std::min(static_cast<double>(-m_limGrDb), 12.0) / -kFloorDb * m_barH;
            p.drawLine(QPointF(x, y), QPointF(x, y + reach));
        }
    }
    if (m_peakDb > static_cast<float>(kFloorDb)) {
        const double y = yFor(static_cast<double>(m_peakDb));
        p.setPen(QPen(c.peak, 2.0, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(x - 4.0, y), QPointF(x + 4.0, y));
    }

    if (!m_valueLabelClock.isValid() || m_valueLabelClock.elapsed() >= kMeterReadoutUpdateMs
        || m_cachedValueText.isEmpty()) {
        m_cachedValueText = m_currentDb <= -100.0f ? QStringLiteral("-∞ dB")
                                                   : QString::asprintf("%+.1f dB", m_currentDb);
        m_valueLabelClock.restart();
    }
    p.setFont(sized(this, 10, QFont::DemiBold));
    p.setPen(c.bright);
    p.drawText(QRectF(0.0, height() - 26.0, width(), 13.0), Qt::AlignCenter, m_cachedValueText);
    if (makeupControlEnabled()) {
        drawHandle(p, c, x, yForMakeup(static_cast<double>(m_makeupDb)), hasFocus());
        p.setPen(c.accent);
        p.drawText(QRectF(0.0, height() - 14.0, width(), 13.0), Qt::AlignCenter,
                   QString::asprintf("%+.1f dB", m_makeupDb));
    }
}

// ── Level ───────────────────────────────────────────────────────────────

LightLevelMeter::LightLevelMeter(QWidget* parent)
    : ClientLevelMeter(parent)
{
    setFixedWidth(46);
}

void LightLevelMeter::setPeakDb(float peakDb)
{
    smoothPeak(peakDb);
    const int px = qRound((static_cast<double>(m_smoothedPeak) - kFloorDb) * 4.0);
    if (++m_calls % 2 == 0 && px != m_drawnPx && (px > 0 || m_drawnPx > 0)) {
        m_drawnPx = px;
        update();
    }
}

void LightLevelMeter::paintEvent(QPaintEvent*)
{
    const Palette c = paletteFor(this);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const double top = CompView::kTopInset;
    const double bottom = std::max(top + 1.0, height() - 18.0);
    const auto yFor = [&](double db) {
        return top + std::clamp(db / kFloorDb, 0.0, 1.0) * (bottom - top);
    };
    const double x = 11.0;
    p.setFont(sized(this, 9, QFont::DemiBold));
    p.setPen(c.soft);
    p.drawText(QRectF(0.0, -1.0, width(), 12.0), Qt::AlignCenter, m_headerText);
    p.setFont(sized(this, 9));
    for (const int db : {0, -6, -12, -20, -40}) {
        drawTick(p, c, yFor(db), x + 11.0, width() - x - 11.0, Qt::AlignLeft, QString::number(db),
                 x + 4.0, x + 9.0);
    }
    drawLevel(p, c, x, top, bottom, yFor(static_cast<double>(m_smoothedPeak)), c.bright);
    p.setFont(sized(this, 10, QFont::DemiBold));
    p.setPen(c.bright);
    p.drawText(QRectF(-2.0, height() - 14.0, width() + 4.0, 14.0), Qt::AlignCenter, readout());
}

// ── Limiter ─────────────────────────────────────────────────────────────

void LightLimiterButton::paintEvent(QPaintEvent*)
{
    const Palette c = paletteFor(this);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF r = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
    // Working glows red, armed is mint like the output it holds, off is plain.
    const QColor light = m_active ? c.danger : isChecked() ? c.bright : c.soft;
    p.setPen(QPen(hasFocus() ? c.ink : m_active || isChecked() ? light : c.lineHi,
                  hasFocus() ? 2.0 : 1.0));
    p.setBrush(m_active ? withAlpha(light, 0.22) : c.control);
    p.drawRoundedRect(r, 6.0, 6.0);
    p.setFont(sized(this, 11, QFont::DemiBold));
    p.setPen(m_active ? c.ink : light);
    // The dot and the word sit centered as one group, with a clear gap.
    constexpr double kDotR = 2.6;
    constexpr double kGap = 5.0;
    const double textW = QFontMetricsF(p.font()).horizontalAdvance(text());
    const double dotX = r.center().x() - (2.0 * kDotR + kGap + textW) / 2.0 + kDotR;
    p.drawText(r.adjusted(dotX + kDotR + kGap - r.left(), 0.0, 0.0, 0.0),
               Qt::AlignLeft | Qt::AlignVCenter, text());
    // A dot, full while the limiter is on: the state without the color.
    p.setPen(QPen(m_active ? c.ink : light, 1.2));
    p.setBrush(isChecked() ? QBrush(m_active ? c.ink : light) : QBrush(Qt::NoBrush));
    p.drawEllipse(QPointF(dotX, r.center().y()), kDotR, kDotR);
}

}  // namespace AetherSDR
