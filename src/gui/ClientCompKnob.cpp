#include "ClientCompKnob.h"

#include <QAccessible>
#include <QAccessibleWidget>
#include <QDoubleValidator>
#include <QEvent>
#include <QFocusEvent>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QLineEdit>
#include <QLocale>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QResizeEvent>
#include <QPaintEvent>
#include <QPen>
#include <QPixmap>
#include <QRadialGradient>
#include <QSignalBlocker>
#include <QStringList>
#include <QVariant>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <numbers>
#include "StageLight.h"
#include "TileGlass.h"
#include "core/ThemeManager.h"

namespace AetherSDR {

namespace {
constexpr float kWheelNormStep = 0.01f; // 1% per wheel notch or arrow key
constexpr float kPageNormStep = 0.10f;  // 10% per Page Up/Page Down
constexpr int kAccessibilitySettleMs = 250;
}

class ClientCompKnobAccessible : public QAccessibleWidget,
                                 public QAccessibleValueInterface {
public:
    explicit ClientCompKnobAccessible(ClientCompKnob* knob)
        // Slider, not Dial: Qt's Windows UIA bridge maps Dial to a custom
        // control type, so JAWS and NVDA would not announce a slider.
        : QAccessibleWidget(knob, QAccessible::Slider) {}

    void* interface_cast(QAccessible::InterfaceType type) override
    {
        if (type == QAccessible::ValueInterface) {
            return static_cast<QAccessibleValueInterface*>(this);
        }
        return QAccessibleWidget::interface_cast(type);
    }

    QString text(QAccessible::Text type) const override
    {
        if (type == QAccessible::Value) {
            return knob()->formatValue();
        }
        return QAccessibleWidget::text(type);
    }

    QVariant currentValue() const override { return knob()->value(); }
    QVariant minimumValue() const override { return knob()->m_minPhys; }
    QVariant maximumValue() const override { return knob()->m_maxPhys; }
    QVariant minimumStepSize() const override
    {
        const ClientCompKnob* k = knob();
        if (k->m_physicalStep > 0.0f) {
            return k->m_physicalStep;
        }
        const float next = k->m_norm <= 1.0f - kWheelNormStep
            ? k->m_norm + kWheelNormStep : k->m_norm - kWheelNormStep;
        const float physical = k->m_fromNorm ? k->m_fromNorm(next)
            : k->m_minPhys + next * (k->m_maxPhys - k->m_minPhys);
        return std::abs(physical - k->value());
    }
    void setCurrentValue(const QVariant& value) override
    {
        bool ok = false;
        const float physical = value.toFloat(&ok);
        if (ok && std::isfinite(physical) && knob()->isEnabled()) {
            knob()->setValueFromUser(physical);
        }
    }

    QStringList actionNames() const override
    {
        QStringList actions = QAccessibleWidget::actionNames();
        actions << increaseAction() << decreaseAction();
        return actions;
    }
    void doAction(const QString& action) override
    {
        if (!knob()->isEnabled()) {
            return;
        }
        if (action == increaseAction() || action == decreaseAction()) {
            knob()->stepBy(action == increaseAction() ? 1 : -1, false);
        } else {
            QAccessibleWidget::doAction(action);
        }
    }
    QStringList keyBindingsForAction(const QString& action) const override
    {
        if (action == increaseAction()) {
            return {QStringLiteral("Up"), QStringLiteral("Right")};
        }
        if (action == decreaseAction()) {
            return {QStringLiteral("Down"), QStringLiteral("Left")};
        }
        return QAccessibleWidget::keyBindingsForAction(action);
    }

private:
    ClientCompKnob* knob() const { return static_cast<ClientCompKnob*>(widget()); }
};

namespace {

constexpr float kDragPxPerFullRange = 200.0f;  // 200 px vertical = 0..1
constexpr float kFineMultiplier     = 0.25f;   // Shift-drag scales ×0.25
constexpr float kArcStartDeg        = 225.0f;  // 7:30 clockwise to
constexpr float kArcSpanDeg         = -270.0f; // 4:30  = 270° sweep

// Knob components read from the dedicated color.knob.* namespace
// (carved out of color.background.1 / color.accent.dim /
// color.text.primary).  Each helper takes the owning widget so the
// widget-aware overload walks the container chain — that's how
// per-applet container overrides (e.g. applet/comp's amber knob
// foreground) actually reach the rendered output.  Label + value
// text below the knob stay on color.text.* — those are text, not
// knob componentry.
inline QColor kRingBg(const QWidget* w) { return AetherSDR::ThemeManager::instance().color(w, "color.knob.background"); }
inline QColor kRingArc(const QWidget* w) { return AetherSDR::ThemeManager::instance().color(w, "color.knob.foreground"); }
inline QColor kPointer(const QWidget* w) { return AetherSDR::ThemeManager::instance().color(w, "color.knob.handle"); }
inline QColor kLabelColor(const QWidget* w) { return AetherSDR::ThemeManager::instance().color(w, "color.text.secondary"); }
inline QColor kValueColor(const QWidget* w) { return AetherSDR::ThemeManager::instance().color(w, "color.text.primary"); }
} // namespace

ClientCompKnob::ClientCompKnob(QWidget* parent) : QWidget(parent)
{
    static const bool factoryInstalled = [] {
        QAccessible::installFactory([](const QString& key, QObject* object)
            -> QAccessibleInterface* {
            if (key == QLatin1String("AetherSDR::ClientCompKnob")) {
                return new ClientCompKnobAccessible(static_cast<ClientCompKnob*>(object));
            }
            return nullptr;
        });
        return true;
    }();
    Q_UNUSED(factoryInstalled);
    setMinimumSize(58, 64);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_OpaquePaintEvent, false);
    setAccessibleDescription(continuousKeyDescription());
    m_accessibilityTimer.setSingleShot(true);
    m_accessibilityTimer.setInterval(kAccessibilitySettleMs);
    connect(&m_accessibilityTimer, &QTimer::timeout, this, [this] {
        if (!hasFocus() || !QAccessible::isActive()) {
            return;
        }
        const QString text = formatValue();
        if (text == m_lastAccessibleText) {
            return;
        }
        m_lastAccessibleText = text;
        QAccessibleValueChangeEvent event(this, m_physical);
        QAccessible::updateAccessibility(&event);
    });

    // Inline value editor — child QLineEdit overlay positioned over the
    // value text the knob would otherwise paint.  Click to focus, type
    // a number, Enter or focus-out to commit.  Clamped to [min, max]
    // via setValue().  Wheel events bubbling up while focused are
    // forwarded to the knob so the existing wheel-adjust UX survives.
    m_valueEdit = new QLineEdit(this);
    m_valueEdit->setAlignment(Qt::AlignHCenter);
    m_valueEdit->setFrame(false);
    ThemeManager::instance().applyStyleSheet(m_valueEdit, QStringLiteral(
        // No frame normally — looks identical to a painted label.  On
        // focus, a subtle dark inset + cyan border indicates edit mode.
        "QLineEdit { background: transparent; color: {{color.tile.ink|#e8e8e8}};"
        " border: 1px solid transparent; border-radius: 2px;"
        " padding: 0; selection-background-color: {{color.tile.accent|#0070c0}}; }"
        "QLineEdit:focus { background: {{color.tile.well|#0a0a18}};"
        " border: 1px solid {{color.tile.accent|#00b4d8}}; }"));
    m_valueEdit->installEventFilter(this);  // wheel forward + Escape cancel
    refreshValueEditDisplay();
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, &ClientCompKnob::layoutValueEditor);

    connect(m_valueEdit, &QLineEdit::returnPressed, this, [this]() {
        commitValueEdit();
        // Drop focus so the editor reverts to its "looks like a label" look.
        clearFocus();
    });
    connect(m_valueEdit, &QLineEdit::editingFinished, this, [this]() {
        // editingFinished fires on focus-out too; commit there as well so
        // clicking elsewhere applies the value (matches the Phone applet's
        // commit-on-blur expectation from the issue body).
        commitValueEdit();
    });
}

ClientCompKnob::~ClientCompKnob()
{
    m_valueEdit->disconnect(this);
}

void ClientCompKnob::setLabel(const QString& text)
{
    m_label = text;
    if (m_accessibleLabel.isEmpty()) {
        applyAccessibleLabel(text);
    }
    update();
}

void ClientCompKnob::setAccessibleLabel(const QString& name)
{
    m_accessibleLabel = name;
    applyAccessibleLabel(name.isEmpty() ? m_label : name);
}

void ClientCompKnob::applyAccessibleLabel(const QString& name)
{
    setAccessibleName(name);
    m_valueEdit->setAccessibleName(tr("%1 value").arg(name));
}

void ClientCompKnob::setRange(float minPhysical, float maxPhysical)
{
    m_minPhys = minPhysical;
    m_maxPhys = maxPhysical;
    setValue(m_physical);
}

void ClientCompKnob::setDefault(float physical)
{
    m_defaultPhys = physical;
}

void ClientCompKnob::setValueFromNorm(ValueMap fromNorm)
{
    m_fromNorm = std::move(fromNorm);
    setValue(m_physical);  // re-evaluate with new mapping
}

void ClientCompKnob::setNormFromValue(ValueMap toNorm)
{
    m_toNorm = std::move(toNorm);
    setValue(m_physical);
}

void ClientCompKnob::setLabelFormat(LabelFormat fmt)
{
    m_fmt = std::move(fmt);
    refreshValueEditDisplay();
    update();
}

void ClientCompKnob::setCenterLabelMode(bool on)
{
    if (m_centerLabel == on) return;
    m_centerLabel = on;
    update();
}

void ClientCompKnob::setInlineEditEnabled(bool on)
{
    if (m_inlineEdit == on) return;
    m_inlineEdit = on;
    if (m_valueEdit) {
        if (on) {
            refreshValueEditDisplay();
        }
        m_valueEdit->setVisible(on);
    }
    update();
}

void ClientCompKnob::setValue(float physical)
{
    const float previous = m_physical;
    const float previousNorm = m_norm;
    m_physical = std::clamp(physical, m_minPhys, m_maxPhys);
    if (m_toNorm) {
        m_norm = std::clamp(m_toNorm(m_physical), 0.0f, 1.0f);
    } else {
        const float span = std::max(1e-9f, m_maxPhys - m_minPhys);
        m_norm = std::clamp((m_physical - m_minPhys) / span, 0.0f, 1.0f);
    }
    refreshValueEditDisplay();
    if (m_physical != previous || m_norm != previousNorm) {
        update();
    }
    if (m_physical != previous) {
        scheduleAccessibleAnnouncement();
    }
}

void ClientCompKnob::applyNorm(float norm)
{
    const float previous = m_physical;
    m_norm = std::clamp(norm, 0.0f, 1.0f);
    if (m_fromNorm) {
        m_physical = std::clamp(m_fromNorm(m_norm), m_minPhys, m_maxPhys);
    } else {
        m_physical = m_minPhys + m_norm * (m_maxPhys - m_minPhys);
    }
    if (m_physical != previous) {
        emit valueChanged(m_physical);
        scheduleAccessibleAnnouncement();
    }
    refreshValueEditDisplay();
    update();
}

void ClientCompKnob::setValueFromUser(float physical)
{
    const float previous = m_physical;
    setValue(physical);
    if (m_physical != previous) {
        emit valueChanged(m_physical);
    }
}

void ClientCompKnob::scheduleAccessibleAnnouncement()
{
    // Polling unchanged model values must not postpone the settled update.
    if (hasFocus() && QAccessible::isActive()) {
        m_accessibilityTimer.start();
    }
}

void ClientCompKnob::focusInEvent(QFocusEvent* ev)
{
    m_lastAccessibleText = formatValue();
    QWidget::focusInEvent(ev);
}

void ClientCompKnob::focusOutEvent(QFocusEvent* ev)
{
    m_accessibilityTimer.stop();
    QWidget::focusOutEvent(ev);
}

void ClientCompKnob::setPhysicalStep(float step)
{
    m_physicalStep = std::max(step, 0.0f);
    setAccessibleDescription(m_physicalStep > 0.0f
        ? tr("Arrow keys and Page Up/Page Down step the value. "
             "Home selects the minimum and End selects the maximum.")
        : continuousKeyDescription());
}

QString ClientCompKnob::continuousKeyDescription()
{
    return tr("Arrow keys adjust the value; hold Shift for fine adjustment. "
              "Page Up and Page Down make large steps. "
              "Home selects the minimum and End selects the maximum.");
}

void ClientCompKnob::pageBy(int direction)
{
    if (m_physicalStep > 0.0f) {
        stepBy(direction, false);
        return;
    }
    applyNorm(m_norm + direction * kPageNormStep);
}

void ClientCompKnob::stepBy(int direction, bool fine)
{
    if (m_physicalStep > 0.0f) {
        // Step from the nearest whole step: a drag can leave the knob between
        // stages until the owner's refresh snaps it back.
        const float base = m_minPhys
            + std::round((m_physical - m_minPhys) / m_physicalStep) * m_physicalStep;
        setValueFromUser(base + direction * m_physicalStep);
        return;
    }
    applyNorm(m_norm + direction * kWheelNormStep * (fine ? kFineMultiplier : 1.0f));
}

bool ClientCompKnob::valueEditorHasFocus() const
{
    return m_valueEdit && m_valueEdit->hasFocus();
}

bool ClientCompKnob::event(QEvent* ev)
{
    // MainWindow binds the arrows as operating shortcuts (tune, AF gain), and
    // an enabled QShortcut consumes its key before keyPressEvent (#5483).
    // Claim the keys this knob documents for as long as it has focus.
    // Not while the inline value editor has focus: it keeps Qt's own handling.
    if (ev->type() == QEvent::ShortcutOverride && !valueEditorHasFocus()) {
        auto* ke = static_cast<QKeyEvent*>(ev);
        const auto mods = ke->modifiers() & ~(Qt::ShiftModifier | Qt::KeypadModifier);
        switch (ke->key()) {
        case Qt::Key_Up:
        case Qt::Key_Down:
        case Qt::Key_Left:
        case Qt::Key_Right:
        case Qt::Key_Home:
        case Qt::Key_End:
        case Qt::Key_PageUp:
        case Qt::Key_PageDown:
            if (mods == Qt::NoModifier) {
                ke->accept();
                return true;
            }
            break;
        default:
            break;
        }
    }
    return QWidget::event(ev);
}

void ClientCompKnob::keyPressEvent(QKeyEvent* ev)
{
    if (valueEditorHasFocus()) {
        // Propagated from the inline value editor: don't step mid-edit.
        QWidget::keyPressEvent(ev);
        return;
    }
    const bool fine = ev->modifiers() & Qt::ShiftModifier;
    switch (ev->key()) {
    case Qt::Key_Up:
    case Qt::Key_Right:
        stepBy(1, fine);
        break;
    case Qt::Key_Down:
    case Qt::Key_Left:
        stepBy(-1, fine);
        break;
    case Qt::Key_PageUp:
        pageBy(1);
        break;
    case Qt::Key_PageDown:
        pageBy(-1);
        break;
    case Qt::Key_Home:
        applyNorm(0.0f);
        break;
    case Qt::Key_End:
        applyNorm(1.0f);
        break;
    default:
        QWidget::keyPressEvent(ev);
        return;
    }
    ev->accept();
}

QString ClientCompKnob::formatValue() const
{
    if (m_fmt) return m_fmt(m_physical);
    return QString::number(m_physical, 'f', 2);
}

float ClientCompKnob::originNorm() const
{
    if (m_minPhys >= 0.0f || m_maxPhys <= 0.0f) {
        return 0.0f;
    }
    return std::clamp(m_toNorm ? m_toNorm(0.0f) : -m_minPhys / (m_maxPhys - m_minPhys), 0.0f, 1.0f);
}

QRect ClientCompKnob::valueRect() const
{
    const int w = width();
    const int h = height();
    const int topRow    = m_centerLabel ?  0 : 12;
    const int bottomRow = 4;
    const int diameter  = std::min(w - 4, h - topRow - bottomRow);
    const int valueY = topRow + static_cast<int>(diameter * 0.82f);
    const int valueH = std::max(13, h - valueY);
    return QRect(0, valueY, w, valueH);
}

void ClientCompKnob::layoutValueEditor()
{
    if (!m_valueEdit) return;
    const QRect r = valueRect();
    // Slight horizontal inset so the editor isn't full-width — keeps
    // the visual match with the painted text the old paint path drew.
    const bool glass = tileglass::active(this);
    const int inset = glass ? 0 : std::max(2, r.width() / 8);
    m_valueEdit->setGeometry(r.adjusted(inset, 0, -inset, 0));
    QFont f = m_valueEdit->font();
    f.setPixelSize(11);
    // The line edit keeps 3 px free at each end.
    while (glass && f.pixelSize() > 8
           && QFontMetrics(f).horizontalAdvance(m_valueEdit->text()) > r.width() - 6) {
        f.setPixelSize(f.pixelSize() - 1);
    }
    m_valueEdit->setFont(f);
}

void ClientCompKnob::refreshValueEditDisplay()
{
    if (!m_inlineEdit || !m_valueEdit || m_valueEdit->hasFocus()) return;
    const QString text = formatValue();
    // QLineEdit can send accessibility text events even for identical text;
    // blocking QObject signals does not suppress those platform notifications.
    if (m_valueEdit->text() == text) {
        return;
    }
    QSignalBlocker b(m_valueEdit);
    m_valueEdit->setText(text);
    layoutValueEditor();
}

void ClientCompKnob::commitValueEdit()
{
    if (!m_valueEdit) return;
    // Already locked out by hasFocus guard in refreshValueEditDisplay,
    // but be doubly defensive against re-entry from editingFinished +
    // returnPressed firing back to back.
    static thread_local bool s_committing = false;
    if (s_committing) return;
    s_committing = true;

    QString raw = m_valueEdit->text().trimmed();
    // Enter on the number focus put there is not an edit, though it is rounded.
    if (raw == QString::number(m_physical, 'f', 3)) {
        s_committing = false;
        return;
    }
    // These knobs write a decimal point; a comma typed into one means the same.
    if (locale() == QLocale::c()) {
        raw.replace(QLatin1Char(','), QLatin1Char('.'));
    }
    bool ok = false;
    // Locale-aware parse so "12,5" works in comma-decimal locales.
    double v = locale().toDouble(raw, &ok);
    if (!ok) {
        // Fallback: strip everything that isn't digit / sign / dot, then
        // try C-locale parse so "12.5 ms" or "−6 dB" still work.
        if (locale().decimalPoint() == QLatin1String(",")) {
            raw.replace(QLatin1Char(','), QLatin1Char('.'));
        }
        QString cleaned;
        cleaned.reserve(raw.size());
        for (QChar c : raw) {
            if (c.isDigit() || c == QChar('.') || c == QChar('-')
                || c == QChar('+') || c == QChar('e') || c == QChar('E'))
                cleaned.append(c);
        }
        v = cleaned.toDouble(&ok);
    }
    if (ok) {
        setValue(static_cast<float>(v));   // setValue() clamps to [min, max]
        emit valueChanged(m_physical);
    } else {
        // Bad input — silently revert.
        refreshValueEditDisplay();
    }
    s_committing = false;
}

void ClientCompKnob::paintLight(bool lit, bool main)
{
    using namespace stagelight;
    const Palette c = paletteFor(this);
    lit = lit && isEnabled();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);

    // The ring keeps the classic knob's place, whose value stands in its gap.
    const double diameter = std::min(width() - 4, height() - 4);
    const QPointF center(width() / 2.0, diameter / 2.0);
    const bool small = diameter < 44.0;     // docked: the ring takes the width there is
    const double radius = diameter / 2.0 - (main ? 10.0 : small ? 3.6 : 6.5);
    const QRectF ring(center.x() - radius, center.y() - radius, 2.0 * radius, 2.0 * radius);
    constexpr double kFrom = 225.0;
    constexpr double kSweep = 270.0;
    const auto degreesAt = [](double norm) { return kFrom - kSweep * norm; };
    const auto stroke = [&](double from, double to, const QBrush& brush, double width) {
        p.setPen(QPen(brush, width, Qt::SolidLine, Qt::RoundCap));
        p.drawArc(ring, qRound(from * 16.0), qRound((to - from) * 16.0));
    };
    const double thick = main ? 1.7 : small ? 0.8 : 1.0;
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
        const double around = std::min(7.5 * thick, thumb.y() - 1.0);   // whole at the top of the ring
        p.drawEllipse(thumb, around, around);
    }

    if (main) {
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
    const double room = 2.0 * radius - (small ? 4.0 : 6.0);
    if (const double wide = QFontMetricsF(name).horizontalAdvance(label()); wide > room) {
        if (small) {
            name.setPixelSize(8);
        }
        name.setStretch(std::max(75, qFloor(100.0 * room / wide)));
    }
    p.setFont(name);
    p.setPen(lit ? c.soft : c.muted);
    p.drawText(ring, Qt::AlignCenter, label());

    if (!isInlineEditEnabled()) {
        QFont number = sized(this, 11, QFont::Normal);  // as an editable one's
        while (number.pixelSize() > 8
               && QFontMetricsF(number).horizontalAdvance(formatValue()) > width() - 2.0) {
            number.setPixelSize(number.pixelSize() - 1);
        }
        p.setFont(number);
        p.setPen(isEnabled() ? c.ink : c.muted);
        p.drawText(valueRect(), Qt::AlignCenter, formatValue());
    }
}

void ClientCompKnob::paintEvent(QPaintEvent*)
{
    if (tileglass::active(this)) {
        paintLight(true, false);
        return;
    }
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const int w = width();
    const int h = height();
    // Center-label mode reclaims the 12-px label row above the ring.
    // The ring uses almost all remaining height — the 270° arc sweep
    // (225° → -45°) leaves a 90° gap at the bottom (4:30 → 7:30),
    // which is where the value readout lives.  Reserving a separate
    // "row" below the ring creates a visible gap; overlapping the
    // empty arc sector keeps the readout snug against the knob.
    const int topRow    = m_centerLabel ?  0 : 12;
    const int bottomRow = 4;
    const int diameter  = std::min(w - 4, h - topRow - bottomRow);
    const QRectF ring((w - diameter) * 0.5f,
                      static_cast<float>(topRow),
                      diameter, diameter);

    // Label — above the ring in classic mode, centred inside the
    // ring in center-label mode.  Centred text is rendered AFTER
    // the arc + pointer so it reads on top cleanly.
    QFont labelFont = p.font();
    labelFont.setPixelSize(9);
    labelFont.setBold(true);
    if (!m_centerLabel) {
        // Shrink-to-fit: longer labels ("Threshold", "Release") on
        // narrow knobs would otherwise truncate with "..." — scale
        // the font down in 1-px steps until the rendered width fits
        // the widget, floor at 7 px.
        int pixelSize = 9;
        QFontMetrics fm(labelFont);
        const float maxWidth = std::max(8.0f, static_cast<float>(w) - 2.0f);
        while (fm.horizontalAdvance(m_label) > maxWidth && pixelSize > 7) {
            --pixelSize;
            labelFont.setPixelSize(pixelSize);
            fm = QFontMetrics(labelFont);
        }
        p.setFont(labelFont);
        p.setPen(kLabelColor(this));
        p.drawText(QRectF(0, 0, w, 12), Qt::AlignCenter, m_label);
    }

    // Background ring.
    const qreal thick = std::max(2.0, diameter * 0.10);
    QPen bgPen(kRingBg(this), thick);
    bgPen.setCapStyle(Qt::FlatCap);
    p.setPen(bgPen);
    p.drawArc(ring.adjusted(thick * 0.5, thick * 0.5,
                            -thick * 0.5, -thick * 0.5),
              static_cast<int>(kArcStartDeg * 16.0f),
              static_cast<int>(kArcSpanDeg * 16.0f));

    // Value arc.
    QPen arcPen(kRingArc(this), thick);
    arcPen.setCapStyle(Qt::FlatCap);
    p.setPen(arcPen);
    p.drawArc(ring.adjusted(thick * 0.5, thick * 0.5,
                            -thick * 0.5, -thick * 0.5),
              static_cast<int>(kArcStartDeg * 16.0f),
              static_cast<int>((kArcSpanDeg * m_norm) * 16.0f));

    // Pointer tick line from the inner edge of the arc to the inner
    // tick radius — visible indicator of exact knob position.
    const float angle = (kArcStartDeg + kArcSpanDeg * m_norm) * (M_PI / 180.0);
    const QPointF c = ring.center();
    const float rOut = diameter * 0.5f - thick * 0.5f;
    const float rIn  = diameter * 0.5f - thick * 1.6f;
    const QPointF pOut(c.x() + rOut * std::cos(angle),
                       c.y() - rOut * std::sin(angle));
    const QPointF pIn (c.x() + rIn  * std::cos(angle),
                       c.y() - rIn  * std::sin(angle));
    QPen pointerPen(kPointer(this), thick * 0.6);
    pointerPen.setCapStyle(Qt::RoundCap);
    p.setPen(pointerPen);
    p.drawLine(pIn, pOut);

    // Center-label mode: draw the parameter name centred inside the
    // ring.  The cap is sized so a 6-char label like "Thresh" /
    // "Release" fits inside the ring WITHOUT shrinking — every label
    // then renders at the same size, whether it's "Hold" or "Return".
    // Without the cap the shrink-to-fit fires only on long labels and
    // short labels bloat, visually inconsistent across the row.
    if (m_centerLabel && !m_label.isEmpty()) {
        QFont centerFont = p.font();
        centerFont.setBold(true);
        int pixelSize = std::max(8, diameter / 6);
        centerFont.setPixelSize(pixelSize);

        // Max text width is the knob interior, less a ring-thickness
        // pad on each side so text never kisses the arc.
        const float maxTextWidth = std::max(
            8.0f,
            static_cast<float>(diameter) - 4.0f * static_cast<float>(thick));
        QFontMetrics fm(centerFont);
        while (fm.horizontalAdvance(m_label) > maxTextWidth
               && pixelSize > 7) {
            --pixelSize;
            centerFont.setPixelSize(pixelSize);
            fm = QFontMetrics(centerFont);
        }

        p.setFont(centerFont);
        p.setPen(kLabelColor(this));
        p.drawText(ring, Qt::AlignCenter, m_label);
    }

    // Value text — when inline editing is on (channel strip / editor),
    // the child QLineEdit handles painting.  When off (applet tiles,
    // where the QLineEdit would clip), paint the formatted value here.
    if (!m_inlineEdit) {
        QFont valueFont = p.font();
        valueFont.setBold(true);
        valueFont.setPixelSize(11);
        p.setFont(valueFont);
        p.setPen(kValueColor(this));
        p.drawText(valueRect(), Qt::AlignCenter, formatValue());
    }
}

void ClientCompKnob::mousePressEvent(QMouseEvent* ev)
{
    if (ev->button() != Qt::LeftButton) return;
    m_dragging = true;
    m_dragStartY = ev->position().y();
    m_dragStartNorm = m_norm;
    setCursor(Qt::SizeVerCursor);
    ev->accept();
}

void ClientCompKnob::mouseMoveEvent(QMouseEvent* ev)
{
    if (!m_dragging) return;
    const float dy = static_cast<float>(m_dragStartY - ev->position().y());
    const float scale = (ev->modifiers() & Qt::ShiftModifier)
                          ? kFineMultiplier : 1.0f;
    applyNorm(m_dragStartNorm + scale * dy / kDragPxPerFullRange);
    ev->accept();
}

void ClientCompKnob::mouseReleaseEvent(QMouseEvent* ev)
{
    if (!m_dragging) return;
    m_dragging = false;
    setCursor(Qt::ArrowCursor);
    ev->accept();
}

void ClientCompKnob::mouseDoubleClickEvent(QMouseEvent* ev)
{
    if (ev->button() != Qt::LeftButton) return;
    setValue(m_defaultPhys);
    emit valueChanged(m_physical);
    ev->accept();
}

void ClientCompKnob::wheelEvent(QWheelEvent* ev)
{
    const int ticks = ev->angleDelta().y() / 120;
    if (m_physicalStep > 0.0f) {
        if (ticks != 0) {
            stepBy(ticks, false);
        }
        ev->accept();
        return;
    }
    const float scale = (ev->modifiers() & Qt::ShiftModifier)
                          ? kFineMultiplier : 1.0f;
    applyNorm(m_norm + ticks * kWheelNormStep * scale);
    ev->accept();
}

void ClientCompKnob::resizeEvent(QResizeEvent* ev)
{
    QWidget::resizeEvent(ev);
    layoutValueEditor();
}

bool ClientCompKnob::eventFilter(QObject* obj, QEvent* ev)
{
    if (obj == m_valueEdit) {
        // Forward wheel events on the value editor to the parent knob
        // so the existing wheel-adjust UX (#1026 fine step with Shift)
        // keeps working when the cursor happens to be over the value
        // text instead of the ring.
        if (ev->type() == QEvent::Wheel) {
            wheelEvent(static_cast<QWheelEvent*>(ev));
            return true;
        }
        // Escape cancels the edit without committing — revert text from
        // the current physical value and drop focus.
        if (ev->type() == QEvent::KeyPress) {
            auto* ke = static_cast<QKeyEvent*>(ev);
            if (ke->key() == Qt::Key_Escape) {
                QSignalBlocker b(m_valueEdit);   // suppress editingFinished
                refreshValueEditDisplay();
                m_valueEdit->clearFocus();
                return true;
            }
        }
        // Show the formatted text-with-units on blur, raw number on focus,
        // so the user types just digits (no need to type units back).
        if (ev->type() == QEvent::FocusIn) {
            QSignalBlocker b(m_valueEdit);
            m_valueEdit->setText(QString::number(m_physical, 'f', 3));
            m_valueEdit->selectAll();
        } else if (ev->type() == QEvent::FocusOut) {
            refreshValueEditDisplay();
        }
    }
    return QWidget::eventFilter(obj, ev);
}

} // namespace AetherSDR
