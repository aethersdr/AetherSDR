#pragma once

#include <QWidget>

class QLabel;

namespace AetherSDR {

class AudioEngine;
class ReadabilityDial;

// AetherTX page for Readability (AudioEngine::clientClarityTx), the last voice
// stage ahead of Final Output: the dial from Natural to Pile-up, what its
// position is for, and a status line that names whatever keeps the stage from
// working as intended. Its tab checkbox switches it on. It reads and writes
// the stage through AudioEngine and never changes a radio setting.
class StripReadabilityPanel : public QWidget {
    Q_OBJECT

public:
    explicit StripReadabilityPanel(AudioEngine* engine, QWidget* parent = nullptr);

    void syncControlsFromEngine();

    // Voice stages that are on in the radio itself, after this one ("PROC",
    // "EQ, LVLR"; empty for none), and the applet that switches them.
    void setRadioVoiceStages(const QString& stages, const QString& applet);

    // Why the stage cannot run at all, empty when it can.
    [[nodiscard]] QString unavailableReason() const;
    // For the stage's row: on or off and the amount.
    [[nodiscard]] QString tileText() const;

private:
    [[nodiscard]] static QString guidanceFor(int percent);
    void refreshGuidance();
    void refreshStatus();

    AudioEngine* m_audio{nullptr};
    ReadabilityDial* m_amount{nullptr};
    QLabel* m_guidance{nullptr};
    QLabel* m_status{nullptr};
    QLabel* m_warning{nullptr};
    QString m_radioStages;
    QString m_radioStagesApplet;
};

}  // namespace AetherSDR
