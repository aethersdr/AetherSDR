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
    // The capture device in use, as an id and a name to show.
    struct Device {
        QByteArray id;
        QString    name;
    };

    MicInputLevelController(std::unique_ptr<OsInputVolume> volume,
                            std::function<Device()> device, QObject* parent = nullptr);

    void addCaptureBlock(float peakDbfs, int durationMs, TxAudioSource source,
                         bool micVoiceKeyed);
    void transmitEnded() { m_detector.transmitEnded(); }

    bool supported() const { return m_volume->supported(); }
    QString currentLevelText() const { return levelText(m_volume->read(m_device().id)); }
    std::optional<InputLevelRaise> proposal() const;
    // Opens the confirm dialog, or returns null when there is nothing to raise.
    CanonMessageBox* openRaiseDialog(QWidget* parent);

    // "28 % / 37 dB"; empty when the level cannot be read.
    static QString levelText(const OsInputVolumeReading& reading);
    // Opens the system's sound input settings; false when no way was found.
    static bool openSystemSoundSettings();

signals:
    // At most once per transmission. canRaise: a level to raise to is known.
    void microphoneQuiet(const QString& message, bool canRaise);
    // The confirmed change was written (or refused by the system).
    void raiseFinished(bool ok, const QString& message);

private:
    QString quietMessage(float peakDbfs, const OsInputVolumeReading& reading,
                         const QString& deviceName, bool canRaise) const;

    std::unique_ptr<OsInputVolume>    m_volume;
    std::function<Device()>           m_device;
    QuietMicDetector                  m_detector;
    std::optional<MicPeakMeasurement> m_measured;
    QPointer<CanonMessageBox>         m_dialog;
};

} // namespace AetherSDR
