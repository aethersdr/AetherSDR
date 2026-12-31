#pragma once

#include <QWidget>

class QLabel;
class QButtonGroup;
class QPushButton;

namespace AetherSDR {

class AudioEngine;
class AetherVoiceDial;

// AetherTX page for AetherVoice (AudioEngine::clientClarityTx), the last voice
// stage ahead of Final Output: the dial from Natural to Pile-up, what its
// position is for, a switch for how far down it sends, and a status line that names whatever keeps the stage from
// working as intended. Its tab checkbox switches it on. It reads and writes
// the stage through AudioEngine; the radio's speech processor is switched off
// only by its button, through radioProcessorOffRequested().
class StripAetherVoicePanel : public QWidget {
    Q_OBJECT

public:
    explicit StripAetherVoicePanel(AudioEngine* engine, QWidget* parent = nullptr);

    void syncControlsFromEngine();

    // Voice stages that are on in the radio itself, after this one ("PROC",
    // "EQ, LVLR"; empty for none), and the applet that switches them.
    // `processor` names the one of them that is the radio's speech processor
    // and can be switched off from here; empty for none.
    void setRadioVoiceStages(const QString& stages, const QString& applet,
                             const QString& processor = {});

    // Why the stage cannot run at all, empty when it can.
    [[nodiscard]] QString unavailableReason() const;
    // For the stage's row: on or off and the amount.
    // What the stage does, in one line: the name alone does not say it.
    [[nodiscard]] static QString purpose();
    [[nodiscard]] QString rowHint() const;
    // Switched on and left out of the audio; the reason is on the page.
    [[nodiscard]] QString standingByReason() const;

signals:
    // The operator pressed "Turn PROC off".
    void radioProcessorOffRequested();

private:
    [[nodiscard]] static QString guidanceFor(int percent);
    void refreshGuidance();
    void refreshStatus();

    AudioEngine* m_audio{nullptr};
    AetherVoiceDial* m_amount{nullptr};
    QButtonGroup* m_mode{nullptr};
    QLabel* m_guidance{nullptr};
    QLabel* m_status{nullptr};
    QLabel* m_warning{nullptr};
    QPushButton* m_processorOff{nullptr};
    QString m_radioStages;
    QString m_radioStagesApplet;
    QString m_radioProcessor;
};

}  // namespace AetherSDR
