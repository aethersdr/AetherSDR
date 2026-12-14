#pragma once

#include "core/MicInputLevel.h"
#include "core/OsInputVolume.h"
#include "core/QuietMicDetector.h"
#include "core/backends/TxAudioSource.h"

#include <QObject>
#include <QPointer>

#include <functional>
#include <memory>
#include <optional>

class QWidget;

namespace AetherSDR {

class CanonMessageBox;

// Tells the operator that the keyed microphone is very quiet, and offers to
// raise the operating system's input level. It never changes that level by
// itself: the only write is in the confirm dialog's accept button.
class MicInputLevelController : public QObject {
    Q_OBJECT

public:
    // The capture device in use, as an id and a name to show. session changes
    // with every capture stream the engine opens.
    struct Device {
        QByteArray id;
        QString    name;
        quint64    session{0};
    };

    MicInputLevelController(std::unique_ptr<OsInputVolume> volume,
                            std::function<Device()> device, QObject* parent = nullptr);

    // device: the capture device that produced the block.
    void addCaptureBlock(float peakDbfs, int durationMs, TxAudioSource source,
                         bool micVoiceKeyed, const Device& device);
    // Drops a measurement, notice or open dialog that names another device.
    void captureDeviceChanged();
    void transmitEnded() { m_detector.transmitEnded(); }

    bool supported() const { return m_volume->supported(); }
    QString currentLevelText() const { return levelText(m_volume->read(m_device().id)); }
    std::optional<InputLevelRaise> proposal() const;
    // Opens the confirm dialog, or returns null when there is nothing to raise.
    // A non-empty forDevice refuses when the device in use is another one.
    CanonMessageBox* openRaiseDialog(QWidget* parent, const QByteArray& forDevice = {});

    // "28 % / 37 dB"; empty when the level cannot be read.
    static QString levelText(const OsInputVolumeReading& reading);
    // Opens the system's sound input settings; false when no way was found.
    static bool openSystemSoundSettings();

signals:
    // At most once per transmission. canRaise: a level to raise to is known.
    void microphoneQuiet(const QString& message, bool canRaise, const QByteArray& deviceId);
    // The last notice names a device no longer in use.
    void noticeWithdrawn();
    // A confirmed change finished; ok only when the new level read back.
    void raiseFinished(bool ok, const QString& message);

private:
    void dropOtherDevice(const QByteArray& deviceId);
    QString quietMessage(float peakDbfs, const OsInputVolumeReading& reading,
                         const QString& deviceName, bool canRaise) const;

    std::unique_ptr<OsInputVolume>    m_volume;
    std::function<Device()>           m_device;
    QuietMicDetector                  m_detector;
    std::optional<MicPeakMeasurement> m_measured;
    QPointer<CanonMessageBox>         m_dialog;
    QByteArray                        m_dialogDevice;
    std::optional<Device>             m_windowDevice;
    std::optional<QByteArray>         m_noticeDevice;
};

} // namespace AetherSDR
