// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#include "Ft8AlertPlayer.h"

#include "models/Ft8Alerts.h"

#include <QAudio>
#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSink>
#include <QBuffer>
#include <QMediaDevices>

namespace AetherSDR {

Ft8AlertPlayer::Ft8AlertPlayer(QObject* parent) : QObject(parent) {}

Ft8AlertPlayer::~Ft8AlertPlayer()
{
    stop();
}

void Ft8AlertPlayer::stop()
{
    if (m_sink) {
        m_sink->disconnect(this);
        m_sink->stop();
        delete m_sink;
        m_sink = nullptr;
    }
    delete m_buffer;
    m_buffer = nullptr;
}

void Ft8AlertPlayer::setTransmitting(bool on)
{
    m_transmitting = on;
    if (on) stop();
}

bool Ft8AlertPlayer::play(const QString& key, QString* error)
{
    if (m_transmitting) {
        if (error) *error = tr("No tone while the radio transmits");
        return false;
    }
    const QByteArray pcm = Ft8AlertTones::pcm(key);
    if (pcm.isEmpty()) {
        if (error) *error = tr("No alert tone for \"%1\"").arg(key);
        return false;
    }
    const QAudioDevice device = QMediaDevices::defaultAudioOutput();
    QAudioFormat format;
    format.setSampleRate(Ft8AlertTones::kSampleRate);
    format.setChannelCount(1);
    format.setSampleFormat(QAudioFormat::Int16);
    if (device.isNull() || !device.isFormatSupported(format)) {
        if (error) *error = tr("No audio output can play the alert tone");
        return false;
    }
    stop();
    m_data = pcm;
    m_buffer = new QBuffer(&m_data, this);
    m_buffer->open(QIODevice::ReadOnly);
    m_sink = new QAudioSink(device, format, this);
    // The buffer runs dry: the sink goes idle, and has nothing more to do.
    connect(m_sink, &QAudioSink::stateChanged, this, [this](QAudio::State state) {
        if (state == QAudio::IdleState && m_sink) m_sink->stop();
    });
    m_sink->start(m_buffer);
    if (m_sink->state() == QAudio::StoppedState && m_sink->error() != QAudio::NoError) {
        stop();
        if (error) *error = tr("The audio output could not be started");
        return false;
    }
    return true;
}

} // namespace AetherSDR
