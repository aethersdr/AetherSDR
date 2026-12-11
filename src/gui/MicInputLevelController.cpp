#include "MicInputLevelController.h"

#include "CanonMessageBox.h"

#include <QDesktopServices>
#include <QDialog>
#include <QProcess>
#include <QPushButton>
#include <QStandardPaths>
#include <QUrl>

#include <utility>

namespace AetherSDR {

namespace {

QString decibelsText(float decibels)
{
    return MicInputLevelController::tr("%1 dB").arg(qRound(decibels));
}

} // namespace

MicInputLevelController::MicInputLevelController(std::unique_ptr<OsInputVolume> volume,
                                                 std::function<Device()> device,
                                                 QObject* parent)
    : QObject(parent), m_volume(std::move(volume)), m_device(std::move(device))
{
}

void MicInputLevelController::addCaptureBlock(float peakDbfs, int durationMs,
                                              TxAudioSource source, bool micVoiceKeyed)
{
    const std::optional<float> quietPeak =
        m_detector.addBlock(peakDbfs, durationMs, source, micVoiceKeyed);
    if (!quietPeak) {
        return;
    }
    const Device device = m_device();
    const OsInputVolumeReading reading = m_volume->read(device.id);
    m_measured = MicPeakMeasurement{*quietPeak, reading.decibels, device.id};
    const bool canRaise =
        proposeInputLevelRaise(reading, m_measured, device.id).has_value();
    emit microphoneQuiet(quietMessage(*quietPeak, reading, device.name, canRaise), canRaise);
}

std::optional<InputLevelRaise> MicInputLevelController::proposal() const
{
    const Device device = m_device();
    return proposeInputLevelRaise(m_volume->read(device.id), m_measured, device.id);
}

QString MicInputLevelController::levelText(const OsInputVolumeReading& reading)
{
    QStringList parts;
    if (reading.scalar) {
        parts << tr("%1 %").arg(qRound(*reading.scalar * 100.0f));
    }
    if (reading.decibels) {
        parts << decibelsText(*reading.decibels);
    }
    return parts.join(QStringLiteral(" / "));
}

QString MicInputLevelController::quietMessage(float peakDbfs,
                                              const OsInputVolumeReading& reading,
                                              const QString& deviceName, bool canRaise) const
{
    QString text = tr("Your microphone is very quiet: its peak in the first %1 seconds of "
                      "this transmission was %2 dBFS.")
                       .arg(kQuietMicWindowMs / 1000)
                       .arg(qRound(peakDbfs));
    const QString level = levelText(reading);
    if (!level.isEmpty()) {
        text += QLatin1Char(' ')
            + (deviceName.isEmpty()
                   ? tr("The system input level is %1.").arg(level)
                   : tr("The system input level of %1 is %2.").arg(deviceName, level));
    }
    const bool atMaximum =
        (reading.decibels && reading.maxDecibels
         && *reading.maxDecibels - *reading.decibels < kSmallestRaiseDb)
        || (!reading.decibels && reading.scalar && *reading.scalar >= 0.995f);
    text += QLatin1Char(' ');
    if (atMaximum) {
        text += tr("That is its maximum: check the microphone itself, or speak closer to it.");
    } else if (canRaise) {
        text += tr("Raise it here or in the system sound settings.");
    } else {
        text += tr("Raise the input level in the system sound settings.");
    }
    return text;
}

CanonMessageBox* MicInputLevelController::openRaiseDialog(QWidget* parent)
{
    if (m_dialog) {
        m_dialog->raise();
        m_dialog->activateWindow();
        return m_dialog;
    }
    const Device device = m_device();
    const OsInputVolumeReading reading = m_volume->read(device.id);
    const std::optional<InputLevelRaise> raise =
        proposeInputLevelRaise(reading, m_measured, device.id);
    if (!raise) {
        return nullptr;
    }
    QString target;
    if (raise->unit == InputLevelRaise::Unit::Scalar) {
        target = tr("%1 %").arg(qRound(raise->value * 100.0f));
    } else if (raise->toMaximum) {
        target = tr("%1 (the maximum)").arg(decibelsText(raise->value));
    } else {
        target = decibelsText(raise->value);
    }
    auto* box = new CanonMessageBox(
        tr("Raise Input Level"),
        tr("The system input level of %1 is %2. Set it to %3?")
            .arg(device.name.isEmpty() ? tr("the microphone") : device.name,
                 levelText(reading), target),
        parent);
    box->setInformativeText(
        tr("This changes the system setting, for every program that uses this microphone. "
           "It takes effect at once, also during a transmission."));
    QPushButton* cancel = box->addButton(tr("Cancel"), CanonMessageBox::Role::Reject);
    QPushButton* accept = box->addButton(tr("Raise"), CanonMessageBox::Role::Accept);
    accept->setObjectName(QStringLiteral("micInputLevelRaiseConfirm"));
    cancel->setObjectName(QStringLiteral("micInputLevelRaiseCancel"));
    box->setDefaultButton(cancel);
    box->setAttribute(Qt::WA_DeleteOnClose);
    m_dialog = box;
    connect(box, &QDialog::accepted, this, [this, device, raise = *raise] {
        const bool ok = m_volume->apply(device.id, raise);
        // The level changed, so the measured peak no longer describes it.
        m_measured.reset();
        const QString level = levelText(m_volume->read(device.id));
        emit raiseFinished(ok, ok ? tr("Microphone input level is now %1.").arg(level)
                                  : tr("The system refused the input level change."));
    });
    box->open();
    return box;
}

bool MicInputLevelController::openSystemSoundSettings()
{
#if defined(Q_OS_MACOS)
    return QDesktopServices::openUrl(
        QUrl(QStringLiteral("x-apple.systempreferences:com.apple.Sound-Settings.extension?input")));
#elif defined(Q_OS_WIN)
    return QDesktopServices::openUrl(QUrl(QStringLiteral("ms-settings:sound")));
#else
    struct Command {
        QString     program;
        QStringList arguments;
    };
    const Command commands[] = {
        {QStringLiteral("gnome-control-center"), {QStringLiteral("sound")}},
        {QStringLiteral("systemsettings"), {QStringLiteral("kcm_pulseaudio")}},
        {QStringLiteral("pavucontrol"), {QStringLiteral("--tab=4")}},
    };
    for (const Command& command : commands) {
        const QString path = QStandardPaths::findExecutable(command.program);
        if (!path.isEmpty() && QProcess::startDetached(path, command.arguments)) {
            return true;
        }
    }
    return false;
#endif
}

} // namespace AetherSDR
