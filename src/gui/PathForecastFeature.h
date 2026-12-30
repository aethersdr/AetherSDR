#pragma once

#include "PathForecastController.h"
#include "core/CtyDatParser.h"

#include <QObject>
#include <QPointer>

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
// what is drawn on the map. PathForecastController does the work and
// PathForecastText has the words; this connects them to widgets.
class PathForecastFeature : public QObject {
    Q_OBJECT

public:
    // Both parts get parents when the dialog adds them to its layouts.
    explicit PathForecastFeature(QWidget* dialog);

    QGroupBox* controls() const { return m_controls; }
    QWidget* tablePanel() const { return m_tablePanel; }
    // The sidebar controls, in keyboard order.
    QList<QWidget*> tabOrder() const;

    // Offers to keep the history, for the place under that checkbox.
    QWidget* historyOffer() const;
    QWidget* powerField() const;
    void setBeaconPower(int dbm);

    void attach(MapDisplayWidget* map, PropForecastClient* client);
    void setCollector(PathReportCollector* collector);
    // Calculates only while the window is open.
    void setWindowOpen(bool open);

private:
    void buildControls(QWidget* dialog);
    void buildTablePanel(QWidget* dialog);
    void applyShown();
    void enterDestination();
    void enterPower(int dbm);
    void chooseDestination(const std::optional<PathForecastPosition>& place, bool showBest);
    void readPower();
    void readColors();
    void readStation();
    void refresh();
    void refreshHours();
    void announce(const QString& text);

    PathForecastController* m_controller;
    QPointer<MapDisplayWidget> m_map;
    QList<DxccEntity> m_countries;  // read when the first place needs a name
    QString m_placeName;
    QString m_tableName;  // of the place the table is for
    QString m_homeLabel;
    QString m_entryProblem;
    QString m_announced;
    int m_beaconPowerDbm{0};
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
