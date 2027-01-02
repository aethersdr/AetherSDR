#include "LightCombo.h"

#include "CanonScrollBarStyle.h"
#include "LightComboPaint.h"
#include "StageLight.h"
#include "core/ThemeManager.h"

#include <QAccessibilityHints>
#include <QApplication>
#include <QKeyEvent>
#include <QLinearGradient>
#include <QListView>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QRadialGradient>
#include <QScreen>
#include <QStyleHints>
#include <QStyledItemDelegate>
#include <QVBoxLayout>
#include <QVariantAnimation>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

using namespace stagelight;
using namespace lightcombo;

namespace {

constexpr int kFieldHeight = 24;
constexpr double kRadius = 7.0;
constexpr int kLeft = 8;            // before the text
constexpr int kChevron = 8;
constexpr int kRight = 7;           // after the chevron
constexpr int kGap = 5;

constexpr int kRowPixels = 11;
constexpr int kDrop = 4;            // between the field and the list

void drawChevron(QPainter& p, const QPointF& at, bool up, const QColor& color)
{
    const double way = up ? -1.0 : 1.0;
    p.setPen(QPen(color, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPolyline(QPolygonF({at + QPointF(-0.5 * kChevron, -2.0 * way), at + QPointF(0.0, 2.0 * way),
                              at + QPointF(0.5 * kChevron, -2.0 * way)}));
}

// Bright in the middle, gone at both ends.
QLinearGradient lightLine(const QRectF& along, const QColor& color, double strength)
{
    QLinearGradient light(along.topLeft(), along.topRight());
    light.setColorAt(0.0, withAlpha(color, 0.0));
    light.setColorAt(0.5, withAlpha(color, strength));
    light.setColorAt(1.0, withAlpha(color, 0.0));
    return light;
}

} // namespace

namespace lightcombo {

void drawField(QPainter& p, const Palette& c, const QSize& size, const Field& field)
{
    p.setRenderHint(QPainter::Antialiasing);
    const bool on = field.enabled;
    const bool near = on && (field.open || field.pointed);
    const QRectF box = QRectF(QPointF(), QSizeF(size)).adjusted(0.5, 0.5, -0.5, -0.5);
    const double radius = std::min(kRadius, 0.5 * box.height());

    QLinearGradient fill(box.topLeft(), box.bottomLeft());
    const QColor base = mixed(c.ground, c.ink, on ? 0.10 : 0.04);
    fill.setColorAt(0.0, near ? mixed(base, c.accent, 0.12) : base);
    fill.setColorAt(1.0, mixed(c.ground, c.ink, 0.03));
    if (!field.key.isEmpty()) {
        // The same glass as the keys beside it.
        QGradientStops stops = field.key;
        for (QGradientStop& stop : stops) {
            stop.second = withAlpha(stop.second, on ? 1.0 : 0.4);
        }
        fill.setStops(stops);
    }
    p.setBrush(fill);
    p.setPen(QPen(!on ? c.line : near ? c.accent : c.lineHi, 1.0));
    p.drawRoundedRect(box, radius, radius);
    p.setBrush(Qt::NoBrush);
    if (on) {
        const QRectF foot(box.left() + 8.0, box.bottom() - 1.2, box.width() - 16.0, 1.6);
        p.fillRect(foot, lightLine(foot, c.accent, near ? 1.0 : 0.45));
    }
    if (field.focused && !field.open) {
        p.setPen(QPen(c.ink, 2.0));
        p.drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
    }

    const QFontMetricsF metrics(field.font);
    const double icon = field.icon.isNull() ? 0.0 : std::min(16.0, size.height() - 4.0);
    const double lead = icon > 0.0 ? icon + 5.0 : 0.0;
    // A field sized for a plain drop-down has less room beside its text.
    const double around = kLeft + kGap + kChevron + kRight - 1.0;
    const bool tight = field.snug && metrics.horizontalAdvance(field.text) + lead > size.width() - around;
    const double left = tight ? 5.0 : kLeft;
    const double right = tight ? 4.0 : kRight;
    const double gap = tight ? 2.0 : kGap;
    if (icon > 0.0) {
        field.icon.paint(&p, QRectF(left, 0.5 * (size.height() - icon), icon, icon).toRect(),
                         Qt::AlignCenter, on ? QIcon::Normal : QIcon::Disabled);
    }
    const QRectF text(left + lead, 0.0, size.width() - left - lead - gap - kChevron - right + 1.0, size.height());
    p.setFont(field.font);
    p.setPen(!on || field.quiet ? c.muted : field.ink.isValid() ? field.ink : c.ink);
    p.drawText(text, Qt::AlignLeft | Qt::AlignVCenter,
               metrics.elidedText(field.text, Qt::ElideRight, text.width()));
    drawChevron(p, QPointF(size.width() - right - 0.5 * kChevron, 0.5 * size.height()), field.open,
                !on ? c.muted : near ? c.accent : c.soft);
}

QRectF panel(const QSize& size, double progress)
{
    const QRectF whole = QRectF(QPointF(), QSizeF(size)).adjusted(kHalo, kHalo, -kHalo, -kHalo);
    return {whole.topLeft(), QSizeF(whole.width(), whole.height() * (0.35 + 0.65 * progress))};
}

void drawPanel(QPainter& p, const Palette& c, const QRectF& box, double progress)
{
    p.setRenderHint(QPainter::Antialiasing);
    p.setBrush(Qt::NoBrush);
    for (int i = kHalo - 1; i > 0; --i) {
        const double fade = 1.0 - double(i) / kHalo;
        p.setPen(QPen(withAlpha(c.accent, 0.10 * fade * fade * progress), 1.6));
        p.drawRoundedRect(box.adjusted(-i, -i, i, i), 9.0 + i, 9.0 + i);
    }
    QPainterPath shape;
    shape.addRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), 9.0, 9.0);
    QLinearGradient fill(box.topLeft(), box.bottomLeft());
    fill.setColorAt(0.0, mixed(mixed(c.ground, c.ink, 0.07), c.accent, 0.10));
    fill.setColorAt(1.0, mixed(c.ground, c.ink, 0.045));
    p.fillPath(shape, fill);
    p.setPen(QPen(mixed(c.lineHi, c.accent, 0.45), 1.0));
    p.drawPath(shape);
    const QRectF top(box.left() + 10.0, box.top(), box.width() - 20.0, 1.6);
    p.fillRect(top, lightLine(top, c.accent, 0.95));
}

double arrived(double progress, int row)
{
    return std::clamp(2.0 * progress - 0.12 * std::min(row, 8), 0.0, 1.0);
}

void drawRow(QPainter& p, const Palette& c, const QStyleOptionViewItem& option, const QModelIndex& index,
             const Row& look)
{
    const bool usable = index.flags() & Qt::ItemIsEnabled;
    const bool pointed = usable && (option.state & QStyle::State_Selected);
    const QRectF row = QRectF(option.rect).adjusted(0.0, 1.0, 0.0, -1.0)
                           .translated(-8.0 * (1.0 - look.arrived), 0.0);
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.setOpacity(look.arrived);
    p.setClipRect(QRectF(option.rect).intersected(QRectF(0.0, 0.0, option.rect.right() + 1.0, look.bottom)),
                  Qt::IntersectClip);
    if (pointed) {
        QLinearGradient wash(row.topLeft(), row.topRight());
        wash.setColorAt(0.0, withAlpha(c.accent, 0.34));
        wash.setColorAt(1.0, withAlpha(c.accent, 0.07));
        p.setPen(QPen(withAlpha(c.accent, 0.55), 1.0));
        p.setBrush(wash);
        p.drawRoundedRect(row.adjusted(0.5, 0.5, -0.5, -0.5), 5.0, 5.0);
    }
    if (look.chosen) {
        const QPointF at(row.left() + 6.0, row.center().y());
        QRadialGradient glow(at, 11.0);
        glow.setColorAt(0.0, withAlpha(c.accent, 0.45));
        glow.setColorAt(1.0, withAlpha(c.accent, 0.0));
        p.setPen(Qt::NoPen);
        p.setBrush(glow);
        p.drawEllipse(at, 11.0, 11.0);
        p.setBrush(c.bright);
        p.drawRoundedRect(QRectF(at.x() - 1.25, at.y() - 6.0, 2.5, 12.0), 1.25, 1.25);
    }
    QRectF text = row.adjusted(14.0, 0.0, -8.0, 0.0);
    if (const QIcon icon = index.data(Qt::DecorationRole).value<QIcon>(); !icon.isNull()) {
        icon.paint(&p, QRect(qRound(text.left()), qRound(row.center().y() - 8.0), 16, 16),
                   Qt::AlignCenter, usable ? QIcon::Normal : QIcon::Disabled);
        text.setLeft(text.left() + 21.0);
    }
    p.setFont(look.font);
    p.setPen(!usable ? c.muted : look.chosen ? c.bright : pointed ? c.ink : c.soft);
    p.drawText(text, Qt::AlignLeft | Qt::AlignVCenter,
               QFontMetricsF(look.font).elidedText(index.data(Qt::DisplayRole).toString(), Qt::ElideRight,
                                                   text.width()));
    p.restore();
}

QFont rowFont(QFont field, bool chosen)
{
    field.setPixelSize(std::max(field.pixelSize(), kRowPixels));
    field.setWeight(chosen ? QFont::DemiBold : QFont::Normal);
    return field;
}

QRect listGeometry(const QComboBox* combo, const QSize& content, bool scrolls)
{
    const int around = 2 * (kHalo + kInside);
    const auto sized = [&](int height, bool scrolling) {
        return QSize(std::max(combo->width() + 2 * kHalo, content.width() + 26 + around + (scrolling ? 12 : 0)), height);
    };
    QSize size = sized(content.height() + around, scrolls);
    QPoint at = combo->mapToGlobal(QPoint(-kHalo, combo->height() + kDrop - kHalo));
    if (const QScreen* screen = combo->screen()) {
        const QRect room = screen->availableGeometry();
        const int foot = combo->mapToGlobal(QPoint(0, -kDrop + kHalo)).y();
        // For the whole window, whose halo may leave the screen.
        const int below = room.bottom() + kHalo - at.y();
        const int above = foot + kHalo - room.top();
        if (size.height() > below) {
            const bool up = size.height() <= above || above > below;
            if (size.height() > above) {
                const int most = std::max(up ? above : below, kRowHeight + around);
                size = sized(around + (most - around) / kRowHeight * kRowHeight, true);
            }
            if (up) {
                at.setY(foot - size.height());
            }
        }
        at.setX(std::max(room.left() - kHalo, std::min(at.x(), room.right() + kHalo - size.width())));
    }
    return {at, size};
}

} // namespace lightcombo

// The open list: a window of its own around a list view on the combo's model.
class LightComboPopup final : public QWidget
{
public:
    explicit LightComboPopup(LightCombo* combo);

    void open();
    [[nodiscard]] double progress() const { return m_progress; }
    // The panel as far as it has unrolled.
    [[nodiscard]] QRectF panel() const { return lightcombo::panel(size(), m_progress); }
    [[nodiscard]] LightCombo* combo() const { return m_combo; }
    // The field's, but never smaller than kRowPixels.
    [[nodiscard]] QFont rowFont(bool chosen) const;

protected:
    void paintEvent(QPaintEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    LightCombo* m_combo;
    QListView* m_list;
    QVariantAnimation* m_opening;
    double m_progress{1.0};
};

namespace {

class RowPainter final : public QStyledItemDelegate
{
public:
    explicit RowPainter(LightComboPopup* popup) : QStyledItemDelegate(popup), m_popup(popup) {}

    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override { return {40, kRowHeight}; }

    void paint(QPainter* p, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        const bool chosen = index.row() == m_popup->combo()->currentIndex();
        drawRow(*p, paletteFor(m_popup), option, index,
                {m_popup->rowFont(chosen), arrived(m_popup->progress(), index.row()),
                 m_popup->panel().bottom() - option.widget->mapTo(m_popup, QPoint()).y(), chosen});
    }

private:
    LightComboPopup* m_popup;
};

} // namespace

LightComboPopup::LightComboPopup(LightCombo* combo)
    : QWidget(combo, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint)
    , m_combo(combo)
    , m_list(new QListView(this))
    , m_opening(new QVariantAnimation(this))
{
    setAttribute(Qt::WA_TranslucentBackground);
    // The press that closes the list is not also a press on what lies under it:
    // on the field it would open the list again.
    setAttribute(Qt::WA_NoMouseReplay);
    auto* box = new QVBoxLayout(this);
    const int edge = kHalo + kInside;
    box->setContentsMargins(edge, edge, edge, edge);
    box->addWidget(m_list);
    m_list->setModel(combo->model());
    m_list->setModelColumn(combo->modelColumn());
    m_list->setItemDelegate(new RowPainter(this));
    m_list->setFrameShape(QFrame::NoFrame);
    m_list->setMouseTracking(true);
    m_list->setUniformItemSizes(true);
    m_list->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->viewport()->setAutoFillBackground(false);
    ThemeManager::instance().applyStyleSheet(m_list,
        QStringLiteral("QListView { background: transparent; border: none; outline: none; }") + canonScrollBarRules());
    m_list->installEventFilter(this);
    connect(m_list, &QListView::entered, this, [this](const QModelIndex& index) {
        if (index.flags() & Qt::ItemIsEnabled) {
            m_list->setCurrentIndex(index);
        }
    });
    connect(m_list, &QListView::clicked, this, [this](const QModelIndex& index) { m_combo->choose(index.row()); });
    // What was pointed at may be gone.
    for (const auto signal : {&QAbstractItemModel::rowsInserted, &QAbstractItemModel::rowsRemoved}) {
        connect(combo->model(), signal, this, &QWidget::hide);
    }
    connect(combo->model(), &QAbstractItemModel::modelReset, this, &QWidget::hide);
    m_opening->setDuration(kOpenMs);
    m_opening->setStartValue(0.0);
    m_opening->setEndValue(1.0);
    m_opening->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_opening, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
        m_progress = value.toDouble();
        update();
        m_list->viewport()->update();
    });
}

QFont LightComboPopup::rowFont(bool chosen) const { return lightcombo::rowFont(m_combo->textFont(), chosen); }

void LightComboPopup::open()
{
    const int count = m_combo->count();
    const QFontMetrics metrics(rowFont(true));
    int widest = 0;
    for (int i = 0; i < count; ++i) {
        widest = std::max(widest, metrics.horizontalAdvance(m_combo->itemText(i)));
    }
    const int rows = std::min(count, kMaxRows);
    setGeometry(listGeometry(m_combo, QSize(widest, rows * kRowHeight), count > rows));
    setAccessibleName(m_combo->accessibleName());
    m_list->setAccessibleName(m_combo->accessibleName());
    // The bridge's name for an open list.
    setObjectName(QStringLiteral("aetherComboPopup"));
    const QModelIndex now = m_combo->model()->index(m_combo->currentIndex(), m_combo->modelColumn());
    m_list->setCurrentIndex(now);
    const bool still = QGuiApplication::styleHints()->accessibility()->motionPreference()
        == Qt::MotionPreference::ReducedMotion;
    m_progress = still ? 1.0 : 0.0;
    show();
    m_list->scrollTo(now);
    m_list->setFocus(Qt::PopupFocusReason);
    if (!still) {
        m_opening->start();
    }
}

void LightComboPopup::hideEvent(QHideEvent* event)
{
    m_opening->stop();
    setObjectName(QString());
    m_combo->update();
    QWidget::hideEvent(event);
}

bool LightComboPopup::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_list && event->type() == QEvent::KeyPress) {
        const auto* key = static_cast<QKeyEvent*>(event);
        switch (key->key()) {
        case Qt::Key_Return:
        case Qt::Key_Enter:
        case Qt::Key_Select:
        case Qt::Key_Space:
            m_combo->choose(m_list->currentIndex().row());
            return true;
        case Qt::Key_Up:
        case Qt::Key_Down:
            if (!(key->modifiers() & Qt::AltModifier)) {
                break;
            }
            [[fallthrough]];
        case Qt::Key_Escape:
        case Qt::Key_F4:
        case Qt::Key_Tab:
        case Qt::Key_Backtab:
            hide();
            return true;
        default:
            break;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void LightComboPopup::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    drawPanel(p, paletteFor(this), panel(), m_progress);
}

// ── The field ───────────────────────────────────────────────────────────

LightCombo::LightCombo(QWidget* parent, int fontPixels) : GuardedComboBox(parent), m_fontPixels(fontPixels)
{
    setAttribute(Qt::WA_Hover);
    setCursor(Qt::PointingHandCursor);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, qOverload<>(&QWidget::update));
}

QFont LightCombo::textFont() const
{
    QFont f = font();
    f.setPixelSize(m_fontPixels);
    f.setWeight(QFont::Medium);
    return f;
}

bool LightCombo::isOpen() const { return m_popup && m_popup->isVisible(); }

void LightCombo::showPopup()
{
    if (count() == 0 || isOpen() || !isEnabled()) {
        return;
    }
    if (!m_popup) {
        m_popup = new LightComboPopup(this);
    }
    m_popup->open();
    update();
}

void LightCombo::hidePopup()
{
    if (m_popup) {
        m_popup->hide();
    }
    GuardedComboBox::hidePopup();
}

void LightCombo::choose(int row)
{
    const QModelIndex index = model()->index(row, modelColumn(), rootModelIndex());
    if (!index.isValid() || !(index.flags() & Qt::ItemIsEnabled)) {
        return;
    }
    const QString text = itemText(row);
    const QPointer<LightCombo> self(this);
    hidePopup();
    setCurrentIndex(row);
    if (self) {
        emit activated(row);
    }
    if (self) {
        emit textActivated(text);
    }
}

QSize LightCombo::sizeHint() const
{
    const QFontMetrics metrics(textFont());
    int text = minimumContentsLength() * metrics.horizontalAdvance(QLatin1Char('X'));
    if (sizeAdjustPolicy() != AdjustToMinimumContentsLengthWithIcon) {
        for (int i = 0; i < count(); ++i) {
            text = std::max(text, metrics.horizontalAdvance(itemText(i)));
        }
    }
    return {kLeft + text + 1 + kGap + kChevron + kRight, kFieldHeight};
}

QSize LightCombo::minimumSizeHint() const { return sizeHint(); }

void LightCombo::changeEvent(QEvent* event)
{
    GuardedComboBox::changeEvent(event);
    if (event->type() == QEvent::EnabledChange && !isEnabled()) {
        hidePopup();
    }
}

void LightCombo::hideEvent(QHideEvent* event)
{
    hidePopup();
    GuardedComboBox::hideEvent(event);
}

void LightCombo::enterEvent(QEnterEvent* event)
{
    GuardedComboBox::enterEvent(event);
    update();
}

void LightCombo::leaveEvent(QEvent* event)
{
    GuardedComboBox::leaveEvent(event);
    update();
}

void LightCombo::paintEvent(QPaintEvent*)
{
    const Palette c = paletteFor(this);
    Field field;
    field.font = textFont();
    field.text = currentText();
    field.enabled = isEnabled();
    field.open = isOpen();
    field.pointed = underMouse();
    field.focused = hasFocus();
    if (c.glint.isValid()) {
        const bool near = field.enabled && (field.open || field.pointed);
        const ThemeGradient key = ThemeManager::instance().gradient(
            this, near ? QStringLiteral("color.canon.keyOn") : QStringLiteral("color.canon.key"));
        for (const auto& stop : key.stops) {
            field.key << QGradientStop(stop.at, stop.color);
        }
    }
    QPainter p(this);
    drawField(p, c, size(), field);
}

} // namespace AetherSDR
