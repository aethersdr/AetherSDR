#pragma once

#include <QWidget>

#include <array>

class QButtonGroup;
class QLabel;
class QPushButton;
class QStackedWidget;
class QTimer;

namespace AetherSDR {

class AudioEngine;
class ClientCompKnob;
class CrossoverStrip;
class LightCompMeter;
class LightKnob;
class MultibandView;

// AetherTX page for the Multiband stage, laid out as the Compressor's: the
// picture of the four bands at work with their crossovers under it, the output
// meter with the output gain's handle, and one row of six knobs. Amount is for
// all bands, the other five for the band that is chosen, as are bypass and
// solo. Every solo ends when the page is hidden; ClientMultiband keeps them
// off the air. Its tab checkbox switches the stage on.
class StripMultibandPanel : public QWidget {
    Q_OBJECT

public:
    explicit StripMultibandPanel(AudioEngine* engine, QWidget* parent = nullptr);
    ~StripMultibandPanel() override;

    // What the stage does, in one line, for its row.
    [[nodiscard]] static QString purpose();
    static ClientCompKnob* makeAmountKnob(int size);
    static ClientCompKnob* makeOutputKnob(int size);

    void showForTx();
    void syncControlsFromEngine();

protected:
    void showEvent(QShowEvent* ev) override;
    void hideEvent(QHideEvent* ev) override;
    void paintEvent(QPaintEvent* ev) override;

private:
    static constexpr int kBands = 4;
    static constexpr int kBandKnobs = 5;

    // The five knobs of one band; those of the chosen one are shown.
    struct BandControls {
        std::array<LightKnob*, kBandKnobs> knobs{};
        QPushButton* bypass{nullptr};
        QPushButton* solo{nullptr};
        QLabel* reduction{nullptr};
    };

    void editBand(int band, int knob, float value);
    void editCrossover(int index);
    void selectBand(int band);
    void refreshPicture();
    void tickMeter();

    AudioEngine* m_audio{nullptr};
    LightKnob* m_amount{nullptr};
    LightCompMeter* m_output{nullptr};
    MultibandView* m_view{nullptr};
    CrossoverStrip* m_crossovers{nullptr};
    std::array<BandControls, kBands> m_bands{};
    QButtonGroup* m_choice{nullptr};
    QStackedWidget* m_switches{nullptr};
    QTimer* m_stateTimer{nullptr};
    QTimer* m_meterTimer{nullptr};
};

}  // namespace AetherSDR
