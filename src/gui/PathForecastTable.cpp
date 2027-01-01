#include "PathForecastTable.h"

#include "core/ThemeManager.h"

#include <QEvent>
#include <QFont>
#include <QHeaderView>
#include <QPainter>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QStyledItemDelegate>

#include <cmath>

namespace AetherSDR {

namespace {

constexpr int kRowHeight = 19;
constexpr int kHeaderHeight = 20;
constexpr int kMinCellWidth = 22;
constexpr int kLabelWidth = 44;
constexpr double kRadius = 3.0;

class CellDelegate final : public QStyledItemDelegate {
public:
    CellDelegate(const QVector<PathForecastHeat::Stop>& stops, QObject* parent)
        : QStyledItemDelegate(parent)
        , m_stops(stops)
    {
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override
    {
        const ThemeManager& theme = ThemeManager::instance();
        const QRectF cell = QRectF(option.rect).adjusted(1.0, 1.0, -1.0, -1.0);
        const QColor ground = theme.color(option.widget, "color.canon.nested");
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(Qt::NoPen);
        painter->setBrush(ground);
        painter->drawRoundedRect(cell, kRadius, kRadius);
        const QVariant chance = index.data(PathForecastTableModel::ChanceRole);
        if (chance.isValid()) {
            const QColor heat = PathForecastHeat::colorAt(m_stops, chance.toDouble());
            painter->setBrush(heat);
            painter->drawRoundedRect(cell, kRadius, kRadius);
            // Whichever ink stands out more on the blended cell.
            const auto light = [](const QColor& c) {
                return 0.299 * c.redF() + 0.587 * c.greenF() + 0.114 * c.blueF();
            };
            const double back = light(heat) * heat.alphaF() + light(ground) * (1.0 - heat.alphaF());
            const QColor ink = theme.color(option.widget, "color.canon.ink");
            const QColor other = theme.color(option.widget, "color.canon.ground");
            painter->setPen(std::abs(light(ink) - back) >= std::abs(light(other) - back) ? ink
                                                                                         : other);
            QFont font = option.font;
            font.setPixelSize(10);
            painter->setFont(font);
            painter->drawText(cell, Qt::AlignCenter, index.data().toString());
        }
        painter->restore();
    }

private:
    const QVector<PathForecastHeat::Stop>& m_stops;
};

} // namespace

void PathForecastTableModel::setTable(const std::optional<PathForecastTable>& table)
{
    m_table = table;
    emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1));
    emit headerDataChanged(Qt::Horizontal, 0, columnCount() - 1);
    emit headerDataChanged(Qt::Vertical, 0, rowCount() - 1);
}

int PathForecastTableModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : PathForecastTable::kBands;
}

int PathForecastTableModel::columnCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : PathForecastTable::kHours;
}

QVariant PathForecastTableModel::data(const QModelIndex& index, int role) const
{
    if (!m_table || !index.isValid()) {
        return {};
    }
    const float chance = m_table->chance[index.row()][index.column()];
    switch (role) {
    case ChanceRole:
        return chance;
    case Qt::DisplayRole: {
        // Blank means under 1 percent, as the other texts put it.
        return chance < PathForecastText::kLowestPercent
            ? QString()
            : QString::number(std::lround(chance * 100.0));
    }
    case Qt::AccessibleTextRole:
    case Qt::ToolTipRole:
        return PathForecastText::cell(index.row(), m_table->firstHour + index.column(), chance);
    default:
        return {};
    }
}

QVariant PathForecastTableModel::headerData(int section, Qt::Orientation orientation,
                                            int role) const
{
    if (orientation == Qt::Vertical) {
        if (role == Qt::DisplayRole || role == Qt::AccessibleTextRole) {
            return PathForecastText::band(section);
        }
        if (role == Qt::FontRole && m_table) {
            QFont font;
            font.setBold(m_table->best().band == section);
            return font;
        }
        return {};
    }
    if (!m_table) {
        return role == Qt::DisplayRole ? QVariant(QString()) : QVariant();
    }
    const QString hour = PathForecastText::hour(m_table->firstHour + section);
    if (role == Qt::DisplayRole) {
        return (m_table->firstHour + section) % 2 == 0 ? hour.left(2) : QString();
    }
    return role == Qt::AccessibleTextRole ? QVariant(tr("%1 UTC").arg(hour)) : QVariant();
}

PathForecastTableView::PathForecastTableView(QWidget* parent)
    : QTableView(parent)
    , m_model(new PathForecastTableModel(this))
{
    setModel(m_model);
    setItemDelegate(new CellDelegate(m_stops, this));
    setSelectionMode(QAbstractItemView::SingleSelection);
    setEditTriggers(QAbstractItemView::NoEditTriggers);
    setTabKeyNavigation(false);
    setShowGrid(false);
    setFrameShape(QFrame::NoFrame);
    setCornerButtonEnabled(false);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    horizontalHeader()->setMinimumSectionSize(kMinCellWidth);
    horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    horizontalHeader()->setSectionsClickable(false);
    horizontalHeader()->setHighlightSections(false);
    horizontalHeader()->setFixedHeight(kHeaderHeight);
    verticalHeader()->setMinimumSectionSize(kRowHeight);
    verticalHeader()->setDefaultSectionSize(kRowHeight);
    verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    verticalHeader()->setSectionsClickable(false);
    verticalHeader()->setHighlightSections(false);
    verticalHeader()->setFixedWidth(kLabelWidth);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    ThemeManager::instance().applyStyleSheet(this, QStringLiteral(
        "QTableView { background: transparent; border: none; }"
        "QHeaderView { background: transparent; border: none; }"
        "QTableCornerButton::section { background: transparent; border: none; }"
        "QHeaderView::section { background: transparent; border: none; padding: 0px;"
        " color: {{color.canon.inkSoft}}; font-size: 11px; }"));
}

void PathForecastTableView::setTable(const std::optional<PathForecastTable>& table)
{
    m_model->setTable(table);
    viewport()->update();
}

void PathForecastTableView::setStops(const QVector<PathForecastHeat::Stop>& stops)
{
    m_stops = stops;
    viewport()->update();
}

void PathForecastTableView::showCell(int row, int column)
{
    const QScopedValueRollback quiet(m_quiet, true);
    setCurrentIndex(m_model->index(row, column));
}

void PathForecastTableView::currentChanged(const QModelIndex& current, const QModelIndex& previous)
{
    QTableView::currentChanged(current, previous);
    viewport()->update();
    if (!m_quiet && current.isValid()) {
        emit cellChosen(current.row(), current.column());
    }
}

void PathForecastTableView::paintEvent(QPaintEvent* event)
{
    QTableView::paintEvent(event);
    const ThemeManager& theme = ThemeManager::instance();
    QPainter painter(viewport());
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(Qt::NoBrush);
    if (m_model->table()) {
        const PathForecastTable::Opening best = m_model->table()->best();
        if (best.chance >= PathForecastTable::kLowestOpening) {
            const QRect around = visualRect(m_model->index(best.band, best.firstHour))
                                     .united(visualRect(m_model->index(best.band, best.lastHour)));
            painter.setPen(QPen(theme.color(this, "color.canon.ink"), 2.0));
            painter.drawRoundedRect(QRectF(around).adjusted(1.0, 1.0, -1.0, -1.0), kRadius + 1.0,
                                    kRadius + 1.0);
        }
    }
    if (currentIndex().isValid()) {
        painter.setPen(QPen(theme.color(this, "color.canon.aqua"), hasFocus() ? 2.5 : 1.5,
                            hasFocus() ? Qt::SolidLine : Qt::DotLine));
        painter.drawRoundedRect(QRectF(visualRect(currentIndex())).adjusted(2.5, 2.5, -2.5, -2.5),
                                kRadius - 1.0, kRadius - 1.0);
    }
}

void PathForecastTableView::resizeEvent(QResizeEvent* event)
{
    QTableView::resizeEvent(event);
    const bool scrolls = width() < kLabelWidth + PathForecastTable::kHours * kMinCellWidth;
    setFixedHeight(kHeaderHeight + PathForecastTable::kBands * kRowHeight
                   + (scrolls ? horizontalScrollBar()->sizeHint().height() : 0));
}

PathForecastFold::PathForecastFold(QWidget* parent)
    : QToolButton(parent)
{
    setAutoRaise(true);
    setFixedSize(22, 20);
    ThemeManager::instance().applyStyleSheet(
        this, QStringLiteral("QToolButton { border: none; padding: 0px; background: transparent; }"
                             "QToolButton:hover, QToolButton:focus"
                             " { background: {{color.canon.key|color.canon.nested}}; }"));
    setOpen(true);
    connect(this, &QToolButton::clicked, this, [this] {
        m_chosen = true;
        setOpen(!m_open);
    });
}

void PathForecastFold::setRoom(QWidget* room)
{
    room->installEventFilter(this);
    setOpen(room->height() >= kRoomForTable);
}

bool PathForecastFold::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::Resize && !m_chosen) {
        setOpen(static_cast<QWidget*>(watched)->height() >= kRoomForTable);
    }
    return QToolButton::eventFilter(watched, event);
}

void PathForecastFold::setOpen(bool open)
{
    setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
    setAccessibleName(open ? tr("Hide the forecast table") : tr("Show the forecast table"));
    setToolTip(accessibleName());
    if (m_open != open) {
        m_open = open;
        emit openChanged();
    }
}

} // namespace AetherSDR
