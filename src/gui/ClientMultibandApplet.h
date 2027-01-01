#pragma once

#include <QWidget>

namespace AetherSDR {

class AudioEngine;
class ClientCompKnob;

// Docked tile for the Multiband stage: Amount and Output. Bypass lives on the
// CHAIN widget; the AetherTX window has the bands.
class ClientMultibandApplet : public QWidget {
    Q_OBJECT

public:
    explicit ClientMultibandApplet(QWidget* parent = nullptr);
    void setAudioEngine(AudioEngine* engine);
    void syncFromEngine();

private:
    AudioEngine* m_audio{nullptr};
    ClientCompKnob* m_amount{nullptr};
    ClientCompKnob* m_output{nullptr};
};

}  // namespace AetherSDR
