#include "IqRecorderApplet.h"

#include "ComboStyle.h"
#include "core/ThemeManager.h"
#include "models/IqRecorderModel.h"

#include <QAccessible>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <algorithm>

namespace AetherSDR {

namespace {
using State = IqRecorderStatus::State;

const QString kButton = QStringLiteral(
    "QPushButton { background: {{color.canon.control}}; color: {{color.canon.cyan}}; "
    "border: 1px solid {{color.canon.lineHi}}; border-radius: 3px; font-size: 11px; "
    "font-weight: bold; padding: 2px 6px; }"
    "QPushButton:hover { background: {{color.canon.nested}}; color: {{color.canon.aqua}}; }"
    "QPushButton:focus { border-color: {{color.canon.aqua}}; }"
    "QPushButton:disabled { color: {{color.control.unavailable}}; border-color: {{color.canon.line}}; }");
const QString kRecording = QStringLiteral(
    "QPushButton { background: {{color.canon.cyan}}; color: {{color.canon.onAccent}}; "
    "border: 1px solid {{color.canon.cyan}}; border-radius: 3px; font-size: 11px; "
    "font-weight: bold; padding: 2px 6px; }"
    "QPushButton:focus { border-color: {{color.canon.ink}}; }");

QString labelStyle(const char* token, int pixels)
{
    return QStringLiteral("QLabel { color: {{%1}}; background: transparent; font-size: %2px; }")
        .arg(QLatin1String(token)).arg(pixels);
}

// The applet panel gives every QWidget a background, which would cover the ground.
void clearBackground(QWidget* widget, const char* name)
{
    widget->setObjectName(QLatin1String(name));
    ThemeManager::instance().applyStyleSheet(widget,
        QStringLiteral("QWidget#%1 { background: transparent; }").arg(QLatin1String(name)));
}

QString clockText(double seconds)
{
    const qint64 s = static_cast<qint64>(seconds);
    const QLatin1Char zero('0');
    return QStringLiteral("%1:%2:%3").arg(s / 3600).arg(s / 60 % 60, 2, 10, zero).arg(s % 60, 2, 10, zero);
}
} // namespace

IqRecorderApplet::IqRecorderApplet(QWidget* parent)
    : CanonApplet(parent)
{
    setCloseButtonVisible(false);   // the applet panel shows and hides it
    // The canon scope: the base tokens below resolve to the canon palette.
    theme::setContainer(this, QStringLiteral("canon/iqrecorder"));
    QWidget* const body = bodyWidget();
    ThemeManager& theme = ThemeManager::instance();

    auto* root = new QVBoxLayout(body);
    root->setContentsMargins(4, 4, 4, 6);
    root->setSpacing(4);

    auto* top = new QHBoxLayout;
    top->setSpacing(4);
    m_channel = new QComboBox(body);
    m_channel->setObjectName(QStringLiteral("iqRecorderChannel"));
    m_channel->setAccessibleName(tr("DAX IQ channel to record"));
    m_channel->setFixedHeight(22);
    applyComboStyle(m_channel, QStringLiteral(
        "QComboBox { font-size: 11px; }"
        "QComboBox:disabled { color: {{color.control.unavailable}}; }"
        "QComboBox QAbstractItemView { background: {{color.canon.nested}}; }"));
    m_record = new QPushButton(tr("Record"), body);
    m_record->setObjectName(QStringLiteral("iqRecorderRecord"));
    m_record->setFixedSize(72, 22);
    top->addWidget(m_channel, 1);
    top->addWidget(m_record);
    root->addLayout(top);

    m_figures = new QWidget(body);
    clearBackground(m_figures, "iqRecorderFigures");
    auto* figures = new QHBoxLayout(m_figures);
    figures->setContentsMargins(0, 0, 0, 0);
    m_time = new QLabel(m_figures);
    m_time->setObjectName(QStringLiteral("iqRecorderTime"));
    m_time->setAccessibleDescription(tr("Length of the recording"));   // a name would hide the value
    theme.applyStyleSheet(m_time, labelStyle("color.text.primary", 13));
    m_size = new QLabel(m_figures);
    m_size->setObjectName(QStringLiteral("iqRecorderSize"));
    m_size->setAccessibleDescription(tr("Size of the recording"));
    m_size->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    theme.applyStyleSheet(m_size, labelStyle("color.text.secondary", 11));
    figures->addWidget(m_time);
    figures->addWidget(m_size, 1);
    root->addWidget(m_figures);

    m_gaps = new QLabel(body);
    m_gaps->setObjectName(QStringLiteral("iqRecorderGaps"));
    m_gaps->setWordWrap(true);
    theme.applyStyleSheet(m_gaps, labelStyle("color.accent.warning", 10));
    root->addWidget(m_gaps);

    m_status = new QLabel(body);
    m_status->setObjectName(QStringLiteral("iqRecorderStatus"));
    m_status->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true);
    root->addWidget(m_status);
    root->addStretch(1);

    m_settings = new QWidget(body);
    clearBackground(m_settings, "iqRecorderSettings");
    auto* settings = new QHBoxLayout(m_settings);
    settings->setContentsMargins(0, 0, 0, 0);
    settings->setSpacing(4);
    m_folder = new QLineEdit(m_settings);
    m_folder->setObjectName(QStringLiteral("iqRecorderFolder"));
    m_folder->setAccessibleName(tr("Folder for IQ recordings"));
    m_folder->setReadOnly(true);
    m_folder->setFixedHeight(22);
    theme.applyStyleSheet(m_folder, QStringLiteral(
        "QLineEdit { background: {{color.canon.nested}}; color: {{color.text.secondary}}; "
        "border: 1px solid {{color.canon.line}}; border-radius: 3px; font-size: 10px; padding: 2px 4px; }"));
    m_changeFolder = new QPushButton(tr("Change..."), m_settings);
    m_changeFolder->setObjectName(QStringLiteral("iqRecorderChangeFolder"));
    m_changeFolder->setAccessibleName(tr("Change the folder for IQ recordings"));
    m_changeFolder->setFixedHeight(22);
    theme.applyStyleSheet(m_changeFolder, kButton);
    settings->addWidget(m_folder, 1);
    settings->addWidget(m_changeFolder);
    m_settings->hide();
    root->addWidget(m_settings);

    m_settingsButton = new QPushButton(tr("Settings"), body);
    m_settingsButton->setObjectName(QStringLiteral("iqRecorderSettingsButton"));
    m_settingsButton->setAccessibleName(tr("IQ recorder settings"));
    m_settingsButton->setCheckable(true);
    m_settingsButton->setFixedHeight(22);
    theme.applyStyleSheet(m_settingsButton, kButton);
    root->addWidget(m_settingsButton);

    connect(m_settingsButton, &QPushButton::toggled, m_settings, &QWidget::setVisible);
    connect(m_record, &QPushButton::clicked, this, &IqRecorderApplet::toggleRecording);
    connect(m_changeFolder, &QPushButton::clicked, this, &IqRecorderApplet::chooseFolder);
    refresh();
}

void IqRecorderApplet::setModel(IqRecorderModel* model)
{
    m_model = model;
    if (!m_model) { return; }
    showFolder();
    connect(m_model, &IqRecorderModel::channelsChanged, this, &IqRecorderApplet::refreshChannels);
    connect(m_model, &IqRecorderModel::statusChanged, this, &IqRecorderApplet::refresh);
    refreshChannels();
}

void IqRecorderApplet::toggleRecording()
{
    if (!m_model) { return; }
    if (m_model->busy()) {
        m_model->stop();
    } else {
        m_model->start(m_channel->currentData().toInt());
    }
}

void IqRecorderApplet::chooseFolder()
{
    const QPointer<IqRecorderApplet> alive(this);
    const QString folder = QFileDialog::getExistingDirectory(this, tr("Folder for IQ recordings"),
        m_model ? m_model->folder() : QString());
    if (!alive || !m_model || folder.isEmpty()) { return; }
    m_model->setFolder(folder);
    showFolder();
}

void IqRecorderApplet::showFolder()
{
    const QString folder = QDir::toNativeSeparators(m_model->folder());
    m_folder->setText(folder);
    m_folder->setToolTip(folder);   // the field is too narrow for most paths
}

void IqRecorderApplet::refreshChannels()
{
    if (!m_model) { return; }
    const int chosen = m_channel->currentData().toInt();
    {
        const QSignalBlocker blocker(m_channel);
        m_channel->clear();
        for (const IqRecorderModel::Channel& channel : m_model->channels()) {
            m_channel->addItem(tr("IQ %1, %2 kHz").arg(channel.number).arg(channel.sampleRate / 1000), channel.number);
        }
        m_channel->setCurrentIndex(std::max(0, m_channel->findData(chosen)));
    }
    refresh();
}

void IqRecorderApplet::refresh()
{
    const IqRecorderStatus status = m_model ? m_model->status() : IqRecorderStatus{};
    const bool busy = status.state != State::Idle;
    const QString unavailable = !m_model ? tr("No radio is connected.") : m_model->unavailableReason();
    ThemeManager& theme = ThemeManager::instance();

    m_record->setText(busy ? tr("Stop") : tr("Record"));
    m_record->setAccessibleName(busy ? tr("Stop the IQ recording") : tr("Record IQ"));
    m_record->setEnabled(busy || unavailable.isEmpty());
    m_record->setToolTip(busy ? QString() : unavailable);
    m_record->setAccessibleDescription(busy ? QString() : unavailable);
    m_channel->setEnabled(!busy && unavailable.isEmpty());
    const QString locked = busy ? tr("Stop the recording to change this.") : QString();
    m_channel->setToolTip(busy ? locked : unavailable);
    m_channel->setAccessibleDescription(busy ? locked : unavailable);
    m_changeFolder->setEnabled(!busy);
    m_changeFolder->setToolTip(locked);
    m_changeFolder->setAccessibleDescription(locked);

    const bool hasFile = !status.dataPath.isEmpty();
    m_figures->setVisible(hasFile);
    m_time->setText(clockText(status.seconds + status.gapSeconds));
    m_size->setText(QLocale().formattedDataSize(status.bytes, 1, QLocale::DataSizeTraditionalFormat));
    m_gaps->setVisible(hasFile && status.gaps > 0);
    const QString gaps = status.gaps == 1 ? tr("1 gap") : tr("%1 gaps").arg(status.gaps);
    m_gaps->setText((status.gapsExact ? tr("%1, %2 s lost") : tr("%1, at least %2 s lost"))
        .arg(gaps).arg(status.gapSeconds, 0, 'f', 3));

    QString text;
    const char* token = "color.text.secondary";
    if (status.state == State::Waiting) {
        text = tr("Waiting for DAX IQ channel %1.").arg(status.channel);
    } else if (status.state == State::Recording) {
        text = tr("Recording DAX IQ channel %1.").arg(status.channel);
    } else if (!status.endReason.isEmpty()) {
        text = tr("Recording ended: %1").arg(status.endReason);
        token = "color.accent.danger";
    } else if (hasFile) {
        text = tr("Saved: %1").arg(QFileInfo(status.dataPath).fileName());
    }
    if (!busy && !unavailable.isEmpty()) {
        text += (text.isEmpty() ? QString() : QStringLiteral("\n")) + unavailable;
    }
    m_status->setText(text);
    m_status->setVisible(!text.isEmpty());

    // The sheets change with the state only, not with every running figure.
    const int state = static_cast<int>(status.state);
    if (state == m_shownState) { return; }
    theme.applyStyleSheet(m_record, busy ? kRecording : kButton);
    theme.applyStyleSheet(m_status, labelStyle(token, 10));
    if (m_shownState >= 0 && status.state != State::Waiting && !text.isEmpty()) {
        announce(text, !status.endReason.isEmpty());
    }
    m_shownState = state;
}

void IqRecorderApplet::announce(const QString& message, bool fault)
{
    QWidget* target = window();
    if (!target->isVisible() && QApplication::activeWindow()) { target = QApplication::activeWindow(); }
    QAccessibleAnnouncementEvent event(target, message);
    event.setPoliteness(fault ? QAccessible::AnnouncementPoliteness::Assertive
                              : QAccessible::AnnouncementPoliteness::Polite);
    QAccessible::updateAccessibility(&event);
}

} // namespace AetherSDR
