#pragma once

#include "core/SatelliteElementsStore.h"
#include "core/SatelliteLocal.h"

#include <QDateTime>
#include <QTimer>
#include "CanonSurface.h"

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
class SatelliteApplet : public CanonApplet {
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
    // Why the user's own satellites.json was not used; empty when it was, or
    // when there is none. Shown, because a file with a mistake is ignored whole.
    void setListError(const QString& error);
    QDateTime workedOutAt() const { return m_workedOutAt; }
    SatelliteElementsStore& store() { return m_store; }
    // Pure: is something last done at `last` to be done again at `now`? Yes
    // when `seconds` have gone by, and also when the clock has been set back
    // (a time sync), which must not put it off by as long as the clock moved.
    static bool due(const QDateTime& last, const QDateTime& now, int seconds);

    // Passes rise and set at this height above the horizon.
    static constexpr double kHorizonDeg = 5.0;
    static constexpr int kRefreshS = 300;
    // How often an open applet looks at whether a fetch is due. Looking reads
    // file times, so it is not done on every tick.
    static constexpr int kFetchCheckS = 60;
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
    // One pass, as far as telling it from another goes. Its times move by a
    // second or two each time the list is worked out, so two are the same
    // pass when the key matches and the times overlap. The key, not the
    // name shown: two entries in the list may share a name.
    struct PassId {
        QString key;
        QDateTime aos;
        QDateTime los;
    };

    QDateTime m_workedOutAt;
    QDateTime m_fetchCheckedAt;
    QString m_problem;              // why there is no list
    QString m_stationProblem;       // what is wrong with the position as typed
    QString m_listError;            // why the user's satellites.json was not used
    QStringList m_refusedHosts;     // as of the last refresh
    std::optional<SatPassList> m_list;
    std::optional<PassId> m_chosen; // not set = follow whichever is next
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
    std::array<PassId, 3> m_boxPasses;
    QLabel* m_later{nullptr};
    QLabel* m_status{nullptr};
    QWidget* m_settingsRow{nullptr};
    QSpinBox* m_minElevationSpin{nullptr};
    QLineEdit* m_stationEdit{nullptr};
    QLabel* m_stationSource{nullptr};
    QPushButton* m_settingsButton{nullptr};
};

} // namespace AetherSDR
