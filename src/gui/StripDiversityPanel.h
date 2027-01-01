#pragma once

#include <QPointer>
#include <QWidget>

class QLabel;
class QPushButton;
class QTimer;

namespace AetherSDR {

class DiversityModel;
class DiversityView;
class LightKnob;

// AetherRX's Diversity page: DIV, Auto ESC, what both antennas can do together
// and ESC's two controls. It only shows and sets: DiversityModel runs with the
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
    void setEsc(bool phase, float value);

    QPointer<DiversityModel> m_model;
    QPushButton* m_div{nullptr};
    QPushButton* m_auto{nullptr};
    QPushButton* m_compare{nullptr};
    QPushButton* m_show{nullptr};
    DiversityView* m_view{nullptr};
    LightKnob* m_phase{nullptr};
    LightKnob* m_gain{nullptr};
    QLabel* m_title{nullptr};
    QLabel* m_detail{nullptr};
    QTimer* m_tick{nullptr};
};

}  // namespace AetherSDR
