#pragma once

#include "core/PathForecastView.h"
#include "map/PathForecastHeat.h"

#include <QAbstractTableModel>
#include <QTableView>

#include <optional>

namespace AetherSDR {

// Bands by hours. Every cell has its band, hour, and percent as text for
// screen readers, so nothing depends on the colors.
class PathForecastTableModel final : public QAbstractTableModel {
    Q_OBJECT

public:
    enum Role { ChanceRole = Qt::UserRole };

    using QAbstractTableModel::QAbstractTableModel;

    void setTable(const std::optional<PathForecastTable>& table);
    const std::optional<PathForecastTable>& table() const { return m_table; }

    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation,
                        int role = Qt::DisplayRole) const override;

private:
    std::optional<PathForecastTable> m_table;
};

// The current cell is the band and hour of the map: arrow keys or a click move
// it. A line surrounds the best opening.
class PathForecastTableView final : public QTableView {
    Q_OBJECT

public:
    explicit PathForecastTableView(QWidget* parent = nullptr);

    void setTable(const std::optional<PathForecastTable>& table);
    void setStops(const QVector<PathForecastHeat::Stop>& stops);
    // Moves the current cell without reporting it.
    void showCell(int row, int column);

signals:
    void cellChosen(int row, int column);

protected:
    void currentChanged(const QModelIndex& current, const QModelIndex& previous) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    PathForecastTableModel* m_model;
    QVector<PathForecastHeat::Stop> m_stops;
    bool m_quiet{false};
};

} // namespace AetherSDR
