#include "ClientMultibandApplet.h"

#include "ClientCompKnob.h"
#include "StripMultibandPanel.h"
#include "core/AudioEngine.h"
#include "core/ClientMultiband.h"

#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QSignalBlocker>

namespace AetherSDR {

ClientMultibandApplet::ClientMultibandApplet(QWidget* parent)
    : QWidget(parent)
{
    setAccessibleName(tr("Multiband compressor"));
    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(6, 4, 6, 4);
    row->setSpacing(8);
    m_amount = StripMultibandPanel::makeAmountKnob(56);
    m_output = StripMultibandPanel::makeOutputKnob(56);
    row->addStretch();
    row->addWidget(m_amount);
    row->addWidget(m_output);
    row->addStretch();
    const auto wire = [this](ClientCompKnob* knob, void (ClientMultiband::*setter)(float)) {
        connect(knob, &ClientCompKnob::valueChanged, this, [this, setter](float v) {
            if (auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr) {
                (mb->*setter)(v);
                m_audio->saveClientMultibandSettings();
            }
        });
    };
    wire(m_amount, &ClientMultiband::setAmountPercent);
    wire(m_output, &ClientMultiband::setOutputDb);
}

void ClientMultibandApplet::setAudioEngine(AudioEngine* engine)
{
    m_audio = engine;
    if (!m_audio) {
        return;
    }
    syncFromEngine();
    connect(m_audio, &AudioEngine::clientMultibandStateChanged, this,
            &ClientMultibandApplet::syncFromEngine);
}

void ClientMultibandApplet::syncFromEngine()
{
    auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr;
    auto* effect = qobject_cast<QGraphicsOpacityEffect*>(graphicsEffect());
    if (!effect) {
        effect = new QGraphicsOpacityEffect(this);
        setGraphicsEffect(effect);
    }
    effect->setOpacity(!mb || mb->isEnabled() ? 1.0 : 0.55);
    if (!mb) {
        return;
    }
    const QSignalBlocker b1(m_amount);
    const QSignalBlocker b2(m_output);
    m_amount->setValue(mb->amountPercent());
    m_output->setValue(mb->outputDb());
}

}  // namespace AetherSDR
