#include "StageTabBar.h"
#include "CanonIndicators.h"
#include "ModemChrome.h"
#include "RxStageReorder.h"
#include "core/ThemeManager.h"

#include <QAccessible>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QDrag>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMimeData>
#include <utility>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QResizeEvent>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>

namespace AetherSDR {

namespace {

// Row-drag payload: the stage id under a MIME type private to the source
// window. Must be per-window: both bars accept drops and RX/TX stage ids overlap
// (RX Eq=1 vs TX Gate=1), so a shared type would let an RX drag reorder the
// transmit chain.
QString stageMimeFor(const QString& prefix)
{
    return QStringLiteral("application/x-aethersdr-stage.") + prefix;
}

// The grab handle at the left of a chain-stage row. Two columns of dots, the
// conventional "this moves" mark, and the drag it starts carries a picture of
// the whole row so what follows the cursor is what was grabbed.
class StageGrip final : public QWidget {
public:
    explicit StageGrip(int stage, QString mime, std::function<void(int)> moveBy, QWidget* parent = nullptr)
        : QWidget(parent)
        , m_stage(stage)
        , m_mime(std::move(mime))
        , m_moveBy(std::move(moveBy))
    {
        setCursor(Qt::OpenHandCursor);
        setFixedWidth(kGripWidth);
        setFocusPolicy(Qt::StrongFocus);
        setToolTip(QObject::tr(
            "Drag this stage or focus its grip and press Up or Down to move it in the chain."));
    }

    static constexpr int kGripWidth = 12;
    static constexpr int kDotRows = 4;
    static constexpr qreal kDotStep = 4.0;
    static constexpr qreal kDotRadius = 1.1;

protected:
    bool event(QEvent* event) override
    {
        if (event->type() == QEvent::ShortcutOverride && hasFocus()
            && moveKey(*static_cast<QKeyEvent*>(event))) {
            event->accept();
            return true;
        }
        return QWidget::event(event);
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        if (moveKey(*event)) {
            event->accept();
            m_moveBy(event->key() == Qt::Key_Up ? -1 : 1);
            return;
        }
        QWidget::keyPressEvent(event);
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(ModemChrome::colour(ModemChrome::Colour::TextDim, this));
        const qreal spanY = (kDotRows - 1) * kDotStep;
        const qreal x0 = width() / 2.0 - kDotStep / 2.0;
        const qreal y0 = height() / 2.0 - spanY / 2.0;
        for (int r = 0; r < kDotRows; ++r) {
            for (int c = 0; c < 2; ++c) {
                p.drawEllipse(QPointF(x0 + c * kDotStep, y0 + r * kDotStep), kDotRadius, kDotRadius);
            }
        }
        if (hasFocus()) {
            p.setPen(ThemeManager::instance().color(this, QStringLiteral("color.accent")));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(rect().adjusted(0, 0, -1, -1), 3, 3);
        }
    }

    void mousePressEvent(QMouseEvent* ev) override
    {
        if (ev->button() == Qt::LeftButton) m_press = ev->pos();
    }

    void mouseMoveEvent(QMouseEvent* ev) override
    {
        if (!(ev->buttons() & Qt::LeftButton)) return;
        if ((ev->pos() - m_press).manhattanLength()
            < QApplication::startDragDistance()) {
            return;
        }
        auto* mime = new QMimeData;
        mime->setData(m_mime, QByteArray::number(m_stage));

        auto* drag = new QDrag(this);
        drag->setMimeData(mime);
        if (QWidget* row = parentWidget()) {
            drag->setPixmap(row->grab());
            drag->setHotSpot(mapTo(row, ev->pos()));
        }
        setCursor(Qt::ClosedHandCursor);
        drag->exec(Qt::MoveAction);
        setCursor(Qt::OpenHandCursor);
    }

private:
    static bool moveKey(const QKeyEvent& event)
    {
        // Qt also marks ordinary macOS arrow keys as keypad input.
        return (event.modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier
            && (event.key() == Qt::Key_Up || event.key() == Qt::Key_Down);
    }

    int     m_stage;
    QString m_mime;
    std::function<void(int)> m_moveBy;
    QPoint  m_press;
};

// Footer toggle: the family's accent token for text and hover border, plus a
// translucent fill when checked so it reads as a state, not a selected page.
// Tokens are resolved and re-applied on theme change by
// ThemeManager::applyStyleSheet(). Disabled uses the column's disabled text.
QString footerToggleStyle(StageTabBar::Accent accent)
{
    const char* accentToken = "{{color.accent.warning}}";
    const char* fill  = "{{color.toggle.footer.warning.background.checked}}";
    const char* hover = "{{color.toggle.footer.warning.background.hover}}";
    switch (accent) {
    case StageTabBar::Accent::Amber:
        break;
    case StageTabBar::Accent::Red:
        accentToken = "{{color.accent.danger}}";
        fill = "{{color.toggle.footer.danger.background.checked}}";
        hover = "{{color.toggle.footer.danger.background.hover}}";
        break;
    case StageTabBar::Accent::Green:
        accentToken = "{{color.accent.success}}";
        fill = "{{color.toggle.footer.success.background.checked}}";
        hover = "{{color.toggle.footer.success.background.hover}}";
        break;
    }
    return QStringLiteral(
        "QPushButton { text-align: left; color: %1; }"
        "QPushButton:disabled { color: {{color.text.disabled}}; }"
        "QPushButton:hover:enabled { border-color: %1; }"
        "QPushButton:checked { border-color: %1; background: %2; }"
        "QPushButton:checked:hover { background: %3; }")
        .arg(QLatin1String(accentToken), QLatin1String(fill), QLatin1String(hover));
}

QPushButton* makeStageTab(const QString& text)
{
    auto* b = new QPushButton(text);
    b->setProperty("chrome", "tab");
    b->setCheckable(true);
    b->setFlat(true);
    b->setStyleSheet(QStringLiteral("text-align: left;"));
    b->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    b->setMinimumHeight(36);
    return b;
}

// A row as the chrome sheet draws it, and the lowest that still holds its text.
constexpr int kRowHeight = 30;
constexpr int kLowestRow = 16;
constexpr int kFooterGap = 8;

int tabFontPx(int rowHeight)
{
    return rowHeight < 20 ? 12 : 13;
}

int rowSpacing(int rowHeight)
{
    return rowHeight >= 27 ? 2 : rowHeight >= 20 ? 1 : 0;
}

} // namespace

StageTabBar::StageTabBar(const QString& objectPrefix, QWidget* parent)
    : QFrame(parent)
    , m_prefix(objectPrefix)
    , m_mime(stageMimeFor(objectPrefix))
{
    setObjectName(objectPrefix + QStringLiteral("TabsFrame"));
    setAttribute(Qt::WA_StyledBackground, true);
    // The chrome sheet lives on the column rather than on the window. A Qt
    // stylesheet cascades to every descendant, and its 14 px base font reaches
    // inside the stage panels, which were drawn against the application font:
    // three points more is enough to push the minus sign out of a knob's 76 px
    // value editor. The column lives only in the canon windows (AetherRX,
    // AetherTX), so it wears the chrome's canon look.
    applyCanonSheet(this, [this] { return sheet(); });
    setFixedWidth(180);
    setAcceptDrops(true);
    installEventFilter(this);

    m_rows = new QVBoxLayout(this);
    m_rows->setContentsMargins(6, 6, 6, 6);
    m_rows->setSpacing(2);

    m_group = new QButtonGroup(this);
    m_group->setExclusive(true);
    connect(m_group, &QButtonGroup::idClicked, this, &StageTabBar::stageSelected);
}

QString StageTabBar::sheet() const
{
    const QString chrome =
        ModemChrome::styleSheet(ModemChrome::Scale::Dialog, ModemChrome::Look::Canon, this);
    if (m_rowHeight == 0 || m_rowHeight == kRowHeight) {
        return chrome;
    }
    return chrome + QStringLiteral(
        "QFrame QPushButton[chrome=\"tab\"] { min-height: %1px; padding-top: 0; "
        "padding-bottom: 0; font-size: %2px; }")
        .arg(m_rowHeight - 2).arg(tabFontPx(m_rowHeight));
}

void StageTabBar::fitRows(int entries)
{
    m_fitEntries = entries;
    refitRows();
}

void StageTabBar::refitRows()
{
    if (m_fitEntries == 0) {
        return;
    }
    int fixed = kFooterGap + m_rows->contentsMargins().top() + m_rows->contentsMargins().bottom();
    for (const QWidget* w : m_footerWidgets) {
        fixed += w->sizeHint().height();
    }
    int twoLined = 0;
    int shown = 0;
    for (const Row& r : m_stages) {
        if (r.row->isHidden()) { continue; }
        ++shown;
        twoLined += r.note.isEmpty() ? 0 : 1;
    }
    const int entries = std::max(m_fitEntries, shown);
    const int rows = entries + m_toggleRows;
    int row = kRowHeight;
    for (; row > kLowestRow; --row) {
        QFont text = font();
        text.setPixelSize(tabFontPx(row));
        const int twoLines = std::max(row, 2 * QFontMetrics(text).lineSpacing()
                                                + (row == kRowHeight ? 10 : 2));
        const int gaps = rows + static_cast<int>(m_footerWidgets.size());
        if (fixed + (rows - twoLined) * row + twoLined * twoLines + gaps * rowSpacing(row)
            <= height()) {
            break;
        }
    }
    if (row == m_rowHeight) {
        return;
    }
    m_rowHeight = row;
    m_rows->setSpacing(rowSpacing(row));
    ThemeManager::instance().applyStyleSheet(this, sheet());
    if (m_gear) {
        m_gear->setFixedHeight(row);
    }
}

void StageTabBar::resizeEvent(QResizeEvent* event)
{
    QFrame::resizeEvent(event);
    refitRows();
    update();
}

bool StageTabBar::event(QEvent* event)
{
    if (event->type() == QEvent::LayoutRequest) {
        update();   // the bars follow the rows
    }
    return QFrame::event(event);
}

// Two bars in the columns of the grips' dots, joined at both ends, along each
// run of rows that cannot be moved. A single such row has none.
void StageTabBar::paintEvent(QPaintEvent* event)
{
    QFrame::paintEvent(event);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(ModemChrome::colour(ModemChrome::Colour::TextDim, this), 1.5));
    const QWidget* first = nullptr;
    const QWidget* last = nullptr;
    const auto draw = [&] {
        if (first != last) {
            const qreal reach = (StageGrip::kDotRows - 1) * StageGrip::kDotStep / 2.0;
            const auto middle = [this](const QWidget* pad) {
                return QRectF(QPointF(pad->mapTo(this, QPoint())), QSizeF(pad->size())).center();
            };
            const QPointF top = middle(first) - QPointF(StageGrip::kDotStep / 2.0, reach);
            const QPointF foot = middle(last) + QPointF(StageGrip::kDotStep / 2.0, reach);
            p.drawRoundedRect(QRectF(top, foot), 1.5, 1.5);
        }
        first = last = nullptr;
    };
    for (int i = 0; i < m_rows->count(); ++i) {
        const QWidget* row = m_rows->itemAt(i)->widget();
        if (row && row->isHidden()) { continue; }
        const auto stage = std::find_if(m_stages.cbegin(), m_stages.cend(),
                                        [row](const Row& r) { return row && r.row == row; });
        if (stage == m_stages.cend() || !stage->indent) {
            draw();
            continue;
        }
        first = first ? first : stage->indent;
        last = stage->indent;
    }
    draw();
}

void StageTabBar::setHost(Host host)
{
    m_host = std::move(host);
}

void StageTabBar::addStage(int id, const QString& label, bool wantsCheckbox)
{
    // Object names carry no spaces: the automation bridge splits its command
    // line on whitespace, so "aetherTxTabFinal Output" is a target it can
    // never name. Accessible names keep the label as written.
    const QString slug = QString(label).remove(QLatin1Char(' '));

    auto* tab = makeStageTab(label);
    tab->setObjectName(m_prefix + QStringLiteral("Tab") + slug);
    tab->setAccessibleName(label + QStringLiteral(" stage"));
    m_group->addButton(tab, id);

    // One row: the grip, the tab that selects the page, then the stage's
    // on/off box at the right-hand end. Three separate widgets on purpose —
    // grabbing the grip must not change pages, clicking the tab must not
    // switch the stage off, and neither must start a drag.
    auto* row = new QWidget;
    auto* rowBox = new QHBoxLayout(row);
    rowBox->setContentsMargins(0, 0, 0, 0);
    rowBox->setSpacing(4);

    Row entry;
    entry.id = id;
    entry.row = row;
    entry.label = label;

    const bool chainStage = m_host.isChainStage && m_host.isChainStage(id);
    if (chainStage) {
        auto* grip = new StageGrip(id, m_mime, [this, id](int direction) { moveStageBy(id, direction); });
        grip->setObjectName(m_prefix + QStringLiteral("Grip") + slug);
        grip->setAccessibleName(tr("%1 chain position").arg(label));
        grip->setAccessibleDescription(tr("Press Up or Down to move this stage."));
        entry.grip = grip;
        rowBox->addWidget(grip);
    } else {
        // Not in the chain, so nothing to drag — but the label still starts
        // where every other label starts.
        entry.indent = new QWidget;
        entry.indent->setFixedWidth(StageGrip::kGripWidth);
        rowBox->addWidget(entry.indent);
    }

    rowBox->addWidget(tab, 1);

    if (wantsCheckbox && m_host.setStageEnabled) {
        auto* box = new QCheckBox;
        box->setObjectName(m_prefix + QStringLiteral("Enable") + slug);
        box->setAccessibleName(label + QStringLiteral(" stage enabled"));
        box->setToolTip(tr("Enable the %1 stage. Unchecked, the chain passes "
                           "straight through it.").arg(label));
        connect(box, &QCheckBox::toggled, this, [this, id](bool on) {
            if (m_syncing || !m_host.setStageEnabled) return;
            m_host.setStageEnabled(id, on);
        });
        entry.check = box;
        rowBox->addWidget(box);
    } else {
        // Nothing to bypass here, so no box — but the row still ends where
        // the others end rather than running past them.
        auto* pad = new QWidget;
        pad->setFixedWidth(18);
        rowBox->addWidget(pad);
    }

    m_rows->addWidget(row);
    m_stages.append(entry);
    refitRows();
}

void StageTabBar::beginFooter()
{
    // The stretch that pushes the footer to the bottom goes in once, however
    // many things end up down there.
    if (m_footerStarted) return;
    m_rows->addStretch(1);
    m_footerStarted = true;
}

void StageTabBar::addFooterWidget(QWidget* w)
{
    beginFooter();
    // Indented to the column's one left edge, like every other row.
    auto* row = new QWidget;
    auto* box = new QHBoxLayout(row);
    box->setContentsMargins(0, 0, 0, 0);
    box->setSpacing(4);
    auto* pad = new QWidget;
    pad->setFixedWidth(StageGrip::kGripWidth);
    box->addWidget(pad);
    box->addWidget(w, 1);
    m_rows->addWidget(row);
    m_footerWidgets.append(w);
    refitRows();
}

QPushButton* StageTabBar::addFooterToggle(const QString& label, const QString& objectName,
                                          const QString& tooltip)
{
    return addFooterToggleRow({{label, objectName, tooltip}}).constFirst();
}

QVector<QPushButton*> StageTabBar::addFooterToggleRow(const QVector<FooterToggle>& toggles)
{
    beginFooter();

    // Not indented: the grip pad the stage rows carry lines a label up with
    // the labels above it, but these are buttons, and a button starts where
    // the column does.
    auto* row = new QWidget;
    auto* rowBox = new QHBoxLayout(row);
    rowBox->setContentsMargins(0, 0, 0, 0);
    rowBox->setSpacing(4);

    QVector<QPushButton*> made;
    made.reserve(toggles.size());
    for (const FooterToggle& t : toggles) {
        auto* button = makeStageTab(t.label);
        button->setObjectName(t.objectName);
        button->setAccessibleName(t.label);
        button->setToolTip(t.tooltip);
        // Not in m_group: checking it must not deselect the current stage
        // page, and the page tabs must not uncheck it. Its own checked
        // colour, too -- the tab sheet's checked state reads as "this page
        // is showing", and an engaged bypass or a running capture has to
        // read as a state instead.
        ThemeManager::instance().applyStyleSheet(button, footerToggleStyle(t.accent));
        // Equal shares of the row: a short label must not shrink its half.
        rowBox->addWidget(button, 1);
        made.append(button);
    }
    m_rows->addWidget(row);
    m_lastToggleRow = rowBox;
    ++m_toggleRows;
    refitRows();
    return made;
}

void StageTabBar::addFooterGearButton(const QString& accessibleName,
                                      const QString& objectName,
                                      const QString& tooltip)
{
    beginFooter();

    // A stage tab in every respect but the label: the same chrome, height,
    // hover and radius as the rows above, so it reads as part of the column
    // rather than a control dropped onto it. Square, glyph centred.
    auto* button = makeStageTab(QString::fromUtf8("\xe2\x9a\x99"));   // ⚙
    button->setCheckable(false);
    button->setObjectName(objectName);
    button->setAccessibleName(accessibleName);
    button->setToolTip(tooltip);
    // Same vertical padding as the tabs (left to the chrome sheet) so the
    // gear stands exactly as tall as the BYPASS beside it; only the side
    // padding goes, so the glyph centres in a square. Hover behaves like the
    // toggles beside it -- the text brightens and the border shows -- in
    // neutral grey, since the gear has no colour family of its own.
    button->setFixedWidth(36);
    ThemeManager::instance().applyStyleSheet(button, QStringLiteral(
        "QPushButton { text-align: center; font-size: 18px;"
        "              padding-left: 0; padding-right: 0; }"
        "QPushButton:hover { color: {{color.text.primary}};"
        "                    border-color: {{color.border.strong}}; }"));
    connect(button, &QPushButton::clicked, this, &StageTabBar::footerButtonClicked);

    m_gear = button;
    if (m_lastToggleRow) {
        // Exactly as tall as the toggle it sits beside: the larger glyph
        // would otherwise push it a couple of pixels past the row.
        if (auto* item = m_lastToggleRow->itemAt(0)) {
            if (auto* sibling = item->widget())
                button->setFixedHeight(sibling->sizeHint().height());
        }
        // Leftmost, so the gear leads the row and the toggle fills what is
        // left.
        m_lastToggleRow->insertWidget(0, button, 0);
        return;
    }

    // No toggle row to join: its own row, flush with the column's edge like
    // the toggle rows, with the gear at the left.
    auto* row = new QWidget;
    auto* rowBox = new QHBoxLayout(row);
    rowBox->setContentsMargins(0, 0, 0, 0);
    rowBox->setSpacing(4);
    rowBox->addWidget(button, 0);
    rowBox->addStretch(1);
    m_rows->addWidget(row);
}

void StageTabBar::setCurrentStage(int id)
{
    if (auto* b = m_group->button(id)) b->setChecked(true);
}

int StageTabBar::currentStage() const
{
    return m_group->checkedId();
}

void StageTabBar::setStageNote(int id, const QString& note, const QString& reason,
                               const QString& boxHint)
{
    for (Row& r : m_stages) {
        if (r.id != id) continue;
        if (r.note == note) return;
        r.note = note;
        auto* tab = qobject_cast<QPushButton*>(m_group->button(id));
        if (!tab) return;
        // The box's own height would cap a row that has a second line.
        if (r.check && !note.isEmpty()) r.row->layout()->setAlignment(r.check, Qt::AlignVCenter);
        tab->setText(note.isEmpty() ? r.label : r.label + QLatin1Char('\n') + note);
        // Dimmed, never hidden: the word says why, the tone only follows it.
        ThemeManager::instance().applyStyleSheet(tab, note.isEmpty()
            ? QStringLiteral("text-align: left;")
            : QStringLiteral("QPushButton { text-align: left; color: {{color.text.secondary}}; }"));
        tab->setAccessibleDescription(note.isEmpty() ? r.hint : reason);
        QAccessibleEvent tabEvent(tab, QAccessible::DescriptionChanged);
        QAccessible::updateAccessibility(&tabEvent);
        if (r.check) {
            r.check->setAccessibleDescription(boxHint);
            QAccessibleEvent boxEvent(r.check, QAccessible::DescriptionChanged);
            QAccessible::updateAccessibility(&boxEvent);
        }
        refitRows();
        return;
    }
}

void StageTabBar::setStageHint(int id, const QString& hint)
{
    for (Row& r : m_stages) {
        if (r.id != id) continue;
        r.hint = hint;
        auto* tab = m_group->button(id);
        if (!tab) return;
        tab->setToolTip(hint);
        if (r.note.isEmpty()) tab->setAccessibleDescription(hint);
    }
}

void StageTabBar::setStageAvailable(int id, bool available)
{
    for (const Row& r : m_stages) {
        if (r.id == id && r.check) r.check->setEnabled(available);
    }
}

QString StageTabBar::stageNote(int id) const
{
    for (const Row& r : m_stages) {
        if (r.id == id) return r.note;
    }
    return {};
}

void StageTabBar::refreshFromHost()
{
    if (m_host.stageEnabled) {
        m_syncing = true;
        for (const Row& r : m_stages) {
            if (!r.check) continue;
            const bool on = m_host.stageEnabled(r.id);
            if (r.check->isChecked() != on) r.check->setChecked(on);
        }
        m_syncing = false;
    }
    relayoutRows();
}

bool StageTabBar::eventFilter(QObject* watched, QEvent* event)
{
    if (watched != this) return QFrame::eventFilter(watched, event);
    switch (event->type()) {
        case QEvent::DragEnter:
        case QEvent::DragMove: {
            auto* ev = static_cast<QDragMoveEvent*>(event);
            if (ev->mimeData()->hasFormat(m_mime)) {
                ev->acceptProposedAction();
                return true;
            }
            break;
        }
        case QEvent::Drop: {
            auto* ev = static_cast<QDropEvent*>(event);
            if (!ev->mimeData()->hasFormat(m_mime)) break;
            dropStageAt(ev->mimeData()->data(m_mime).toInt(),
                        ev->position().toPoint().y());
            ev->acceptProposedAction();
            return true;
        }
        default:
            break;
    }
    return QFrame::eventFilter(watched, event);
}

void StageTabBar::dropStageAt(int movedId, int y)
{
    if (!m_host.chainOrder || !m_host.commitChainOrder) return;
    if (m_host.isChainStage && !m_host.isChainStage(movedId)) return;

    const QVector<int> order = m_host.chainOrder();

    // The middles of the rows those ids occupy, in the same order, so the
    // rule can be arithmetic — see RxStageReorder.
    QVector<int> midpoints;
    midpoints.reserve(order.size());
    for (int id : order) {
        const QWidget* row = nullptr;
        for (const Row& r : m_stages) {
            if (r.id == id) { row = r.row; break; }
        }
        if (!row) return;             // a chain id with no row: do nothing
        midpoints.append(row->y() + row->height() / 2);
    }

    const QVector<int> next = RxStageReorder::dropped(order, movedId, midpoints, y);
    if (next == order) return;
    m_host.commitChainOrder(next);
    relayoutRows();
}

void StageTabBar::moveStageBy(int id, int direction)
{
    if (!m_host.chainOrder || !m_host.commitChainOrder) { return; }
    if (m_host.isChainStage && !m_host.isChainStage(id)) { return; }
    QVector<int> order = m_host.chainOrder();
    const qsizetype from = order.indexOf(id);
    const qsizetype to = from + direction;
    if (from < 0 || to < 0 || to >= order.size()) { return; }
    order.move(from, to);
    m_host.commitChainOrder(order);
    relayoutRows();
}

void StageTabBar::setStageShown(int id, bool shown)
{
    for (const Row& r : m_stages) {
        if (r.id == id) { r.row->setVisible(shown); }
    }
    refitRows();
    update();
}

bool StageTabBar::isStageShown(int id) const
{
    return std::any_of(m_stages.cbegin(), m_stages.cend(),
                       [id](const Row& r) { return r.id == id && !r.row->isHidden(); });
}

void StageTabBar::relayoutRows()
{
    if (!m_host.chainOrder) return;

    // Non-chain rows hold their declared position; the chain rows fill the
    // gaps between them in the host's order.
    const QVector<int> chain = m_host.chainOrder();
    QVector<int> wanted;
    wanted.reserve(m_stages.size());
    int nextChain = 0;
    for (const Row& r : m_stages) {
        const bool isChain = m_host.isChainStage && m_host.isChainStage(r.id);
        if (!isChain) {
            wanted.append(r.id);
            continue;
        }
        if (nextChain < chain.size()) wanted.append(chain[nextChain++]);
    }
    // Anything the host did not list still needs a row, after the rest.
    for (const Row& r : m_stages) {
        if (!wanted.contains(r.id)) wanted.append(r.id);
    }

    if (wanted == m_laidOut) return;
    m_laidOut = wanted;

    for (int i = 0; i < wanted.size(); ++i) {
        for (const Row& r : m_stages) {
            if (r.id != wanted[i]) continue;
            m_rows->removeWidget(r.row);
            m_rows->insertWidget(i, r.row);
            const qsizetype position = chain.indexOf(r.id);
            if (r.grip && position >= 0) {
                const QString description = tr("Position %1 of %2. Press Up or Down to move this stage.")
                    .arg(position + 1).arg(chain.size());
                if (r.grip->accessibleDescription() != description) {
                    r.grip->setAccessibleDescription(description);
                    QAccessibleEvent event(r.grip, QAccessible::DescriptionChanged);
                    QAccessible::updateAccessibility(&event);
                }
            }
            break;
        }
    }
}

} // namespace AetherSDR
