#pragma once

#include "CanonWindow.h"
#include "models/TerrainAnalysisModel.h"

#include <QList>
#include <QPushButton>
#include <QTimer>

#include <array>
#include <functional>
#include <optional>

class QButtonGroup;
class QCheckBox;
class QLabel;
class QLayout;
class QLineEdit;
class QSpinBox;
class QStackedWidget;

namespace AetherSDR {

class LightCombo;
class LightKnob;
class TerrainGainView;
class TerrainMast;
class TerrainSceneView;

// Tools → Terrain Analysis...: how strong an antenna is at each takeoff angle
// over the ground in front of it, drawn as light over that ground. It is made
// like AetherTX: where the signal comes from at the left, a live picture, and
// its controls below. It never transmits or controls the radio. MainWindow keeps
// the window after it closes, so the terrain and the kept curves last for the
// session.
class TerrainAnalysisWindow : public CanonWindow {
    Q_OBJECT

public:
    explicit TerrainAnalysisWindow(RadioModel* radio, QWidget* parent = nullptr);

private:
    struct Height {
        // What is calculated with. The knob shows it in the chosen units, and
        // changing those must not round the antenna to another height.
        double feet{0.0};
        double mostFeet{kTerrainMaxElementFt};
        LightKnob* knob{nullptr};
        QString keys; // the knob's own description of its keys
        QPushButton* reversed{nullptr};  // none for the first
        bool isReversed() const { return reversed && reversed->isChecked(); }
    };
    struct Band {
        QPushButton* chip{nullptr};
        double low{0.0};
        double high{0.0};
    };
    struct Kept {
        QString name;
        TerrainPattern pattern;
    };

    QWidget* makeSourceColumn();
    QWidget* makeMapPage();
    QLayout* makeToolbar();
    QLayout* makeControls();

    void openFile();
    void openAntennaFile();
    void antennaFileOpened(const AntennaFileResult& result);
    void complain(const QString& title, const QString& text);
    // `turning` the terrain on show says nothing unless it fails.
    void fetchMap(bool turning);
    void setMapStatus(const QString& text, bool warning);
    void showSource(TerrainAnalysisModel::Source source);
    void setMetric(bool metric);
    void showUnits();
    void pushStation();
    // The settings of this type of antenna, where Height 2 to 4 would be if it
    // cannot be stacked.
    void showAntennaSettings();
    [[nodiscard]] TerrainAntenna antenna() const;
    [[nodiscard]] TerrainAntennaOptions antennaOptions() const;
    [[nodiscard]] QString antennaText() const;  // with its settings
    [[nodiscard]] QString antennaNote() const;  // what to know about its curve
    [[nodiscard]] QString problemText() const;  // why there is no curve
    // Wires take the full wave; the operator's own choice waits here.
    std::optional<int> m_methodBefore;
    // Whether this antenna type uses that height, and has one there.
    [[nodiscard]] bool takesHeight(std::size_t index) const;
    [[nodiscard]] bool isUp(std::size_t index) const;
    void showTerrain();
    void showPatterns();
    void showReadout();
    void syncRadioPosition();

    double perFoot() const;
    QString heightUnit() const;
    QString heightText(double shown) const;  // in the units shown
    [[nodiscard]] double lowestFirst() const;
    void setHeight(std::size_t index, double feet);
    void setLength(double feet);
    void makeFeetKnob(Height& height, const QString& label, const QString& id, const QString& name,
                      double mostFeet, const QString& atZero, std::function<void(double)> set);
    QString curveName() const;

    TerrainAnalysisModel* m_model;
    bool m_metric{false};
    bool m_loading{true};  // while controls are being set, not operated
    bool m_waiting{false};  // for a result that takes long enough to say so
    QTimer m_wait;
    QTimer m_turn;
    QString m_terrainName;
    QString m_fileName;
    QString m_fetchedPosition;  // as typed
    QList<Kept> m_kept;

    QButtonGroup* m_sources{nullptr};
    QStackedWidget* m_pages{nullptr};
    QLineEdit* m_position{nullptr};
    QPushButton* m_useRadio{nullptr};
    QSpinBox* m_bearing{nullptr};
    QCheckBox* m_downloads{nullptr};
    QPushButton* m_fetch{nullptr};
    QLabel* m_mapStatus{nullptr};
    QLabel* m_attribution{nullptr};
    QLabel* m_credit{nullptr};

    QList<Band> m_bands;
    LightKnob* m_frequency{nullptr};
    LightCombo* m_antenna{nullptr};
    std::array<Height, kTerrainMaxElements> m_heights;
    // A file's antenna has a Height 1 of its own, as the file may already have
    // it at the right height. The one that is not in use waits here.
    bool m_isFilesHeight{false};
    double m_otherHeightFt{0.0};
    LightCombo* m_cutFor{nullptr};
    QWidget* m_cutForCell{nullptr};
    LightKnob* m_turned{nullptr};
    Height m_length;  // of a vertical; 0 is a quarter wave
    LightKnob* m_radials{nullptr};
    LightKnob* m_ownGain{nullptr};
    QPushButton* m_antennaFile{nullptr};
    QWidget* m_antennaFileCell{nullptr};
    QLabel* m_antennaFileCaption{nullptr};
    LightCombo* m_soil{nullptr};
    LightKnob* m_conductivity{nullptr};
    LightKnob* m_permittivity{nullptr};
    LightCombo* m_method{nullptr};

    TerrainSceneView* m_scene{nullptr};
    TerrainMast* m_mast{nullptr};
    TerrainGainView* m_gain{nullptr};
    QLabel* m_readout{nullptr};
    QPushButton* m_keep{nullptr};
    QPushButton* m_clearKept{nullptr};
};

} // namespace AetherSDR
