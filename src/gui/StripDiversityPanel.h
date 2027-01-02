#pragma once

#include <QPointer>
#include <QWidget>

#include <utility>

class QLabel;
class QPushButton;
class QTimer;

namespace AetherSDR {

class DiversityLevelsView;
class DiversityModel;
class DiversityView;
class LightKnob;

// AetherRX's Diversity page: DIV, ESC and Auto ESC. Without ESC, how strong both
// antennas are; with it, what they can do together and ESC's two controls. It only shows and sets: DiversityModel runs with the
// page closed.
class StripDiversityPanel final : public QWidget {
    Q_OBJECT

public:
    explicit StripDiversityPanel(QWidget* parent = nullptr);

    void setModel(DiversityModel* model);
    void refresh();

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    void showSamples();
    void showLevels();
    // Title and detail while both antennas are heard for themselves.
    [[nodiscard]] std::pair<QString, QString> levelWords() const;
    void setEsc(bool phase, float value);

    QPointer<DiversityModel> m_model;
    QPushButton* m_div{nullptr};
    QPushButton* m_esc{nullptr};
    QPushButton* m_auto{nullptr};
    QPushButton* m_compare{nullptr};
    QPushButton* m_show{nullptr};
    QPushButton* m_level{nullptr};
    DiversityLevelsView* m_levels{nullptr};
    DiversityView* m_view{nullptr};
    LightKnob* m_phase{nullptr};
    LightKnob* m_gain{nullptr};
    QLabel* m_title{nullptr};
    QLabel* m_detail{nullptr};
    QTimer* m_tick{nullptr};
};

}  // namespace AetherSDR
