#pragma once

#include <QWidget>

#include <array>

class QButtonGroup;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QStackedWidget;
class QTimer;

namespace AetherSDR {

class AudioEngine;
class ClientCompKnob;
class LightKnob;
class MultibandView;

// AetherTX page for the Multiband stage: Amount and Output, the three
// crossovers, the picture of the four bands at work, and the threshold, ratio,
// attack, release, makeup, bypass and solo of the band that is selected. Every
// solo ends when the page is hidden; ClientMultiband keeps them off the air.
// Its tab checkbox switches the stage on.
class StripMultibandPanel : public QWidget {
    Q_OBJECT

public:
    explicit StripMultibandPanel(AudioEngine* engine, QWidget* parent = nullptr);

    // What the stage does, in one line, for its row.
    [[nodiscard]] static QString purpose();
    static ClientCompKnob* makeAmountKnob(int size);
    static ClientCompKnob* makeOutputKnob(int size);

    void showForTx();
    void syncControlsFromEngine();

protected:
    void showEvent(QShowEvent* ev) override;
    void hideEvent(QHideEvent* ev) override;

private:
    static constexpr int kBands = 4;

    struct BandControls {
        QDoubleSpinBox* threshold{nullptr};
        QDoubleSpinBox* ratio{nullptr};
        QDoubleSpinBox* attack{nullptr};
        QDoubleSpinBox* release{nullptr};
        QDoubleSpinBox* makeup{nullptr};
        QPushButton* bypass{nullptr};
        QPushButton* solo{nullptr};
        QLabel* reduction{nullptr};
    };

    void editBand(int band);
    void editCrossover(int index);
    void selectBand(int band);
    void refreshPicture();

    AudioEngine* m_audio{nullptr};
    LightKnob* m_amount{nullptr};
    LightKnob* m_output{nullptr};
    MultibandView* m_view{nullptr};
    std::array<QDoubleSpinBox*, kBands - 1> m_crossovers{};
    std::array<BandControls, kBands> m_bands{};
    QButtonGroup* m_choice{nullptr};
    QStackedWidget* m_details{nullptr};
    QStackedWidget* m_switches{nullptr};
    QTimer* m_stateTimer{nullptr};
};

}  // namespace AetherSDR
