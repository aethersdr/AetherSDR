#include "KeyboardMapWidget.h"
#include "core/ShortcutManager.h"

#include <QAccessible>
#include <QSizePolicy>

#include <algorithm>
#include <cmath>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QPainter>
#include <QMouseEvent>
#include "core/ThemeManager.h"

namespace AetherSDR {

// ─── Category colors ────────────────────────────────────────────────────────

// Tokens resolve through the widget, so the map follows the theme scope of
// the window it sits in (canon/shortcuts in the shortcut editor).
inline QColor kUnboundFill(const QWidget* w) { return AetherSDR::ThemeManager::instance().color(w, "color.background.1"); }
inline QColor kUnboundBorder(const QWidget* w) { return AetherSDR::ThemeManager::instance().color(w, "color.background.2"); }
QColor KeyboardMapWidget::categoryColor(const QString& cat) const
{
    if (cat == "Frequency") return AetherSDR::ThemeManager::instance().color(this, "color.accent.dim");
    if (cat == "TX")        return QColor(0x80, 0x00, 0x20);
    if (cat == "Audio")     return AetherSDR::ThemeManager::instance().color(this, "color.accent.success");
    if (cat == "Display")   return QColor(0x60, 0x60, 0x00);
    if (cat == "Slice")     return QColor(0x40, 0x00, 0x80);
    if (cat == "Mode")      return QColor(0x40, 0x00, 0x80);
    if (cat == "DSP")       return QColor(0x00, 0x40, 0x80);
    if (cat == "Tuning")    return QColor(0x00, 0x60, 0x60);
    if (cat == "AGC")       return QColor(0x00, 0x40, 0x80);
    if (cat == "Filter")    return QColor(0x00, 0x40, 0x80);
    if (cat == "Band")      return AetherSDR::ThemeManager::instance().color(this, "color.accent.dim");
    if (cat == "RIT/XIT")   return QColor(0x00, 0x60, 0x60);
    if (cat == "Antenna") {
        return AetherSDR::ThemeManager::instance().color(this, "color.accent.dim");
    }
    if (cat == "Amplifier") {
        return AetherSDR::ThemeManager::instance().color(this, "color.accent.success");
    }
    if (cat == "Tuner") {
        return AetherSDR::ThemeManager::instance().color(this, "color.accent.warning");
    }
    return kUnboundFill(this);
}

// The keys' extent in key units, gaps included: the right edge of the
// numpad's last column (x 22) and the bottom of the last row (y 5.25).
constexpr float kKeyGap = 0.08f;
constexpr float kKeysW = 22.0f * (1 + kKeyGap) + 1.0f;
constexpr float kKeysH = 5.25f * (1 + kKeyGap) + 1.0f;
constexpr int kMapPadding = 10;
// Past this width the keys stop growing and centre, so a wide window's spare
// height goes to the widgets below the map rather than to bigger keys.
constexpr int kMaxSizingWidth = 1100;

int KeyboardMapWidget::heightForWidth(int width) const
{
    const float unit = (std::min(width, kMaxSizingWidth) - 2 * kMapPadding) / kKeysW;
    return static_cast<int>(std::ceil(unit * kKeysH)) + 2 * kMapPadding;
}

// ─── Construction ───────────────────────────────────────────────────────────

KeyboardMapWidget::KeyboardMapWidget(ShortcutManager* mgr, QWidget* parent)
    : QWidget(parent), m_mgr(mgr)
{
    setMouseTracking(true);
    setFocusPolicy(Qt::TabFocus);
    QSizePolicy policy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    policy.setHeightForWidth(true);
    setSizePolicy(policy);
    setAccessibleName(tr("Keyboard shortcut map"));
    buildLayout();
    connect(mgr, &ShortcutManager::bindingsChanged, this, [this]() { update(); });
}

// ─── ANSI keyboard layout ──────────────────────────────────────────────────

void KeyboardMapWidget::buildLayout()
{
    m_keys.clear();

    // Row 0: Function keys
    //   Esc, gap, F1-F4, gap, F5-F8, gap, F9-F12
    m_keys.append({0, 0, 1, 1, Qt::Key_Escape, "ESC", {}});

    m_keys.append({2, 0, 1, 1, Qt::Key_F1, "F1", {}});
    m_keys.append({3, 0, 1, 1, Qt::Key_F2, "F2", {}});
    m_keys.append({4, 0, 1, 1, Qt::Key_F3, "F3", {}});
    m_keys.append({5, 0, 1, 1, Qt::Key_F4, "F4", {}});

    m_keys.append({6.5f, 0, 1, 1, Qt::Key_F5, "F5", {}});
    m_keys.append({7.5f, 0, 1, 1, Qt::Key_F6, "F6", {}});
    m_keys.append({8.5f, 0, 1, 1, Qt::Key_F7, "F7", {}});
    m_keys.append({9.5f, 0, 1, 1, Qt::Key_F8, "F8", {}});

    m_keys.append({11, 0, 1, 1, Qt::Key_F9, "F9", {}});
    m_keys.append({12, 0, 1, 1, Qt::Key_F10, "F10", {}});
    m_keys.append({13, 0, 1, 1, Qt::Key_F11, "F11", {}});
    m_keys.append({14, 0, 1, 1, Qt::Key_F12, "F12", {}});

    // Row 0 right: Print/Scroll/Pause
    m_keys.append({15.5f, 0, 1, 1, Qt::Key_Print, "PRT", {}});
    m_keys.append({16.5f, 0, 1, 1, Qt::Key_ScrollLock, "SCR", {}});
    m_keys.append({17.5f, 0, 1, 1, Qt::Key_Pause, "PAU", {}});

    // Row 1: Number row
    float y1 = 1.25f;
    m_keys.append({0, y1, 1, 1, Qt::Key_QuoteLeft, "`", "~"});
    m_keys.append({1, y1, 1, 1, Qt::Key_1, "1", "!"});
    m_keys.append({2, y1, 1, 1, Qt::Key_2, "2", "@"});
    m_keys.append({3, y1, 1, 1, Qt::Key_3, "3", "#"});
    m_keys.append({4, y1, 1, 1, Qt::Key_4, "4", "$"});
    m_keys.append({5, y1, 1, 1, Qt::Key_5, "5", "%"});
    m_keys.append({6, y1, 1, 1, Qt::Key_6, "6", "^"});
    m_keys.append({7, y1, 1, 1, Qt::Key_7, "7", "&"});
    m_keys.append({8, y1, 1, 1, Qt::Key_8, "8", "*"});
    m_keys.append({9, y1, 1, 1, Qt::Key_9, "9", "("});
    m_keys.append({10, y1, 1, 1, Qt::Key_0, "0", ")"});
    m_keys.append({11, y1, 1, 1, Qt::Key_Minus, "-", "_"});
    m_keys.append({12, y1, 1, 1, Qt::Key_Equal, "=", "+"});
    m_keys.append({13, y1, 2, 1, Qt::Key_Backspace, "BACK", {}});

    m_keys.append({15.5f, y1, 1, 1, Qt::Key_Insert, "INS", {}});
    m_keys.append({16.5f, y1, 1, 1, Qt::Key_Home, "HOM", {}});
    m_keys.append({17.5f, y1, 1, 1, Qt::Key_PageUp, "PGU", {}});

    // Numpad row 1
    m_keys.append({19, y1, 1, 1, Qt::Key_NumLock, "NUM", {}});
    m_keys.append({20, y1, 1, 1, Qt::Key_Slash, "/", {}});
    m_keys.append({21, y1, 1, 1, Qt::Key_Asterisk, "*", {}});
    m_keys.append({22, y1, 1, 1, Qt::Key_Minus, "-", {}});

    // Row 2: QWERTY
    float y2 = 2.25f;
    m_keys.append({0, y2, 1.5f, 1, Qt::Key_Tab, "TAB", {}});
    m_keys.append({1.5f, y2, 1, 1, Qt::Key_Q, "Q", {}});
    m_keys.append({2.5f, y2, 1, 1, Qt::Key_W, "W", {}});
    m_keys.append({3.5f, y2, 1, 1, Qt::Key_E, "E", {}});
    m_keys.append({4.5f, y2, 1, 1, Qt::Key_R, "R", {}});
    m_keys.append({5.5f, y2, 1, 1, Qt::Key_T, "T", {}});
    m_keys.append({6.5f, y2, 1, 1, Qt::Key_Y, "Y", {}});
    m_keys.append({7.5f, y2, 1, 1, Qt::Key_U, "U", {}});
    m_keys.append({8.5f, y2, 1, 1, Qt::Key_I, "I", {}});
    m_keys.append({9.5f, y2, 1, 1, Qt::Key_O, "O", {}});
    m_keys.append({10.5f, y2, 1, 1, Qt::Key_P, "P", {}});
    m_keys.append({11.5f, y2, 1, 1, Qt::Key_BracketLeft, "[", "{"});
    m_keys.append({12.5f, y2, 1, 1, Qt::Key_BracketRight, "]", "}"});
    m_keys.append({13.5f, y2, 1.5f, 1, Qt::Key_Backslash, "\\", "|"});

    m_keys.append({15.5f, y2, 1, 1, Qt::Key_Delete, "DEL", {}});
    m_keys.append({16.5f, y2, 1, 1, Qt::Key_End, "END", {}});
    m_keys.append({17.5f, y2, 1, 1, Qt::Key_PageDown, "PGD", {}});

    // Numpad row 2
    m_keys.append({19, y2, 1, 1, Qt::Key_7, "7", {}});
    m_keys.append({20, y2, 1, 1, Qt::Key_8, "8", {}});
    m_keys.append({21, y2, 1, 1, Qt::Key_9, "9", {}});
    m_keys.append({22, y2, 1, 2, Qt::Key_Plus, "+", {}});

    // Row 3: Home row
    float y3 = 3.25f;
    m_keys.append({0, y3, 1.75f, 1, Qt::Key_CapsLock, "CAPS", {}});
    m_keys.append({1.75f, y3, 1, 1, Qt::Key_A, "A", {}});
    m_keys.append({2.75f, y3, 1, 1, Qt::Key_S, "S", {}});
    m_keys.append({3.75f, y3, 1, 1, Qt::Key_D, "D", {}});
    m_keys.append({4.75f, y3, 1, 1, Qt::Key_F, "F", {}});
    m_keys.append({5.75f, y3, 1, 1, Qt::Key_G, "G", {}});
    m_keys.append({6.75f, y3, 1, 1, Qt::Key_H, "H", {}});
    m_keys.append({7.75f, y3, 1, 1, Qt::Key_J, "J", {}});
    m_keys.append({8.75f, y3, 1, 1, Qt::Key_K, "K", {}});
    m_keys.append({9.75f, y3, 1, 1, Qt::Key_L, "L", {}});
    m_keys.append({10.75f, y3, 1, 1, Qt::Key_Semicolon, ";", ":"});
    m_keys.append({11.75f, y3, 1, 1, Qt::Key_Apostrophe, "'", "\""});
    m_keys.append({12.75f, y3, 2.25f, 1, Qt::Key_Return, "ENTER", {}});

    // Numpad row 3
    m_keys.append({19, y3, 1, 1, Qt::Key_4, "4", {}});
    m_keys.append({20, y3, 1, 1, Qt::Key_5, "5", {}});
    m_keys.append({21, y3, 1, 1, Qt::Key_6, "6", {}});

    // Row 4: Bottom letter row
    float y4 = 4.25f;
    m_keys.append({0, y4, 2.25f, 1, kShortcutKeyLeftShift, "SHIFT", {}});
    m_keys.append({2.25f, y4, 1, 1, Qt::Key_Z, "Z", {}});
    m_keys.append({3.25f, y4, 1, 1, Qt::Key_X, "X", {}});
    m_keys.append({4.25f, y4, 1, 1, Qt::Key_C, "C", {}});
    m_keys.append({5.25f, y4, 1, 1, Qt::Key_V, "V", {}});
    m_keys.append({6.25f, y4, 1, 1, Qt::Key_B, "B", {}});
    m_keys.append({7.25f, y4, 1, 1, Qt::Key_N, "N", {}});
    m_keys.append({8.25f, y4, 1, 1, Qt::Key_M, "M", {}});
    m_keys.append({9.25f, y4, 1, 1, Qt::Key_Comma, ",", "<"});
    m_keys.append({10.25f, y4, 1, 1, Qt::Key_Period, ".", ">"});
    m_keys.append({11.25f, y4, 1, 1, Qt::Key_Slash, "/", "?"});
    m_keys.append({12.25f, y4, 2.75f, 1, kShortcutKeyRightShift, "SHIFT", {}});

    m_keys.append({16.5f, y4, 1, 1, Qt::Key_Up, "\xE2\x96\xB2", {}});  // ▲

    // Numpad row 4
    m_keys.append({19, y4, 1, 1, Qt::Key_1, "1", {}});
    m_keys.append({20, y4, 1, 1, Qt::Key_2, "2", {}});
    m_keys.append({21, y4, 1, 1, Qt::Key_3, "3", {}});
    m_keys.append({22, y4, 1, 2, Qt::Key_Enter, "ENT", {}});

    // Row 5: Modifier row
    float y5 = 5.25f;
    // Each modifier key is its own side, so a Morse adapter's two Ctrl
    // paddles can bind to dit and dah separately (#7354).
    m_keys.append({0, y5, 1.5f, 1, kShortcutKeyLeftCtrl, "CTRL", {}});
    m_keys.append({1.5f, y5, 1.25f, 1, Qt::Key_Super_L, "WIN", {}});
    m_keys.append({2.75f, y5, 1.25f, 1, kShortcutKeyLeftAlt, "ALT", {}});
    m_keys.append({4, y5, 6.25f, 1, Qt::Key_Space, "SPACE", {}});
    m_keys.append({10.25f, y5, 1.25f, 1, kShortcutKeyRightAlt, "ALT", {}});
    m_keys.append({11.5f, y5, 1.25f, 1, Qt::Key_Super_R, "WIN", {}});
    m_keys.append({12.75f, y5, 1.25f, 1, Qt::Key_Menu, "MENU", {}});
    m_keys.append({14, y5, 1, 1, kShortcutKeyRightCtrl, "CTRL", {}});

    m_keys.append({15.5f, y5, 1, 1, Qt::Key_Left, "\xE2\x97\x80", {}});   // ◀
    m_keys.append({16.5f, y5, 1, 1, Qt::Key_Down, "\xE2\x96\xBC", {}});   // ▼
    m_keys.append({17.5f, y5, 1, 1, Qt::Key_Right, "\xE2\x96\xB6", {}});  // ▶

    // Numpad row 5
    m_keys.append({19, y5, 2, 1, Qt::Key_0, "0", {}});
    m_keys.append({21, y5, 1, 1, Qt::Key_Period, ".", {}});
}

// ─── Geometry helpers ───────────────────────────────────────────────────────

QRectF KeyboardMapWidget::keyRect(const KeyCap& k) const
{
    float x = m_originX + k.x * (m_keyUnit + kKeyGap * m_keyUnit);
    float y = m_originY + k.y * (m_keyUnit + kKeyGap * m_keyUnit);
    float w = k.w * m_keyUnit + (k.w - 1) * kKeyGap * m_keyUnit;
    float h = k.h * m_keyUnit + (k.h - 1) * kKeyGap * m_keyUnit;
    return {x, y, w, h};
}

int KeyboardMapWidget::hitTest(const QPoint& pos) const
{
    for (int i = 0; i < m_keys.size(); ++i) {
        if (keyRect(m_keys[i]).contains(pos))
            return i;
    }
    return -1;
}

Qt::Key KeyboardMapWidget::selectedKey() const
{
    if (m_selectedIdx >= 0 && m_selectedIdx < m_keys.size())
        return m_keys[m_selectedIdx].qtKey;
    return Qt::Key_unknown;
}

// ─── Painting ───────────────────────────────────────────────────────────────

void KeyboardMapWidget::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    // A rounded card, so the map sits on a canon window's ground as its
    // other panels do.
    p.setPen(QPen(AetherSDR::ThemeManager::instance().color(this, "color.border.subtle"), 1));
    p.setBrush(AetherSDR::ThemeManager::instance().color(this, "color.background.0"));
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);

    float availW = width() - 2 * kMapPadding;
    float availH = height() - 2 * kMapPadding;
    float unitFromW = availW / kKeysW;
    float unitFromH = availH / kKeysH;
    m_keyUnit = std::min(unitFromW, unitFromH);
    // Centred, so a height-limited map keeps even margins on both sides.
    m_originX = (width() - m_keyUnit * kKeysW) / 2;
    m_originY = kMapPadding;

    QFont keyFont;
    keyFont.setPixelSize(std::max(8, static_cast<int>(m_keyUnit * 0.28f)));
    keyFont.setBold(true);

    QFont actionFont;
    actionFont.setPixelSize(std::max(6, static_cast<int>(m_keyUnit * 0.18f)));

    for (int i = 0; i < m_keys.size(); ++i) {
        const auto& k = m_keys[i];
        QRectF r = keyRect(k);

        // Look up bound action
        QKeySequence seq(k.qtKey);
        const auto* act = m_mgr->actionForKey(seq);

        // Determine colors
        QColor fill = kUnboundFill(this);
        QColor border = kUnboundBorder(this);
        if (act) {
            fill = categoryColor(act->category);
            border = fill.lighter(140);
        }

        // Hover highlight
        if (i == m_hoverIdx) {
            fill = fill.lighter(130);
            border = border.lighter(130);
        }

        // Selected highlight
        if (i == m_selectedIdx) {
            border = AetherSDR::ThemeManager::instance().color(this, "color.accent");
            fill = fill.lighter(150);
        }

        // Keyboard focus ring (shown when widget has focus)
        if (i == m_focusIdx && hasFocus()) {
            border = QColor(0xff, 0xff, 0x00);  // yellow focus ring
        }

        // Draw key background
        p.setPen(QPen(border, 1));
        p.setBrush(fill);
        p.drawRoundedRect(r, 4, 4);

        // Extra label (shift character, top-left)
        if (!k.extraLabel.isEmpty()) {
            p.setFont(actionFont);
            p.setPen(AetherSDR::ThemeManager::instance().color(this, "color.text.secondary"));
            QRectF extraR = r.adjusted(3, 2, -3, -r.height() * 0.6);
            p.drawText(extraR, Qt::AlignLeft | Qt::AlignTop, k.extraLabel);
        }

        // Key label (center-top)
        // White on a bound key's dark category fill; an unbound key follows
        // the theme, whose fill is light in a light theme.
        p.setFont(keyFont);
        p.setPen(act ? QColor(Qt::white)
                     : AetherSDR::ThemeManager::instance().color(this, "color.text.primary"));
        QRectF labelR = r;
        if (act)
            labelR = r.adjusted(0, 2, 0, -r.height() * 0.4);
        p.drawText(labelR, Qt::AlignCenter, k.label);

        // Action label (bottom, smaller)
        if (act) {
            p.setFont(actionFont);
            p.setPen(QColor(0xc0, 0xd0, 0xe0));
            QRectF actR = r.adjusted(2, r.height() * 0.55, -2, -2);
            QString actionText = act->displayName;
            QFontMetrics fm(actionFont);
            actionText = fm.elidedText(actionText, Qt::ElideRight,
                                       static_cast<int>(actR.width()));
            p.drawText(actR, Qt::AlignCenter, actionText);
        }
    }
}

// ─── Mouse interaction ──────────────────────────────────────────────────────

void KeyboardMapWidget::mousePressEvent(QMouseEvent* ev)
{
    int idx = hitTest(ev->pos());
    if (idx >= 0) {
        m_selectedIdx = idx;
        m_focusIdx = idx;
        update();
        emit keySelected(m_keys[idx].qtKey);
        announceKey(idx);
        ev->accept();
        return;
    }
    // A press between or around the keys is the window's, so it can drag it.
    ev->ignore();
}

void KeyboardMapWidget::mouseMoveEvent(QMouseEvent* ev)
{
    int idx = hitTest(ev->pos());
    if (idx != m_hoverIdx) {
        m_hoverIdx = idx;
        setCursor(idx >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
        update();
    }
    ev->accept();
}

void KeyboardMapWidget::leaveEvent(QEvent*)
{
    if (m_hoverIdx >= 0) {
        m_hoverIdx = -1;
        update();
    }
}

// ─── Keyboard navigation ────────────────────────────────────────────────────

void KeyboardMapWidget::keyPressEvent(QKeyEvent* ev)
{
    if (m_keys.isEmpty()) { QWidget::keyPressEvent(ev); return; }

    int next = m_focusIdx;
    switch (ev->key()) {
    case Qt::Key_Left:
        next = qMax(0, m_focusIdx - 1);
        break;
    case Qt::Key_Right:
        next = qMin(m_keys.size() - 1, m_focusIdx + 1);
        break;
    case Qt::Key_Up:
        next = findKeyVertical(m_focusIdx, true);
        break;
    case Qt::Key_Down:
        next = findKeyVertical(m_focusIdx, false);
        break;
    case Qt::Key_Home:
        next = 0;
        break;
    case Qt::Key_End:
        next = m_keys.size() - 1;
        break;
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Space:
        selectFocusKey();
        ev->accept();
        return;
    default:
        QWidget::keyPressEvent(ev);
        return;
    }

    if (next != m_focusIdx) {
        m_focusIdx = next;
        update();
        announceKey(m_focusIdx);
    }
    ev->accept();
}

void KeyboardMapWidget::focusInEvent(QFocusEvent* ev)
{
    QWidget::focusInEvent(ev);
    update();
    announceKey(m_focusIdx);
}

void KeyboardMapWidget::focusOutEvent(QFocusEvent* ev)
{
    QWidget::focusOutEvent(ev);
    update();
}

int KeyboardMapWidget::findKeyVertical(int idx, bool up) const
{
    if (idx < 0 || idx >= m_keys.size()) return qMax(0, idx);
    const KeyCap& cur = m_keys[idx];

    // Collect unique row y-values
    QVector<float> rowYs;
    for (const auto& k : m_keys) {
        bool found = false;
        for (float y : rowYs) { if (qAbs(y - k.y) < 0.1f) { found = true; break; } }
        if (!found) rowYs.append(k.y);
    }
    std::sort(rowYs.begin(), rowYs.end());

    int curRow = -1;
    for (int i = 0; i < rowYs.size(); ++i) {
        if (qAbs(rowYs[i] - cur.y) < 0.1f) { curRow = i; break; }
    }
    int targetRow = up ? curRow - 1 : curRow + 1;
    if (targetRow < 0 || targetRow >= rowYs.size()) return idx;

    float targetY = rowYs[targetRow];
    float curCX = cur.x + cur.w / 2.0f;
    int bestIdx = idx;
    float bestDist = std::numeric_limits<float>::max();
    for (int i = 0; i < m_keys.size(); ++i) {
        if (qAbs(m_keys[i].y - targetY) < 0.1f) {
            float cx = m_keys[i].x + m_keys[i].w / 2.0f;
            float dist = qAbs(cx - curCX);
            if (dist < bestDist) { bestDist = dist; bestIdx = i; }
        }
    }
    return bestIdx;
}

void KeyboardMapWidget::selectFocusKey()
{
    if (m_focusIdx < 0 || m_focusIdx >= m_keys.size()) return;
    m_selectedIdx = m_focusIdx;
    update();
    emit keySelected(m_keys[m_focusIdx].qtKey);
    announceKey(m_focusIdx);
}

void KeyboardMapWidget::announceKey(int idx)
{
    if (idx < 0 || idx >= m_keys.size()) return;
    const KeyCap& k = m_keys[idx];
    QKeySequence seq(k.qtKey);
    const auto* act = m_mgr->actionForKey(seq);
    // The CTRL, SHIFT, ALT and WIN caps read the same on both sides; say which one.
    const QString name = shortcutKeyName(k.qtKey, QKeySequence::PortableText)
                             ? shortcutKeyText(seq)
                             : k.label;
    QString desc = act
        ? tr("%1: %2").arg(name, act->displayName)
        : tr("%1: unbound").arg(name);
    setAccessibleDescription(desc);
    QAccessibleValueChangeEvent event(this, desc);
    QAccessible::updateAccessibility(&event);
}

} // namespace AetherSDR
