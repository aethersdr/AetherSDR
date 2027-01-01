#include "ClientCompLimiterButton.h"
#include "TileGlass.h"

#include <QPainter>
#include <QPaintEvent>
#include <QRadialGradient>
#include "core/ThemeManager.h"

namespace AetherSDR {

namespace {

// Three-state colour palette:
//   - Disarmed (limiter disabled) — dim, grey, clearly "off"
//   - Armed (limiter enabled, not firing) — a dark, near-transparent wash
//     of green, bright green text, full-strength green border
//   - Active (firing, held 500 ms) — red body + halo, white text
inline QColor kBgArmed(const QWidget* w) { return AetherSDR::ThemeManager::instance().color(w, "color.accent.success"); }
inline QColor kBgDisarmed(const QWidget* w) { return AetherSDR::ThemeManager::instance().color(w, "color.background.0"); }
inline QColor kBgActive(const QWidget* w) { return AetherSDR::ThemeManager::instance().color(w, "color.accent.danger"); }
inline QColor kBorderArm(const QWidget* w) { return AetherSDR::ThemeManager::instance().color(w, "color.accent.success"); }
inline QColor kBorderOff(const QWidget* w) { return AetherSDR::ThemeManager::instance().color(w, "color.background.1"); }
inline QColor kBorderHit(const QWidget* w) { return AetherSDR::ThemeManager::instance().color(w, "color.accent.danger"); }
inline QColor kTextArmed(const QWidget* w) { return AetherSDR::ThemeManager::instance().color(w, "color.accent.success"); }
inline QColor kTextOff(const QWidget* w) { return AetherSDR::ThemeManager::instance().color(w, "color.text.label"); }
inline QColor kTextActive(const QWidget* w) { return AetherSDR::ThemeManager::instance().color(w, "color.text.primary"); }
} // namespace

ClientCompLimiterButton::ClientCompLimiterButton(QWidget* parent)
    : QPushButton(parent)
{
    setCheckable(true);
    setFlat(false);
    setText("LIMIT");
    setFixedHeight(22);
    m_activeHold.start();
}

void ClientCompLimiterButton::setActive(bool active)
{
    if (active) {
        m_activeHold.restart();
        if (!m_active) { m_active = true; update(); }
        return;
    }
    if (m_active && m_activeHold.elapsed() > kHoldMs) {
        m_active = false;
        update();
    }
}

void ClientCompLimiterButton::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    // Half-pixel inset so the 1px antialiased border lands on pixel centres
    // (crisp). QRectF::adjusted takes qreal, so 0.5 is honoured — unlike
    // QRect::adjusted, which truncated it to 0 and left the stroke straddling
    // the edge (soft).
    const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    const qreal radius = 3.0;

    // Colour the body by state precedence: active > checked > idle.
    QColor bg;
    QColor border;
    QColor textColor;
    if (m_active) {
        bg = kBgActive(this);
        border = kBorderHit(this);
        textColor = kTextActive(this);
    } else if (isChecked()) {
        // A near-transparent wash of the accent, not a slab of it. The label
        // is the same accent at full strength, so filling the body with the
        // undimmed colour put the two within a shade of each other and the
        // word LIMIT effectively disappeared. Darkened and dropped to a low
        // alpha, the body is barely more than a tint over whatever is behind
        // it and the text has the whole contrast range to itself; the border
        // stays at full strength, so "armed" still reads at a glance.
        bg = kBgArmed(this).darker(300);
        bg.setAlpha(60);
        border = kBorderArm(this);
        textColor = kTextArmed(this);
    } else {
        bg = kBgDisarmed(this);
        border = kBorderOff(this);
        textColor = kTextOff(this);
    }

    if (underMouse() && !m_active) {
        bg = bg.lighter(120);
    }

    p.setBrush(bg);
    p.setPen(QPen(border, 1.0));
    if (tileglass::active(this)) {
        // A lit key, as on the applets: green when armed, red while it clamps.
        const char* kind = m_active ? "danger" : isChecked() ? "good" : "key";
        const QString token = QStringLiteral("color.tile.") + QLatin1String(kind);
        p.setBrush(ThemeManager::instance().brush(this, underMouse() && !m_active
            ? token + QStringLiteral("Hover") : token, rect()));
        p.setPen(QPen(ThemeManager::instance().color(this, token + QStringLiteral("Edge")), 1.0));
        textColor = ThemeManager::instance().color(this, token + QStringLiteral("Ink"));
    }
    p.drawRoundedRect(r, radius, radius);

    // Active halo — soft red glow around the button when firing.  Small
    // but unmistakable; the strobe + colour change reads like a clipping
    // indicator on hardware gear.
    if (m_active) {
        QRadialGradient g(r.center(), r.width() * 0.6);
        QColor glow = kBgActive(this);
        glow.setAlpha(90);
        g.setColorAt(0.0, glow);
        glow.setAlpha(0);
        g.setColorAt(1.0, glow);
        p.setBrush(g);
        p.setPen(Qt::NoPen);
        p.drawRoundedRect(r.adjusted(-3, -3, 3, 3), radius + 3, radius + 3);
    }

    QFont f = p.font();
    f.setPixelSize(10);
    f.setBold(true);
    p.setFont(f);
    p.setPen(textColor);
    p.drawText(r, Qt::AlignCenter, text());
}

} // namespace AetherSDR
