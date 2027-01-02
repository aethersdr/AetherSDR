#include "PassiveAmpApplet.h"
#include "PassiveAmpSettingsWidget.h"

#include "core/ThemeManager.h"
#include "models/PassiveAmpModel.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QStringList>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {

QLabel* makeLine(QWidget* parent, const QString& objectName)
{
    auto* label = new QLabel(parent);
    label->setObjectName(objectName);
    // Lines carry the radio's own name; never render it as markup.
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    ThemeManager::instance().applyStyleSheet(label,
        "QLabel { color: {{color.text.primary}}; font-size: 11px; }");
    return label;
}

}  // namespace

PassiveAmpApplet::PassiveAmpApplet(QWidget* parent)
    : QWidget(parent)
{
    theme::setContainer(this, QStringLiteral("applet/passiveAmp"));
    auto* vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(4, 2, 4, 2);
    vbox->setSpacing(3);

    auto* header = new QHBoxLayout;
    m_nameLabel = makeLine(this, QStringLiteral("passiveAmpName"));
    ThemeManager::instance().applyStyleSheet(m_nameLabel,
        "QLabel { color: {{color.text.label}}; font-size: 10px; font-weight: bold; }");
    header->addWidget(m_nameLabel, 1);

    m_inLineButton = new QPushButton(tr("In line"), this);
    m_inLineButton->setObjectName(QStringLiteral("passiveAmpInLine"));
    m_inLineButton->setCheckable(true);
    m_inLineButton->setChecked(true);
    m_inLineButton->setAccessibleName(tr("Passive amplifier in line"));
    m_inLineButton->setAccessibleDescription(
        tr("Checked: the amplifier is in line and the TX meters show its output, calculated from its gain. "
           "Unchecked: bypassed, the meters show the radio's own power and any drive limit "
           "lifts, so drive returns to your setting. It switches nothing on the amplifier."));
    m_inLineButton->setToolTip(m_inLineButton->accessibleDescription());
    ThemeManager::instance().applyStyleSheet(m_inLineButton,
        "QPushButton { background: {{color.tile.key|color.background.2}}; border: 1px solid {{color.tile.keyEdge|color.border.strong}}; "
        "border-radius: 3px; color: {{color.tile.keyInk|color.text.primary}}; font-size: 10px; font-weight: bold; "
        "padding: 2px 8px; }"
        "QPushButton:checked { background: {{color.tile.on|color.background.1}}; border: 1px solid {{color.tile.onEdge|color.accent.warning}}; }");
    connect(m_inLineButton, &QPushButton::toggled, this, [this](bool on) {
        m_inLineButton->setText(on ? tr("In line") : tr("Bypass"));
        if (m_model && m_model->config().inLine != on) {
            m_model->setInLine(on);
        }
    });
    header->addWidget(m_inLineButton);
    vbox->addLayout(header);

    m_outputLabel = makeLine(this, QStringLiteral("passiveAmpOutput"));
    ThemeManager::instance().applyStyleSheet(m_outputLabel,
        "QLabel { color: {{color.text.primary}}; font-size: 12px; font-weight: bold; }");
    m_gainLabel = makeLine(this, QStringLiteral("passiveAmpGain"));
    m_driveLabel = makeLine(this, QStringLiteral("passiveAmpDrive"));
    m_limitLabel = makeLine(this, QStringLiteral("passiveAmpDriveLimit"));
    m_swrLabel = makeLine(this, QStringLiteral("passiveAmpSwr"));
    m_warningLabel = makeLine(this, QStringLiteral("passiveAmpWarning"));
    ThemeManager::instance().applyStyleSheet(m_warningLabel,
        "QLabel { color: {{color.accent.warning}}; font-size: 11px; font-weight: bold; }");
    for (QLabel* label : {m_outputLabel, m_gainLabel, m_driveLabel, m_limitLabel, m_swrLabel,
                          m_warningLabel}) {
        vbox->addWidget(label);
    }
    m_liveNameTimer.setSingleShot(true);
    m_liveNameTimer.setInterval(kLiveNameIntervalMs);
    connect(&m_liveNameTimer, &QTimer::timeout, this, &PassiveAmpApplet::publishLiveNames);
    refresh();
    publishLiveNames();
}

void PassiveAmpApplet::setModel(PassiveAmpModel* model)
{
    if (m_model) {
        disconnect(m_model, nullptr, this, nullptr);
    }
    m_model = model;
    if (m_model) {
        connect(m_model, &PassiveAmpModel::estimateChanged, this, &PassiveAmpApplet::refresh);
        connect(m_model, &PassiveAmpModel::configChanged, this, &PassiveAmpApplet::refresh);
        connect(m_model, &PassiveAmpModel::stateChanged, this, &PassiveAmpApplet::refresh);
    }
    refresh();
    publishLiveNames();
}

void PassiveAmpApplet::setLabelText(QLabel* label, const QString& text)
{
    label->setVisible(!text.isEmpty());
    if (label->text() == text) {
        return;
    }
    label->setText(text);
    label->setAccessibleName(text);  // announces NameChanged
}

void PassiveAmpApplet::setLiveLabelText(QLabel* label, const QString& text)
{
    label->setVisible(!text.isEmpty());
    if (label->text() == text) {
        return;
    }
    label->setText(text);
    if (!m_liveNameTimer.isActive()) {
        m_liveNameTimer.start();  // not restarted: a steady stream still updates
    }
}

void PassiveAmpApplet::publishLiveNames()
{
    m_liveNameTimer.stop();
    for (QLabel* label : {m_outputLabel, m_driveLabel, m_swrLabel}) {
        if (label->accessibleName() != label->text()) {
            label->setAccessibleName(label->text());  // announces NameChanged
        }
    }
}

// How a figure was obtained, in full: tooltip and accessible description.
void PassiveAmpApplet::setLabelDetail(QLabel* label, const QString& detail)
{
    label->setToolTip(detail);
    label->setAccessibleDescription(detail);
}

void PassiveAmpApplet::refresh()
{
    if (!m_model) {
        setLabelText(m_nameLabel, tr("Passive amplifier"));
        setLiveLabelText(m_outputLabel, tr("Not configured"));
        setLiveLabelText(m_driveLabel, QString());
        setLiveLabelText(m_swrLabel, QString());
        for (QLabel* label : {m_gainLabel, m_limitLabel, m_warningLabel}) {
            setLabelText(label, QString());
        }
        for (QLabel* label : {m_outputLabel, m_gainLabel, m_limitLabel, m_swrLabel}) {
            setLabelDetail(label, QString());
        }
        m_inLineButton->setEnabled(false);
        return;
    }
    const PassiveAmpConfig& config = m_model->config();
    const PassiveAmpEstimate e = m_model->estimate();
    m_inLineButton->setEnabled(true);
    if (m_inLineButton->isChecked() != config.inLine) {
        m_inLineButton->setChecked(config.inLine);
    }

    const QString name = config.name.isEmpty() ? tr("Passive amplifier") : config.name;
    setLabelText(m_nameLabel, tr("%1 · no data link").arg(name));

    const QString gainSource = passiveAmpGainSourceText(e.gain);
    if (e.available) {
        setLiveLabelText(m_outputLabel, e.measured
                                            ? tr("Output %1 W").arg(e.watts, 0, 'f', 0)
                                            : tr("Estimated output %1 W").arg(e.watts, 0, 'f', 0));
        QString detail = e.measured
            ? tr("Measured at the amplifier output.")
            : tr("Calculated from the radio's forward power and the gain on %1 "
                 "(%2 dB; gain source: %3).")
                  .arg(m_model->band()).arg(e.gain.db, 0, 'f', 1).arg(gainSource);
        if (e.uncalibratedWatts) {
            detail += QLatin1Char(' ')
                + tr("An uncalibrated measurement at the amplifier output reads %1 W; enter "
                     "the feedback port loss and the sampler coupling in the amplifier's "
                     "settings to use it.").arg(*e.uncalibratedWatts, 0, 'f', 0);
        }
        setLabelDetail(m_outputLabel, detail);
    } else {
        setLiveLabelText(m_outputLabel, tr("No output reading: %1").arg(e.unavailableReason));
        setLabelDetail(m_outputLabel, QString());
    }

    if (e.available) {
        setLabelText(m_gainLabel, tr("Gain on %1: %2 dB")
            .arg(m_model->band())
            .arg(e.gain.db, 0, 'f', 1));
        setLabelDetail(m_gainLabel, tr("Gain source: %1.").arg(gainSource));
    } else {
        setLabelText(m_gainLabel, QString());
        setLabelDetail(m_gainLabel, QString());
    }

    // On an output the radio cannot meter, the output line already says so.
    if (config.inLine && !m_model->otherRadioConnected() && m_model->txOutputMetered()) {
        setLiveLabelText(m_driveLabel, tr("Radio drive %1 W · maximum input %2 W")
            .arg(m_model->radioForwardWatts(), 0, 'f', 1)
            .arg(config.maxInputWatts, 0, 'g', 4));
        setLiveLabelText(m_swrLabel, m_model->radioSwrValid()
            ? tr("Radio input SWR %1").arg(m_model->radioSwr(), 0, 'f', 2)
            : tr("Radio input SWR not available"));
        setLabelDetail(m_swrLabel, tr("The radio's own SWR, at the amplifier input; "
                                      "it says nothing about the antenna."));
    } else {
        setLiveLabelText(m_driveLabel, QString());
        setLiveLabelText(m_swrLabel, QString());
    }
    refreshDriveLimit();

    QStringList warnings;
    if (e.inputAboveMaximum) {
        warnings << tr("Drive above the amplifier's maximum input (%1 W)")
                        .arg(config.maxInputWatts, 0, 'g', 4);
    }
    if (e.saturated) {
        warnings << tr("Saturated: capped at %1 W").arg(config.maxOutputWatts, 0, 'g', 5);
    } else if (e.overNominal) {
        warnings << tr("Above nominal output (%1 W)").arg(m_model->nominalOnBand(), 0, 'g', 5);
    }
    setLabelText(m_warningLabel, warnings.join(QLatin1Char('\n')));
}

// What the drive limit does now, in plain text; the formula, the radio's
// held percent and what the percent cannot promise go to the tooltip and the
// accessible description.
void PassiveAmpApplet::refreshDriveLimit()
{
    const PassiveAmpConfig& config = m_model->config();
    if (!m_model->present() || !config.inLine) {
        setLabelText(m_limitLabel, QString());
        setLabelDetail(m_limitLabel, QString());
        return;
    }
    if (config.radio.isEmpty()) {
        setLabelText(m_limitLabel, tr("Drive not limited: not tied to a radio"));
        setLabelDetail(m_limitLabel, tr(
            "The limit applies only to the radio the amplifier is tied to. Choose Use with "
            "the connected radio on the Peripherals page."));
        return;
    }
    if (m_model->otherRadioConnected()) {
        setLabelText(m_limitLabel, tr("Drive not limited: set up for %1, not the connected radio")
                                       .arg(config.radio.name.isEmpty() ? tr("another radio")
                                                                        : config.radio.name));
        setLabelDetail(m_limitLabel, tr(
            "The limit applies only to the radio the amplifier is set up for. If this radio "
            "drives the amplifier, use Use with the connected radio on the Peripherals page."));
        return;
    }
    if (!config.limitDrive) {
        setLabelText(m_limitLabel, tr("Drive not limited"));
        setLabelDetail(m_limitLabel, tr("Limit drive is off on the Peripherals page."));
        return;
    }
    const std::optional<double> watts = m_model->driveLimitWattsNow();
    const QString band = m_model->band();
    if (!watts) {
        if (config.invalidReason().isEmpty() && !config.anyGainEntered()) {
            setLabelText(m_limitLabel, tr("Drive not limited: no gain entered"));
            setLabelDetail(m_limitLabel, tr(
                "The limit comes from the gain. Choose a preset or enter the gain on the "
                "Peripherals page to limit drive."));
            return;
        }
        setLabelText(m_limitLabel, tr("Drive not limited: %1").arg(
            config.invalidReason().isEmpty() ? tr("no valid figures yet") : config.invalidReason()));
        setLabelDetail(m_limitLabel, QString());
        return;
    }
    const bool radioConnected = !m_model->connectedRadio().isEmpty();
    if (radioConnected && !m_model->radioLimitsDrive()) {
        setLabelText(m_limitLabel, tr("Drive not limited: this radio cannot be limited"));
        setLabelDetail(m_limitLabel, tr(
            "The connected radio has no mapping from watts to its drive control, so "
            "AetherSDR does not limit it. Keep RF and tune power at or under %1 W yourself.")
                .arg(*watts, 0, 'f', 2));
        return;
    }
    const PassiveAmpRadioDrive& radio = m_model->radioDrive();
    const std::optional<int> percent = radio.heldPercent;
    const double rating = radio.fullDriveWatts;
    // The watts the held percent stands for, as the radio reports it.
    const double heldWatts = radio.heldWatts > 0.0 ? radio.heldWatts : *watts;
    QString detail = band.isEmpty()
        ? tr("Outside every amplifier band the lowest band limit holds.")
        : !config.coversBand(band)
        ? tr("On %1, a band the amplifier does not cover: its maximum input (%2 W).")
              .arg(band).arg(config.maxInputWatts, 0, 'g', 4)
        : !config.gainForBand(band).entered()
        ? tr("On %1, a band without an entered gain: its maximum input (%2 W).")
              .arg(band).arg(config.maxInputWatts, 0, 'g', 4)
        : tr("On %1: the lower of the maximum input (%2 W) and the drive that gives the "
             "nominal %3 W at %4 dB.")
              .arg(band).arg(config.maxInputWatts, 0, 'g', 4)
              .arg(config.nominalForBand(band), 0, 'g', 5)
              .arg(config.ceilingGainDb(band), 0, 'f', 1);
    if (m_model->driveCeilingHeld()) {
        detail += QLatin1Char(' ') + tr("The figures on the Peripherals page are not valid, "
                                        "so the last valid limit is held.");
    }
    if (percent && *percent >= 100) {
        setLabelText(m_limitLabel, tr("Drive not limited by this radio: the limit is at or "
                                      "above the radio's full drive"));
        detail += QLatin1Char(' ') + tr("The limit (%1 W) is at or above the radio's %2 W "
                                        "rating, so every drive setting is written as set. The "
                                        "radio's real output at full drive can be above its "
                                        "rating, and so above the limit.")
                                         .arg(*watts, 0, 'f', 2).arg(rating, 0, 'g', 4);
        setLabelDetail(m_limitLabel, detail);
        return;
    }
    if (percent && rating > 0.0) {
        setLabelText(m_limitLabel, tr("Drive held to %1 % (about %2 W at the radio's %3 W rating)")
                                       .arg(*percent).arg(heldWatts, 0, 'f', 2).arg(rating, 0, 'g', 4));
    } else if (percent) {
        setLabelText(m_limitLabel, tr("Drive held to %1 % (about %2 W)")
                                       .arg(*percent).arg(heldWatts, 0, 'f', 2));
    } else {
        setLabelText(m_limitLabel, tr("Drive limit about %1 W, held once a radio is connected")
                                       .arg(*watts, 0, 'f', 2));
    }
    detail += QLatin1Char(' ') + tr(
        "The radio turns the limit into a drive percent against its rating; that is a "
        "setting, not a measurement of its output.");
    if (rating > 0.0 && radio.fullDriveOutputWatts > rating) {
        detail += QLatin1Char(' ') + tr("The percent is linear against %1 W while full drive "
                                        "makes about %2 W, so the output can be above the figure.")
                                         .arg(rating, 0, 'g', 4)
                                         .arg(radio.fullDriveOutputWatts, 0, 'g', 3);
    }
    if (radio.lowestStepWatts > 0.0) {
        detail += QLatin1Char(' ') + tr("A limit under its lowest drive step (about %1 W) "
                                        "cannot be met.")
                                         .arg(radio.lowestStepWatts, 0, 'g', 3);
    }
    detail += QLatin1Char(' ') + tr("RF and tune power settings are kept; the radio writes "
                                    "the lower of the setting and the limit.");
    setLabelDetail(m_limitLabel, detail);
}

} // namespace AetherSDR
