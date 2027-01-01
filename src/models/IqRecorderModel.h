#pragma once

#include "core/iq/IqRecorder.h"

#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QString>
#include <QThread>

namespace AetherSDR {

class PanadapterModel;
class RadioModel;
class SliceModel;

// The IQ recorder as the GUI sees it (#7707): which DAX IQ channels can be
// recorded, start and stop, and how the recording is doing. It uses a channel
// that is already on and never creates, binds or releases one. The files are
// written on a thread of their own, started by the first recording.
class IqRecorderModel : public QObject {
    Q_OBJECT

public:
    struct Channel {
        int number = 0;
        int sampleRate = 0;
    };

    explicit IqRecorderModel(RadioModel& radio, QObject* parent = nullptr);
    ~IqRecorderModel() override;

    // Channels that are on and fed by a pan, lowest number first.
    QList<Channel> channels() const;
    // Why channels() is empty, for the operator; empty when it is not.
    QString unavailableReason() const;

    const IqRecorderStatus& status() const { return m_status; }
    bool busy() const { return m_status.state != IqRecorderStatus::State::Idle; }

    void start(int channel);
    void stop();

    QString folder() const;
    void setFolder(const QString& folder);

signals:
    void channelsChanged();
    void statusChanged();
    // The recording ended by itself.
    void statusMessage(const QString& text);

private:
    PanadapterModel* panOf(int channel) const;
    SliceModel* sliceOn(quint32 panId) const;
    void bindLevel();
    void checkStream(int channel);
    void acceptStatus(const IqRecorderStatus& status);
    void unbind();

    RadioModel& m_radio;
    IqRecorderStatus m_status;
    QThread m_thread;
    IqRecorder* m_recorder{nullptr};    // lives on m_thread
    QList<QMetaObject::Connection> m_connections;
    quint32 m_streamId = 0;
    quint32 m_panId = 0;
};

} // namespace AetherSDR
