#pragma once

#include "CanonWindow.h"
#include "models/TerrainAnalysisModel.h"

#include <QList>

#include <array>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;

namespace AetherSDR {

class TerrainPlot;

// Tools → Terrain Analysis...: how strong an antenna is at each takeoff angle
// over the ground in front of it, and that ground's profile. It never transmits
// or controls the radio. MainWindow keeps the window after it closes, so the
// terrain and the kept curves last for the session.
class TerrainAnalysisWindow : public CanonWindow {
    Q_OBJECT

public:
    explicit TerrainAnalysisWindow(RadioModel* radio, QWidget* parent = nullptr);

private:
    struct Height {
        QDoubleSpinBox* spin{nullptr};
        QCheckBox* reversed{nullptr};
    };
    struct Kept {
        QString name;
        TerrainPattern pattern;
    };

    QGroupBox* makeTerrainGroup();
    QGroupBox* makeMapGroup();
    QGroupBox* makeAntennaGroup();
    QGroupBox* makeGroundGroup();

    void openFile();
    void fetchMap();
    void setMapStatus(const QString& text, bool warning);
    void showUnits();
    void pushStation();
    void showTerrain();
    void showPatterns();
    void showReadout();
    void syncRadioPosition();

    double perFoot() const;
    QString heightUnit() const;
    QString curveName() const;

    TerrainAnalysisModel* m_model;
    bool m_metric{false};
    bool m_loading{true};  // while controls are being set, not operated
    QString m_fileName;
    QString m_fetchedPosition;  // as typed
    QList<Kept> m_kept;

    QLabel* m_terrainName{nullptr};
    QLineEdit* m_position{nullptr};
    QPushButton* m_useRadio{nullptr};
    QSpinBox* m_bearing{nullptr};
    QCheckBox* m_downloads{nullptr};
    QPushButton* m_fetch{nullptr};
    QLabel* m_mapStatus{nullptr};
    QLabel* m_attribution{nullptr};
    QLabel* m_credit{nullptr};

    QDoubleSpinBox* m_frequency{nullptr};
    QComboBox* m_antenna{nullptr};
    std::array<Height, kTerrainMaxElements> m_heights;
    QComboBox* m_units{nullptr};

    QComboBox* m_soil{nullptr};
    QDoubleSpinBox* m_conductivity{nullptr};
    QDoubleSpinBox* m_permittivity{nullptr};
    QComboBox* m_method{nullptr};

    TerrainPlot* m_gainPlot{nullptr};
    TerrainPlot* m_profilePlot{nullptr};
    QLabel* m_peak{nullptr};
    QLabel* m_readout{nullptr};
    QPushButton* m_keep{nullptr};
    QPushButton* m_clearKept{nullptr};
};

} // namespace AetherSDR
