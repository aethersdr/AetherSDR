#include "GlassControls.h"

#include "CanonIndicators.h"
#include "CanonScrollBarStyle.h"
#include "GlassGround.h"
#include "LightCombo.h"
#include "LightComboPaint.h"
#include "RoundedMenu.h"
#include "core/ThemeManager.h"

#include <QAbstractButton>
#include <QAccessibilityHints>
#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QFontInfo>
#include <QGuiApplication>
#include <QLayout>
#include <QListView>
#include <QPainter>
#include <QPointer>
#include <QRadioButton>
#include <QStyleHints>
#include <QStyledItemDelegate>
#include <QStyleOptionButton>
#include <QTimer>
#include <QVariantAnimation>

#include <algorithm>
#include <typeinfo>

namespace AetherSDR::glasscontrol {

namespace {

constexpr int kSeparatorHeight = 9;

// A Plasma Style draws these controls itself (PlasmaStyle).
bool paintsControls()
{
    const ThemeManager& theme = ThemeManager::instance();
    return glassMenus() && !theme.isArtworkTheme(theme.activeTheme());
}

bool isSeparator(const QModelIndex& index)
{
    return index.data(Qt::AccessibleDescriptionRole).toString() == QLatin1String("separator");
}

class ComboDress final : public QObject {
public:
    explicit ComboDress(QComboBox* combo) : QObject(combo), m_combo(combo)
    {
        combo->setAttribute(Qt::WA_Hover);
        combo->installEventFilter(this);
        // Queued: after ThemeManager's own pass over the sheets it tracks.
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this] {
            if (m_box && !m_box->isVisible()) {
                dressList();
            }
            m_combo->update();
        }, Qt::QueuedConnection);
        m_opening.setDuration(lightcombo::kOpenMs);
        m_opening.setStartValue(0.0);
        m_opening.setEndValue(1.0);
        m_opening.setEasingCurve(QEasingCurve::OutCubic);
        connect(&m_opening, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
            m_progress = value.toDouble();
            if (m_box) {
                m_box->update();
                m_list->viewport()->update();
            }
        });
    }

    [[nodiscard]] stagelight::Palette palette() const
    {
        return GlassGround::active(m_combo) ? stagelight::paletteFor(m_combo)
                                            : stagelight::paletteAt(QStringLiteral("dialog"));
    }

    void paintRow(QPainter* p, const QStyleOptionViewItem& option, const QModelIndex& index) const
    {
        const stagelight::Palette c = palette();
        const double bottom = lightcombo::panel(m_box->size(), m_progress).bottom()
            - option.widget->mapTo(m_box, QPoint()).y();
        if (isSeparator(index)) {
            p->setPen(QPen(c.line, 1.0));
            const int y = option.rect.center().y();
            p->drawLine(option.rect.left() + 8, y, option.rect.right() - 8, y);
            return;
        }
        const bool chosen = index.row() == m_combo->currentIndex();
        lightcombo::drawRow(*p, c, option, index,
                            {lightcombo::rowFont(textFont(), chosen),
                             lightcombo::arrived(m_progress, index.row()), bottom, chosen});
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == m_combo) {
            switch (event->type()) {
            case QEvent::Paint:
                if (paintsControls()) {
                    paintField();
                    return true;
                }
                break;
            case QEvent::Enter:
            case QEvent::Leave:
            case QEvent::FocusIn:
            case QEvent::FocusOut:
                m_combo->update();
                break;
            default:
                break;
            }
        } else if (watched == m_box) {
            if (event->type() == QEvent::Show) {
                openList();
            } else if (event->type() == QEvent::Hide) {
                m_opening.stop();
                m_combo->update();
                // The theme may have changed while the list was open. Not while
                // it is being shown: that can replace its window.
                QTimer::singleShot(0, this, [this] {
                    if (m_box && !m_box->isVisible()) {
                        dressList();
                    }
                });
            } else if (event->type() == QEvent::Paint && m_dressed) {
                QPainter p(m_box);
                lightcombo::drawPanel(p, palette(), lightcombo::panel(m_box->size(), m_progress), m_progress);
                return true;
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    class Rows final : public QStyledItemDelegate {
    public:
        explicit Rows(ComboDress* dress) : QStyledItemDelegate(dress), m_dress(dress) {}
        QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex& index) const override
        {
            return {40, isSeparator(index) ? kSeparatorHeight : lightcombo::kRowHeight};
        }
        void paint(QPainter* p, const QStyleOptionViewItem& option, const QModelIndex& index) const override
        {
            m_dress->paintRow(p, option, index);
        }

    private:
        ComboDress* m_dress;
    };

    [[nodiscard]] QFont textFont() const
    {
        QFont f = m_combo->font();
        f.setPixelSize(QFontInfo(f).pixelSize());
        f.setWeight(QFont::Medium);
        return f;
    }

    void paintField()
    {
        lightcombo::Field field;
        field.font = textFont();
        field.snug = true;
        if (!m_combo->isEditable()) {
            field.text = m_combo->currentText();
            if (field.text.isEmpty() && m_combo->currentIndex() < 0) {
                field.text = m_combo->placeholderText();
                field.quiet = true;
            }
        }
        if (m_combo->currentIndex() >= 0) {
            field.icon = m_combo->itemIcon(m_combo->currentIndex());
        }
        field.enabled = m_combo->isEnabled();
        const QString cue = m_combo->property(kCueInkProperty).toString();
        if (!cue.isEmpty()) {
            field.ink = GlassGround::active(m_combo) ? ThemeManager::instance().color(m_combo, cue)
                                                     : ThemeManager::instance().colorAt(QStringLiteral("dialog"), cue);
            field.font.setWeight(QFont::Bold);
        }
        field.open = m_box && m_box->isVisible();
        field.pointed = m_combo->underMouse();
        field.focused = m_combo->hasFocus();
        const QString token = field.enabled && (field.open || field.pointed)
            ? QStringLiteral("color.canon.keyOn") : QStringLiteral("color.canon.key");
        auto& theme = ThemeManager::instance();
        const ThemeGradient key = GlassGround::active(m_combo) ? theme.gradient(m_combo, token)
                                                               : theme.gradientAt(QStringLiteral("dialog"), token);
        for (const auto& stop : key.stops) {
            field.key << QGradientStop(stop.at, stop.color);
        }
        QPainter p(m_combo);
        lightcombo::drawField(p, palette(), m_combo->size(), field);
    }

public:
    // `box` is Qt's window around the list, about to be shown for the first time.
    void adopt(QWidget* box)
    {
        auto* list = box->findChild<QListView*>();
        if (m_box || !list) {
            return;
        }
        m_box = box;
        m_list = list;
        m_ownSheet = list->styleSheet();
        box->installEventFilter(this);
        dressList();
    }

private:
    // Everything about the list that outlives one opening.
    void dressList()
    {
        const bool glass = paintsControls() && qtDelegate();
        if (glass != m_dressed) {
            m_dressed = glass;
            m_box->setAttribute(Qt::WA_TranslucentBackground, glass);
            if (!glass) {
                m_box->setAttribute(Qt::WA_NoSystemBackground, false);   // the line above set it too
            }
            m_box->setWindowFlag(Qt::NoDropShadowWindowHint, glass);
            // The press that closes the list doesn't open it again.
            m_box->setAttribute(Qt::WA_NoMouseReplay, glass);
            if (m_box->testAttribute(Qt::WA_WState_Created)) {
                GlassGround::recreateWindow(m_box);
            }
            const int edge = glass ? lightcombo::kHalo + lightcombo::kInside : 0;
            m_box->layout()->setContentsMargins(edge, edge, edge, edge);
            if (!glass) {
                if (m_qtRows) {
                    m_list->setItemDelegate(m_qtRows);
                }
                m_list->setStyleSheet(m_ownSheet);
                m_box->setStyleSheet(QString());
            }
        }
        if (glass) {
            m_list->setStyleSheet(ThemeManager::instance().resolveFor(m_combo, QStringLiteral(
                "QAbstractItemView { background: transparent; border: none; outline: none; padding: 0; margin: 0; }"
                "QAbstractItemView::item { border: none; padding: 0; margin: 0; }") + canonScrollBarRules()));
            m_list->viewport()->setAutoFillBackground(false);
            // A dialog's sheet can give every frame a border and padding.
            m_box->setStyleSheet(QStringLiteral("QComboBoxPrivateContainer { border: none; padding: 0; margin: 0; }"));
        }
    }

    // Qt swaps its own delegate when the style changes, and a drop-down may
    // have been given one that draws more than a name.
    [[nodiscard]] bool qtDelegate() const
    {
        const QAbstractItemDelegate* rows = m_list->itemDelegate();
        return rows == m_rows || rows->inherits("QComboBoxDelegate") || rows->inherits("QComboMenuDelegate")
            // Not by class name: a delegate without Q_OBJECT has Qt's.
            || typeid(*rows) == typeid(QStyledItemDelegate);
    }

    // Qt has sized and placed the window for its own rows: do it again for ours.
    void openList()
    {
        dressList();
        if (!m_dressed) {
            m_progress = 1.0;
            return;
        }
        if (m_list->itemDelegate() != m_rows) {
            m_qtRows = m_list->itemDelegate();
            if (!m_rows) {
                m_rows = new Rows(this);
            }
            m_list->setItemDelegate(m_rows);
        }
        // In Qt's menu-like lists, arrows at the ends stand in for a scroll bar.
        for (QWidget* part : m_box->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) {
            if (part->inherits("QComboBoxPrivateScroller")) {
                part->setFixedHeight(0);
            }
        }
        m_list->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        const QFontMetrics metrics(lightcombo::rowFont(textFont(), true));
        const QAbstractItemModel* model = m_combo->model();
        int widest = 0;
        int height = 0;
        int shown = 0;
        bool icons = false;
        for (int row = 0; row < m_combo->count(); ++row) {
            if (m_list->isRowHidden(row)) {
                continue;
            }
            const QModelIndex index = model->index(row, m_combo->modelColumn(), m_combo->rootModelIndex());
            widest = std::max(widest, metrics.horizontalAdvance(m_combo->itemText(row)));
            icons = icons || !m_combo->itemIcon(row).isNull();
            if (++shown <= m_combo->maxVisibleItems()) {
                height += isSeparator(index) ? kSeparatorHeight : lightcombo::kRowHeight;
            }
        }
        const QRect place = lightcombo::listGeometry(m_combo, QSize(widest + (icons ? 21 : 0), height),
                                                     shown > m_combo->maxVisibleItems());
        m_box->setMinimumSize(0, 0);
        m_box->setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
        m_box->setGeometry(place);
        const QMargins frame = m_box->contentsMargins();
        const int edge = lightcombo::kHalo + lightcombo::kInside;
        m_box->layout()->setContentsMargins(edge - frame.left(), edge - frame.top(),
                                            edge - frame.right(), edge - frame.bottom());
        // Qt pads its menu-like lists; it sets this again with each change of style.
        for (int i = 0; i < m_box->layout()->count(); ++i) {
            if (QSpacerItem* pad = m_box->layout()->itemAt(i)->spacerItem()) {
                pad->changeSize(0, 0);
            }
        }
        m_box->layout()->invalidate();
        m_box->layout()->setSpacing(0);
        m_box->layout()->activate();
        m_list->doItemsLayout();
        m_list->scrollTo(m_list->currentIndex());
        const bool still = QGuiApplication::styleHints()->accessibility()->motionPreference()
            == Qt::MotionPreference::ReducedMotion;
        m_progress = still ? 1.0 : 0.0;
        if (!still) {
            m_opening.start();
        }
        m_combo->update();
    }

    QComboBox*                      m_combo;
    QPointer<QWidget>               m_box;
    QPointer<QListView>             m_list;
    QPointer<QAbstractItemDelegate> m_qtRows;
    Rows*                           m_rows{nullptr};
    QVariantAnimation               m_opening;
    QString                         m_ownSheet;
    double                          m_progress{1.0};
    bool                            m_dressed{false};
};

class IndicatorDress final : public QObject {
public:
    explicit IndicatorDress(QAbstractButton* button) : QObject(button), m_button(button)
    {
        button->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::Paint && paintsControls() && paintButton()) {
            return true;
        }
        return QObject::eventFilter(watched, event);
    }

private:
    // As Qt paints it, but with our box in place of its own. False: as Qt does.
    bool paintButton()
    {
        const bool radio = qobject_cast<QRadioButton*>(m_button);
        const auto* check = qobject_cast<QCheckBox*>(m_button);
        if (check && check->checkState() == Qt::PartiallyChecked) {
            return false;
        }
        QStyleOptionButton option;
        option.initFrom(m_button);
        option.text = m_button->text();
        option.icon = m_button->icon();
        option.iconSize = m_button->iconSize();
        if (m_button->isDown()) {
            option.state |= QStyle::State_Sunken;
        }
        const auto boxIn = [&] {
            return m_button->style()->subElementRect(
                radio ? QStyle::SE_RadioButtonIndicator : QStyle::SE_CheckBoxIndicator, &option, m_button);
        };
        // At rest: a sheet can give a checked or focused box a wider border.
        const QStyle::State state = option.state;
        option.state &= QStyle::State_Enabled | QStyle::State_Active | QStyle::State_Raised;
        option.state |= QStyle::State_Off;
        const QRect box = boxIn();
        option.state = state | (m_button->isChecked() ? QStyle::State_On : QStyle::State_Off);
        const int side = std::min(box.width(), box.height());
        if (side < 6) {
            return false;
        }
        QPainter p(m_button);
        p.save();
        p.setClipRegion(QRegion(m_button->rect()) - boxIn().united(box));
        m_button->style()->drawControl(radio ? QStyle::CE_RadioButton : QStyle::CE_CheckBox, &option, &p, m_button);
        p.restore();
        paintIndicator(p, box, side, radio);
        return true;
    }

    void paintIndicator(QPainter& p, const QRect& box, int side, bool radio) const
    {
        const bool scoped = GlassGround::active(m_button);
        const auto color = [&](const char* name) {
            const QString token = QLatin1String("color.canon.") + QLatin1String(name);
            auto& theme = ThemeManager::instance();
            return scoped ? theme.color(m_button, token) : theme.colorAt(QStringLiteral("dialog"), token);
        };
        const bool on = m_button->isEnabled();
        const bool checked = m_button->isChecked();
        const bool pointed = on && m_button->underMouse();
        const QColor control = color("control");
        const QColor cyan = color("cyan");
        const QColor muted = color("muted");
        const QColor edge = !on ? color("line") : pointed ? cyan : color("lineHi");
        p.setRenderHint(QPainter::Antialiasing);
        // The drawing leaves one of its 18 parts free all around. At 18 it is
        // the shared picture's size (canonIndicatorRules()).
        const double scale = side == 18 ? 1.0 : side / 16.0;
        p.translate(box.center().x() + 0.5 - 9.0 * scale, box.center().y() + 0.5 - 9.0 * scale);
        p.scale(scale, scale);
        if (radio) {
            const QColor dot = on ? cyan : muted;
            detail::drawCanonRadio(p, control, checked ? dot : edge, checked ? 1.5 : 1.0, checked ? &dot : nullptr);
        } else if (checked) {
            const QColor tick = on ? color("onAccent") : control;
            detail::drawCanonCheck(p, on ? cyan : muted, on ? color("aqua") : muted, &tick);
        } else {
            detail::drawCanonCheck(p, control, edge, nullptr);
        }
        if (m_button->hasFocus()) {
            p.setPen(QPen(color("ink"), 2.0));
            p.setBrush(Qt::NoBrush);
            if (radio) {
                p.drawEllipse(QRectF(2.0, 2.0, 14.0, 14.0));
            } else {
                p.drawRoundedRect(QRectF(2.0, 2.0, 14.0, 14.0), 3.0, 3.0);
            }
        }
    }

    QAbstractButton* m_button;
};

constexpr const char* kDressName = "aetherControlDress";

}  // namespace

void dress(QComboBox* combo)
{
    if (dynamic_cast<LightCombo*>(combo) || combo->findChild<QObject*>(QLatin1String(kDressName), Qt::FindDirectChildrenOnly)) {
        return;
    }
    auto* dress = new ComboDress(combo);
    dress->setObjectName(QLatin1String(kDressName));
}

void dressIndicator(QAbstractButton* button)
{
    if (!button->findChild<QObject*>(QLatin1String(kDressName), Qt::FindDirectChildrenOnly)) {
        (new IndicatorDress(button))->setObjectName(QLatin1String(kDressName));
    }
}

void dressList(QWidget* box)
{
    if (auto* combo = qobject_cast<QComboBox*>(box->parentWidget())) {
        dress(combo);
        if (auto* dress = combo->findChild<QObject*>(QLatin1String(kDressName), Qt::FindDirectChildrenOnly)) {
            static_cast<ComboDress*>(dress)->adopt(box);
        }
    }
}

}  // namespace AetherSDR::glasscontrol
