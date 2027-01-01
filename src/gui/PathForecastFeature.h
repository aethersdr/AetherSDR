#pragma once

#include "map/PathForecastHeat.h"

#include <QObject>
#include <QPointer>

#include <atomic>
#include <memory>

class QCheckBox;
class QComboBox;
class QFormLayout;
class QGroupBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;

namespace AetherSDR {

class MapDisplayWidget;
class PathForecastCaption;
class PathForecastFold;
class PathForecastLegend;
class PathForecastTableView;

// AetherMap's path forecast: the sidebar section, the table under the map, and
// what is drawn on the map. PathForecastLayerModel does the work
// and has the words; this connects it to widgets and gives the chances colors.
class PathForecastFeature : public QObject {
    Q_OBJECT

public:
    // Both parts get parents when the dialog adds them to its layouts.
    PathForecastFeature(PathForecastLayerModel* model, QWidget* dialog);
    ~PathForecastFeature() override;

    QGroupBox* controls() const { return m_controls; }
    QWidget* tablePanel() const { return m_tablePanel; }
    // The sidebar controls, in keyboard order.
    QList<QWidget*> tabOrder() const;

    // Offers to keep the history, for the place under that checkbox.
    QWidget* historyOffer() const;
    QWidget* powerField() const;
    void setBeaconPower(int dbm);

    void attach(MapDisplayWidget* map, PropForecastClient* client);
    // Calculates only while the window is open.
    void setWindowOpen(bool open);

private:
    void buildControls(QWidget* dialog);
    void buildTablePanel(QWidget* dialog);
    void applyShown();
    void enterDestination();
    void chooseDestination(const std::optional<PathForecastPosition>& place, bool showBest);
    void startHeat();
    void cancelHeat();
    void readColors();
    void readStation();
    void refresh();
    void refreshHours();
    void announce(const QString& text);

    QPointer<PathForecastLayerModel> m_model;
    QPointer<MapDisplayWidget> m_map;
    QVector<PathForecastHeat::Stop> m_stops;
    std::shared_ptr<std::atomic_bool> m_heatJob;
    QString m_tableName;  // of the place the table is for
    QString m_homeLabel;
    QString m_entryProblem;
    QString m_announced;
    bool m_windowOpen{false};

    QGroupBox* m_controls{nullptr};
    QFormLayout* m_form{nullptr};
    QCheckBox* m_show{nullptr};
    QComboBox* m_band{nullptr};
    QComboBox* m_hour{nullptr};
    QLineEdit* m_place{nullptr};
    QPushButton* m_clear{nullptr};
    QSpinBox* m_power{nullptr};
    QLabel* m_notes{nullptr};
    QLabel* m_historyOffer{nullptr};

    QWidget* m_tablePanel{nullptr};
    PathForecastFold* m_fold{nullptr};
    QLabel* m_title{nullptr};
    QLabel* m_tableNote{nullptr};  // what the numbers are, or why there are none
    PathForecastLegend* m_legend{nullptr};
    PathForecastTableView* m_table{nullptr};
    PathForecastCaption* m_caption{nullptr};
};

} // namespace AetherSDR
