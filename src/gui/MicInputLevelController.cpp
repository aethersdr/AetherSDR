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
                                              TxAudioSource source, bool micVoiceKeyed,
                                              const Device& device)
{
    if (!m_windowDevice || m_windowDevice->id != device.id
        || m_windowDevice->session != device.session) {
        m_detector.transmitEnded();
        m_windowDevice = device;
        dropOtherDevice(device.id);
    }
    const bool wasJudged = m_detector.judged();
    const std::optional<float> quietPeak =
        m_detector.addBlock(peakDbfs, durationMs, source, micVoiceKeyed);
    if (wasJudged || !m_detector.judged()) {
        return;
    }
    m_measured = MicPeakMeasurement{m_detector.peakDbfs(), device.id};
    if (!quietPeak) {
        return;
    }
    const OsInputVolumeReading reading = m_volume->read(device.id);
    const bool canRaise =
        proposeInputLevelRaise(reading, m_measured, device.id).has_value();
    m_noticeDevice = device.id;
    emit microphoneQuiet(quietMessage(*quietPeak, reading, device.name, canRaise), canRaise,
                         device.id);
}

void MicInputLevelController::captureDeviceChanged()
{
    m_detector.transmitEnded();
    m_windowDevice.reset();
    dropOtherDevice(m_device().id);
}

void MicInputLevelController::dropOtherDevice(const QByteArray& deviceId)
{
    if (m_measured && m_measured->deviceId != deviceId) {
        m_measured.reset();
    }
    if (m_dialog && m_dialogDevice != deviceId) {
        m_dialog->close();
    }
    if (m_noticeDevice && *m_noticeDevice != deviceId) {
        m_noticeDevice.reset();
        emit noticeWithdrawn();
    }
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

CanonMessageBox* MicInputLevelController::openRaiseDialog(QWidget* parent,
                                                          const QByteArray& forDevice)
{
    const Device device = m_device();
    if (!forDevice.isEmpty() && forDevice != device.id) {
        return nullptr;
    }
    if (m_dialog) {
        m_dialog->raise();
        m_dialog->activateWindow();
        return m_dialog;
    }
    if (m_measured && m_measured->deviceId != device.id) {
        m_measured.reset();
    }
    const OsInputVolumeReading reading = m_volume->read(device.id);
    const std::optional<InputLevelRaise> raise =
        proposeInputLevelRaise(reading, m_measured, device.id);
    if (!raise) {
        return nullptr;
    }
    const QString target = raise->toMaximum
        ? tr("%1 (the maximum)").arg(decibelsText(raise->decibels))
        : decibelsText(raise->decibels);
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
    m_dialogDevice = device.id;
    connect(box, &QDialog::accepted, this,
            [this, device, raise = *raise, owner = QPointer<QWidget>(parent)] {
        m_dialog = nullptr;
        const bool sameDevice = m_device().id == device.id;
        const InputLevelApplyResult result = sameDevice
            ? m_volume->apply(device.id, raise)
            : InputLevelApplyResult::Changed;
        const QString name = device.name.isEmpty() ? tr("the microphone") : device.name;
        switch (result) {
        case InputLevelApplyResult::Applied: {
            m_measured.reset();
            QString level = levelText(m_volume->read(device.id));
            if (level.isEmpty()) {
                level = decibelsText(raise.decibels);
            }
            emit raiseFinished(true, tr("Microphone input level is now %1.").arg(level));
            return;
        }
        case InputLevelApplyResult::Changed:
            if (!sameDevice) {
                emit raiseFinished(false, tr("%1 is no longer the microphone in use, so "
                                             "nothing was set.").arg(name));
                return;
            }
            emit raiseFinished(false,
                               tr("The input level of %1 changed before the raise was "
                                  "confirmed, so nothing was set.").arg(name));
            openRaiseDialog(owner, device.id);
            return;
        case InputLevelApplyResult::Unreadable:
            emit raiseFinished(false, tr("The input level of %1 could not be read, so nothing "
                                         "was set.").arg(name));
            return;
        case InputLevelApplyResult::Refused:
            emit raiseFinished(false, tr("The system refused the input level change."));
            return;
        case InputLevelApplyResult::NotVerified:
            emit raiseFinished(false, tr("The system did not confirm the new input level of "
                                         "%1.").arg(name));
            return;
        }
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
