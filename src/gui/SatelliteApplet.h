#pragma once

#include "core/SatelliteElementsStore.h"
#include "core/SatelliteLocal.h"

#include <QDateTime>
#include <QTimer>
#include <QWidget>

#include <array>
#include <optional>

class QGridLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;

namespace AetherSDR {

class SkyPlotWidget;

// The coming satellite passes over the station, worked out in AetherSDR from
// public orbit elements (RFC #8282). It shows; it does not tune, key or turn
// anything. It holds no radio.
class SatelliteApplet : public QWidget {
    Q_OBJECT

public:
    explicit SatelliteApplet(QWidget* parent = nullptr);

    // Where fetched orbit elements and the user's own satellites.json are
    // kept. Empty (the default) means nothing is read or fetched and the
    // elements are handed in with setElements.
    void setFolder(const QString& folder);
    void setElements(const SatelliteLocal::ElementFile& elements, const QVector<SatListEntry>& list);

    // The connected radio's own position, when it has a GPS fix. It is used in
    // place of the typed position while it is valid. Decimal degrees, north
    // and east positive.
    void setRadioPosition(bool valid, double latDeg, double lonDeg);

    // Also the test seams: `now` is this computer's clock.
    void refresh(const QDateTime& now);
    void applyList(const SatPassList& list, const QDateTime& now);
    static constexpr int kOutOfDateNames = 4;   // named in the status line; the rest are counted
    void updateDisplay(const QDateTime& now);
    void onTick(const QDateTime& now);

    // Passes rise and set at this height above the horizon.
    static constexpr double kHorizonDeg = 5.0;
    static constexpr int kRefreshS = 300;
    // The list under the boxes: how far ahead it looks and how long it gets.
    static constexpr int kLaterHours = 6;
    static constexpr int kLaterLines = 8;

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    QLabel* addRow(QGridLayout* grid, int row, const QString& name, const char* objectName);
    void selectPass(int index);
    void acceptStation();
    void start(const QDateTime& now);
    void applyStation();
    void showSettings(bool show);

    SatelliteElementsStore m_store;
    SatelliteLocal m_local;
    QString m_folder;
    QTimer m_tick;
    QDateTime m_workedOutAt;
    QString m_problem;              // why there is no list
    std::optional<SatPassList> m_list;
    QString m_selected;             // key of the chosen pass; empty = follow the first
    QString m_typedStation;
    std::optional<satcore::Station> m_radioStation;
    int m_minElevation{0};

    QWidget* m_passArea{nullptr};
    QLabel* m_name{nullptr};
    QLabel* m_countdown{nullptr};
    SkyPlotWidget* m_sky{nullptr};
    QLabel* m_position{nullptr};
    QLabel* m_peak{nullptr};
    QLabel* m_down{nullptr};
    QLabel* m_up{nullptr};
    QLabel* m_note{nullptr};
    std::array<QPushButton*, 3> m_passButtons{};
    std::array<QString, 3> m_passKeys;
    QLabel* m_later{nullptr};
    QLabel* m_status{nullptr};
    QWidget* m_settingsRow{nullptr};
    QSpinBox* m_minElevationSpin{nullptr};
    QLineEdit* m_stationEdit{nullptr};
    QLabel* m_stationSource{nullptr};
    QPushButton* m_settingsButton{nullptr};
};

} // namespace AetherSDR
