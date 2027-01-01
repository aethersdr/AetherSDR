#include "models/IqRecorderModel.h"

#include "core/AppActivity.h"
#include "core/IqRecordingSettings.h"
#include "core/ShutdownTrace.h"
#include "models/MeterModel.h"
#include "models/PanadapterModel.h"
#include "models/RadioModel.h"   // DaxIqModel comes with it; no direct vendor include
#include "models/SliceModel.h"

#include <QDateTime>
#include <QDir>
#include <QPointer>

#include <cmath>
#include <utility>

namespace AetherSDR {

namespace {
quint32 idOf(const QString& hex)
{
    return hex.toUInt(nullptr, 16);
}
} // namespace

IqRecorderModel::IqRecorderModel(RadioModel& radio, QObject* parent)
    : QObject(parent)
    , m_radio(radio)
{
    connect(&m_radio.daxIqModel(), &DaxIqModel::streamChanged, this, [this](int channel) {
        checkStream(channel);
        emit channelsChanged();
    });
    connect(&m_radio, &RadioModel::panadapterAdded, this, &IqRecorderModel::channelsChanged);
    connect(&m_radio, &RadioModel::panadapterRemoved, this, &IqRecorderModel::channelsChanged);
    connect(&m_radio, &RadioModel::connectionStateChanged, this, &IqRecorderModel::channelsChanged);
}

IqRecorderModel::~IqRecorderModel()
{
    unbind();
    if (!m_recorder) { return; }
    // The recorder is deleted on its thread, which closes a running recording.
    ShutdownTrace trace("iq_recorder.thread.join");
    m_thread.quit();
    m_thread.wait();
}

PanadapterModel* IqRecorderModel::panOf(int channel) const
{
    const DaxIqModel::IqStream& stream = m_radio.daxIqModel().stream(channel);
    const quint32 id = stream.exists ? idOf(stream.panId) : 0;
    if (id == 0) { return nullptr; }
    for (PanadapterModel* pan : m_radio.panadapters()) {
        if (pan && idOf(pan->panId()) == id) { return pan; }
    }
    return nullptr;
}

// The active slice on the pan, or any other one there.
SliceModel* IqRecorderModel::sliceOn(quint32 panId) const
{
    SliceModel* found = nullptr;
    for (SliceModel* slice : m_radio.slices()) {
        if (slice && idOf(slice->panId()) == panId && (!found || slice->isActive())) { found = slice; }
    }
    return found;
}

QList<IqRecorderModel::Channel> IqRecorderModel::channels() const
{
    QList<Channel> channels;
    for (int number = 1; number <= DaxIqModel::NUM_CHANNELS; ++number) {
        if (panOf(number)) { channels.append({number, m_radio.daxIqModel().stream(number).sampleRate}); }
    }
    return channels;
}

QString IqRecorderModel::unavailableReason() const
{
    if (!m_radio.isConnected()) { return tr("No radio is connected."); }
    int withoutPan = 0;
    for (int number = DaxIqModel::NUM_CHANNELS; number >= 1; --number) {
        if (panOf(number)) { return {}; }
        if (m_radio.daxIqModel().stream(number).exists) { withoutPan = number; }
    }
    return withoutPan > 0
        ? tr("DAX IQ channel %1 has no pan. Set it as IQ Ch in a pan's DAX panel.").arg(withoutPan)
        : tr("No DAX IQ channel is on. Turn one on in the DAX IQ applet.");
}

void IqRecorderModel::start(int channel)
{
    PanadapterModel* const pan = panOf(channel);
    DaxReceive* const source = m_radio.daxReceive();
    if (busy() || !pan || !source) { return; }
    if (!m_recorder) {
        m_recorder = new IqRecorder;
        m_recorder->moveToThread(&m_thread);
        m_thread.setObjectName(QStringLiteral("IqRecorder"));
        connect(&m_thread, &QThread::finished, m_recorder, &QObject::deleteLater);
        connect(m_recorder, &IqRecorder::statusChanged, this, &IqRecorderModel::acceptStatus);
        startStreamThread(&m_thread);
    }
    m_streamId = m_radio.daxIqModel().stream(channel).streamId;
    m_panId = idOf(pan->panId());

    const double centerHz = pan->centerMhz() * 1e6;
    const QString name = QStringLiteral("aethersdr-iq-%1-%2Z").arg(std::llround(centerHz))
        .arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd'T'HHmmss")));
    IqRecorder* const recorder = m_recorder;
    QMetaObject::invokeMethod(recorder, [recorder, path = QDir(folder()).filePath(name), channel, centerHz,
                                         hardware = m_radio.model(), keyed = m_radio.isRadioTransmitting()] {
        recorder->setTransmitting(keyed);
        recorder->start(path, channel, centerHz, hardware);
    });
    m_connections << connect(pan, &PanadapterModel::infoChanged, recorder,
        [recorder](double centerMhz) { recorder->setCenter(centerMhz * 1e6); });
    m_connections << connect(&m_radio, &RadioModel::radioTransmittingChanged, recorder, &IqRecorder::setTransmitting);
    // RF gain moves the S-meter against the samples, dB for dB.
    m_connections << connect(pan, &PanadapterModel::rfGainChanged, recorder, &IqRecorder::dropLevelReference);
    m_connections << source->subscribeIq(recorder, [recorder](const DaxIqFrame& frame) { recorder->receive(frame); });

    bindLevel();

    // Shown at once, so a second click cannot start a second recording.
    m_status = {};
    m_status.state = IqRecorderStatus::State::Waiting;
    m_status.channel = channel;
    emit statusChanged();
}

// The samples alone do not say what dBm they were. One slice's S-meter with the
// passband it measures does; it stays the same slice for the whole recording.
void IqRecorderModel::bindLevel()
{
    const QPointer<SliceModel> slice(sliceOn(m_panId));
    if (!slice) { return; }
    m_connections << connect(&m_radio.meterModel(), &MeterModel::sLevelChanged, this, [this, slice](int id, float dbm) {
        if (!slice || slice->sliceId() != id || idOf(slice->panId()) != m_panId) { return; }
        const double receiveHz = slice->frequency() * 1e6 + (slice->ritOn() ? slice->ritFreq() : 0);
        QMetaObject::invokeMethod(m_recorder, [recorder = m_recorder, dbm, low = receiveHz + slice->filterLow(),
                                               high = receiveHz + slice->filterHigh()] {
            recorder->addLevelReading(dbm, low, high);
        });
    });
}

void IqRecorderModel::stop()
{
    if (busy()) { QMetaObject::invokeMethod(m_recorder, &IqRecorder::stop); }
}

void IqRecorderModel::checkStream(int channel)
{
    if (!busy() || channel != m_status.channel) { return; }
    const DaxIqModel::IqStream& stream = m_radio.daxIqModel().stream(channel);
    QString reason;
    if (!stream.exists) {
        reason = m_radio.isConnected() ? tr("DAX IQ channel %1 was turned off.").arg(channel)
                                       : tr("The radio was disconnected.");
    } else if (idOf(stream.panId) != m_panId) {
        reason = idOf(stream.panId) != 0 ? tr("DAX IQ channel %1 moved to another pan.").arg(channel)
                                         : tr("DAX IQ channel %1 was taken off its pan.").arg(channel);
    } else if (stream.streamId != m_streamId) {
        reason = tr("DAX IQ channel %1 was restarted.").arg(channel);
    } else if (m_status.sampleRate != 0 && stream.sampleRate != m_status.sampleRate) {
        reason = IqRecorder::rateChangedText(m_status.sampleRate, stream.sampleRate);
    } else {
        return;
    }
    QMetaObject::invokeMethod(m_recorder, [recorder = m_recorder, reason] { recorder->endStream(reason); });
}

void IqRecorderModel::acceptStatus(const IqRecorderStatus& status)
{
    m_status = status;
    if (!busy()) { unbind(); }
    emit statusChanged();
    if (!busy() && !m_status.endReason.isEmpty()) {
        emit statusMessage(tr("IQ recording ended: %1").arg(m_status.endReason));
    }
}

void IqRecorderModel::unbind()
{
    for (const QMetaObject::Connection& connection : std::as_const(m_connections)) { disconnect(connection); }
    m_connections.clear();
}

QString IqRecorderModel::folder() const
{
    return IqRecordingSettings::folder();
}

void IqRecorderModel::setFolder(const QString& folder)
{
    IqRecordingSettings::setFolder(folder);
}

} // namespace AetherSDR
