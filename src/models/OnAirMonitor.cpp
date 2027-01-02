#include "models/OnAirMonitor.h"

#include "core/ClientPuduMonitor.h"
#include "models/TxLinearityModel.h"

#include <utility>

namespace AetherSDR {

OnAirMonitor::OnAirMonitor(ClientPuduMonitor& monitor, TxLinearityModel& model, QObject* parent)
    : QObject(parent), m_monitor(monitor), m_model(model)
{
    m_monitor.setOnAirSource([this](std::span<const std::int16_t> chain) {
        return m_state == State::Recording ? m_model.finishTake(chain) : txlin::OnAirTake{};
    });
    connect(&m_monitor, &ClientPuduMonitor::recordingStarted, this, &OnAirMonitor::changed);
    connect(&m_monitor, &ClientPuduMonitor::recordingStopped, this, &OnAirMonitor::onRecordingStopped);
    connect(&m_monitor, &ClientPuduMonitor::playbackStarted, this, &OnAirMonitor::changed);
    connect(&m_monitor, &ClientPuduMonitor::playbackStopped, this, &OnAirMonitor::changed);
    connect(&m_model, &TxLinearityModel::voiceKeyedChanged, this, &OnAirMonitor::onVoiceKeyed);
    connect(&m_model, &TxLinearityModel::feedbackChanged, this, &OnAirMonitor::onFeedback);
    m_end.setSingleShot(true);
    connect(&m_end, &QTimer::timeout, &m_monitor, &ClientPuduMonitor::stopRecording);
}

OnAirMonitor::~OnAirMonitor()
{
    m_monitor.setOnAirSource({});
    if (m_state != State::Idle) {
        m_model.holdForTake(false);
    }
}

bool OnAirMonitor::available() const
{
    return radioHearsItself() || m_monitor.hasOnAir();
}

bool OnAirMonitor::radioHearsItself() const
{
    return m_model.feedback().state != TxLinearityModel::FeedbackState::Unsupported;
}

void OnAirMonitor::setState(State state)
{
    m_state = state;
    emit changed();
}

void OnAirMonitor::setOnAir(bool on)
{
    if (on == m_onAir) {
        return;
    }
    m_onAir = on;
    m_notice.clear();
    m_monitor.setPlayOnAir(onAir());
    if (!on) {
        cancelWaiting();
    }
    emit changed();
}

void OnAirMonitor::toggleRecord()
{
    if (m_sending) {
        return;
    }
    if (m_monitor.isRecording()) {
        m_monitor.stopRecording();
        return;
    }
    if (m_state != State::Idle) {
        cancelWaiting();
        return;
    }
    m_monitor.stopPlayback();
    if (std::exchange(m_playWhenUnkeyed, false)) {
        m_monitor.skipPlayback();
    }
    m_notice.clear();
    if (m_onAir && radioHearsItself()) {
        arm();
    } else {
        m_monitor.startRecording();
        m_monitor.setPlayOnAir(onAir());   // the take of a radio that is gone went with it
    }
}

void OnAirMonitor::setSending(bool sending)
{
    m_sending = sending;
    if (sending) {
        cancelWaiting();   // it would take the recording for the operator's voice
        m_playWhenUnkeyed = false;
    }
}

void OnAirMonitor::togglePlay()
{
    if (m_sending) {
        return;
    }
    if (m_monitor.isPlaying()) {
        m_monitor.stopPlayback();
    } else if (!m_monitor.isRecording()) {
        cancelWaiting();
        m_monitor.startPlayback();
    }
}

void OnAirMonitor::arm()
{
    m_state = State::Preparing;   // before the feedback's own reports
    m_model.holdForTake(true);
    if (m_state == State::Preparing) {
        onFeedback();
    }
}

void OnAirMonitor::onFeedback()
{
    if (m_state != State::Preparing && m_state != State::Waiting) {
        m_monitor.setPlayOnAir(onAir());
        emit changed();   // available() may be another
        return;
    }
    const QString problem = m_model.takeProblem();
    if (!problem.isEmpty()) {
        cancelWaiting();
        m_notice = problem;
        emit changed();
        return;
    }
    const bool ready = m_model.feedback().state == TxLinearityModel::FeedbackState::Connected;
    m_input = m_model.feedbackInput();
    setState(ready ? State::Waiting : State::Preparing);
    if (m_model.voiceKeyed()) {
        begin();
    }
}

void OnAirMonitor::cancelWaiting()
{
    if (m_state != State::Preparing && m_state != State::Waiting) {
        return;
    }
    m_state = State::Idle;
    m_model.holdForTake(false);
    emit changed();
}

void OnAirMonitor::onVoiceKeyed(bool keyed)
{
    // An open microphone would put a playback on the air.
    m_monitor.setPlaybackBlocked(keyed);
    if (keyed) {
        if (m_state == State::Preparing || m_state == State::Waiting) {
            begin();
        }
        return;
    }
    if (m_state == State::Recording) {
        m_model.endTake();
        m_end.start(kTailMs);
    } else if (m_playWhenUnkeyed) {
        m_playWhenUnkeyed = false;
        m_monitor.startPlayback();
    }
}

void OnAirMonitor::begin()
{
    const QString problem = m_model.takeProblem();   // the mode or the panadapter may have changed
    if (!problem.isEmpty()) {
        cancelWaiting();
        m_notice = problem;
        emit changed();
        return;
    }
    m_state = State::Recording;
    m_model.beginTake();
    m_monitor.startRecording();
    // The monitor stops when its buffer is full, but only if AetherTX feeds it.
    m_end.start((txlin::OnAirRecorder::kMaxSeconds + 1) * 1000);
}

void OnAirMonitor::onRecordingStopped()
{
    if (m_state == State::Recording) {
        m_end.stop();
        m_state = State::Idle;
        m_model.holdForTake(false);
        if (!m_monitor.hasOnAir()) {
            m_notice = tr("Nothing arrived on the sampler input");
        } else if (m_monitor.onAir().overloaded) {
            m_notice = tr("The sampler was too strong, so the recording is distorted");
        }
    }
    emit changed();
    if (m_model.voiceKeyed()) {
        m_playWhenUnkeyed = true;
    } else {
        m_monitor.startPlayback();
    }
}

} // namespace AetherSDR
