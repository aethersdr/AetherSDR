#pragma once

#include <QWidget>

#include <array>

class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QTimer;

namespace AetherSDR {

class AudioEngine;
class ClientCompKnob;

// AetherTX page for the Multiband stage: Amount and Output, the three
// crossovers, and for each of the four bands its threshold, ratio, attack,
// release, makeup, bypass, solo and live compression. Every solo ends when the
// page is hidden; ClientMultiband keeps them off the air. Its tab checkbox
// switches the stage on.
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
        QLabel* title{nullptr};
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
    void refreshSoloNote();
    void pollLive();

    AudioEngine* m_audio{nullptr};
    ClientCompKnob* m_amount{nullptr};
    ClientCompKnob* m_output{nullptr};
    std::array<QDoubleSpinBox*, kBands - 1> m_crossovers{};
    std::array<BandControls, kBands> m_bands{};
    QLabel* m_soloNote{nullptr};
    QTimer* m_poll{nullptr};
};

}  // namespace AetherSDR
