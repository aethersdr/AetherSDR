#pragma once

#include <QWidget>

class QLabel;
class QSlider;

namespace AetherSDR {

class AudioEngine;

// AetherTX page for Readability (AudioEngine::clientClarityTx), the last voice
// stage ahead of Final Output: one slider from Natural to Pile-up, what that
// position is for, and a status line that names whatever keeps the stage from
// working as intended. Its tab checkbox switches it on. It reads and writes
// the stage through AudioEngine and never changes a radio setting.
class StripReadabilityPanel : public QWidget {
    Q_OBJECT

public:
    explicit StripReadabilityPanel(AudioEngine* engine, QWidget* parent = nullptr);

    void syncControlsFromEngine();

    // The radio's transmit filter in audio Hz; unknown while high <= low.
    void setTxFilterCutoffs(int lowHz, int highHz);
    // Voice stages that are on in the radio itself, after this one ("PROC",
    // "EQ, LVLR"; empty for none), and the applet that switches them.
    void setRadioVoiceStages(const QString& stages, const QString& applet);

    // Why the stage cannot run at all, empty when it can.
    [[nodiscard]] QString unavailableReason() const;

private:
    [[nodiscard]] static QString guidanceFor(int percent);
    void refreshGuidance();
    void refreshStatus();

    AudioEngine* m_audio{nullptr};
    QSlider* m_amount{nullptr};
    QLabel* m_amountValue{nullptr};
    QLabel* m_guidance{nullptr};
    QLabel* m_status{nullptr};
    QLabel* m_warning{nullptr};
    int m_filterLowHz{0};
    int m_filterHighHz{0};
    QString m_radioStages;
    QString m_radioStagesApplet;
};

}  // namespace AetherSDR
