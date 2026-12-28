#include "OmPowerApplet.h"
#include "OmPowerCalibration.h"
#include "OmPowerMeterConfiguration.h"
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QSignalBlocker>
#include <QDialog>
#include <QDialogButtonBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QHeaderView>
#include <QFileDialog>
#include <QFile>
#include <QSaveFile>
#include <QMessageBox>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QTimer>
#include "AmpAppletStyles.h"
#include "HGauge.h"
#include "core/ThemeManager.h"

#include <QColor>
#include <QGridLayout>
#include <QStackedLayout>
#include <QSizePolicy>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <cmath>
#include <algorithm>
#include <QStringList>

namespace AetherSDR {
namespace {
QString outlinedButton(const QString& base, const QString& border = QStringLiteral("{{color.text.primary}}"))
{
    // Keep the shared amp style; disabled preview controls remain visibly bounded.
    return base + QStringLiteral("QPushButton { border: 1px solid %1; padding: 4px; }"
                                 "QPushButton:disabled { border: 1px solid {{color.border.subtle}}; background: {{color.background.0}}; color: {{color.text.disabled}}; }").arg(border);
}
QString statusPill(AmpPillState state)
{
    QString foreground = QStringLiteral("{{color.text.secondary}}");
    QString background = QStringLiteral("{{color.background.1}}");
    switch (state) {
    case AmpPillState::OperateRx:
        foreground = QStringLiteral("{{color.accent.success}}");
        break;
    case AmpPillState::OperateTx:
        foreground = QStringLiteral("{{color.accent.danger}}");
        break;
    case AmpPillState::Standby:
        foreground = QStringLiteral("{{color.accent.warning}}");
        break;
    default:
        break;
    }
    return QStringLiteral("QLabel { background: %1; color: %2; border: 1px solid %2; "
                          "border-radius: 3px; font-size: 9px; font-weight: bold; padding: 2px 6px; }")
        .arg(background, foreground);
}
QString commandButtonStyle(QWidget* scope, int index, bool selected, bool blink = false)
{
    const QString green = QStringLiteral("{{color.accent.success}}");
    const QString red = QStringLiteral("{{color.accent.danger}}");
    const QString amber = QStringLiteral("{{color.accessory.key.standby.foreground}}");
    const QString accent = index == 2 ? amber : (index == 0 || index == 3 ? green : red);
    const QString dark = QStringLiteral("{{color.background.0}}");
    const QString accentKey = index == 2 ? QStringLiteral("color.accessory.key.standby.foreground")
        : (index == 0 || index == 3 ? QStringLiteral("color.accent.success")
                                   : QStringLiteral("color.accent.danger"));
    const QColor activeColor = ThemeManager::instance().color(scope, accentKey);
    // Derive a softer fill from the current theme; keep the semantic border intact.
    const QString fill = activeColor.isValid() ? activeColor.darker(125).name() : accent;
    const QString bg = selected && (index != 4 || blink) ? fill : dark;
    const QString fg = selected && (index != 4 || blink) ? dark : accent;
    const QString disabledBg = selected ? bg : dark;
    const QString width = selected ? QStringLiteral("3") : QStringLiteral("1");
    const QString padding = selected ? QStringLiteral("2") : QStringLiteral("4");
    return QStringLiteral(
        "QPushButton { background: %1; color: %2; border: %3px solid %4; "
        "border-radius: 3px; padding: %5px; font-size: 10px; font-weight: bold; }"
        "QPushButton:disabled { background: %6; color: %2; border: %3px solid %4; }"
        "QPushButton:enabled:hover { background: %1; color: %2; }"
        "QPushButton:focus { border-style: dotted; }")
        .arg(bg, fg, width, accent, padding, disabledBg);
}
// Keep the meter footprint stable without presenting missing data as zero.
QStackedLayout* meterSlot(QVBoxLayout* layout, HGauge* gauge, QWidget* parent)
{
    auto* frame = new QWidget(parent);
    frame->setFixedHeight(gauge->height());
    frame->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* stack = new QStackedLayout(frame);
    stack->setContentsMargins(0, 0, 0, 0);
    stack->addWidget(gauge);
    auto* unavailable = new QLabel(QStringLiteral("--"), frame);
    unavailable->setAlignment(Qt::AlignCenter);
    unavailable->setAccessibleName(QObject::tr("Meter reading unavailable"));
    ThemeManager::instance().applyStyleSheet(unavailable, QStringLiteral(
        "QLabel { background: {{color.background.2}}; color: {{color.text.primary}}; border: 1px solid {{color.text.primary}}; border-radius: 2px; }"));
    stack->addWidget(unavailable);
    layout->addWidget(frame);
    return stack;
}
QString modeText(OmPower::EventKind mode)
{
    using K = OmPower::EventKind;
    switch (mode) {
    case K::WarmingUp: return QObject::tr("WARMING UP");
    case K::StandbyUnavailable: return QObject::tr("STANDBY (not ready)");
    case K::StandbyReady: return QObject::tr("STANDBY");
    case K::Operate: return QObject::tr("OPERATE");
    case K::FatalFault: return QObject::tr("FAULT");
    default: return QObject::tr("UNKNOWN");
    }
}
}

OmPowerApplet::OmPowerApplet(QWidget* parent) : CanonApplet(parent)
{
    m_faultBlinkTimer.setInterval(500);
    connect(&m_faultBlinkTimer, &QTimer::timeout, this, [this]() {
        m_faultBlink = !m_faultBlink;
        updateFaultButton();
    });
    setObjectName(QStringLiteral("omPowerApplet"));
    // The existing applet-panel container owns visibility and closing.
    setCloseButtonVisible(false);
    ThemeManager::instance().applyStyleSheet(bodyWidget(), QStringLiteral(
        "QWidget#canonBody { background: transparent; }"
        "QLabel { color: {{color.canon.inkSoft}}; }"));
    auto* layout = new QVBoxLayout(bodyWidget());
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(3);
    layout->setAlignment(Qt::AlignTop);
    auto* heading = new QLabel(tr("OM POWER"), this);
    ThemeManager::instance().applyStyleSheet(heading, QStringLiteral("QLabel { color: {{color.text.primary}}; font-weight: bold; }"));
    layout->addWidget(heading);
    m_link = new QLabel(this);
    m_link->setAccessibleName(tr("TCP connection status"));
    layout->addWidget(m_link);
    m_radioSafety = new QLabel(this);
    m_radioSafety->setAccessibleName(tr("Radio safety status"));
    layout->addWidget(m_radioSafety);
    m_radioSafety->setFixedHeight(21);
    m_radioSafety->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setRadioSafety(QString(), 0);
    m_driveText = new QLabel(this);
    m_driveText->setAccessibleName(tr("Radio drive readout"));
    layout->addWidget(m_driveText);
    m_drive = new HGauge(0, 100, 101, QString(), QStringLiteral("W"),
        {{0, QStringLiteral("0")}, {50, QStringLiteral("50")}, {100, QStringLiteral("100")}}, this);
    m_drive->setWindowPeakEnabled(false);
    m_drive->setAccessibleName(tr("Radio forward drive power in watts"));
    m_driveStack = meterSlot(layout, m_drive, this);
    m_outputText = new QLabel(this);
    m_outputText->setAccessibleName(tr("Amplifier output readout"));
    layout->addWidget(m_outputText);
    // Raw counts are not watts and have no established warning thresholds.
    m_output = new HGauge(0, 127, 128, QString(), QString(),
        {{0, QStringLiteral("0")}, {32, QStringLiteral("32")}, {64, QStringLiteral("64")},
         {96, QStringLiteral("96")}, {127, QStringLiteral("127")}}, this);
    m_output->setAccessibleName(tr("Uncalibrated amplifier output, raw 0 to 127"));
    m_output->setWindowPeakEnabled(false);
    m_outputStack = meterSlot(layout, m_output, this);
    applyOutputScale();
    auto* stats = new QGridLayout;
    const QStringList statNames{tr("ACT"), tr("AVG"), tr("PEAK"), tr("MAX")};
    for (int i = 0; i < 4; ++i) {
        auto* name = new QLabel(statNames.at(i), this);
        name->setAlignment(Qt::AlignCenter);
        ThemeManager::instance().applyStyleSheet(name, QStringLiteral("QLabel { color: {{color.text.primary}}; font-weight: bold; }"));
        stats->addWidget(name, 0, i);
        m_stats[i] = new QLabel(QStringLiteral("--"), this);
        m_stats[i]->setAccessibleName(statNames.at(i) + tr(" output power"));
        m_stats[i]->setAlignment(Qt::AlignCenter);
        ThemeManager::instance().applyStyleSheet(m_stats[i], QStringLiteral(
            "QLabel { background: {{color.background.2}}; color: {{color.text.primary}}; border: 1px solid {{color.border.subtle}}; padding: 2px; font-weight: bold; }"));
        stats->addWidget(m_stats[i], 1, i);
        stats->setColumnStretch(i, 1);
    }
    layout->addLayout(stats);
    m_rawText = new QLabel(tr("RAW: -- / 127"), this);
    m_rawText->setAccessibleName(tr("Raw amplifier output"));
    ThemeManager::instance().applyStyleSheet(m_rawText, QStringLiteral("QLabel { color: {{color.text.primary}}; font-weight: bold; }"));
    layout->addWidget(m_rawText);
    m_sampleClock.start();
    m_mode = new QLabel(this);
    m_mode->setAccessibleName(tr("Amplifier mode"));
    m_fault = new QLabel(this);
    m_fault->setAccessibleName(tr("Amplifier fault status"));
    layout->addWidget(m_mode);
    layout->addWidget(m_fault);
    m_commandStatus = new QLabel(this);
    m_commandStatus->setAccessibleName(tr("Amplifier command status"));
    m_commandStatus->setWordWrap(true);
    layout->addWidget(m_commandStatus);
    m_commandStatus->hide();
    m_ackCommandButton = new QPushButton(tr("RECOVER / ACKNOWLEDGE COMMAND STATUS"), this);
    ThemeManager::instance().applyStyleSheet(m_ackCommandButton, outlinedButton(ampNeutralBtnStyle()));
    layout->addWidget(m_ackCommandButton);
    m_ackCommandButton->setEnabled(false);
    m_ackCommandButton->setAccessibleDescription(tr("No interrupted command ready for acknowledgement."));
    connect(m_ackCommandButton, &QPushButton::clicked, this, &OmPowerApplet::acknowledgeCommandRequested);
    for (auto* status : {m_link, m_mode, m_fault}) {
        status->setFixedHeight(21);
        status->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    auto* controls = new QGridLayout;
    const QStringList labels{tr("POWER ON"), tr("POWER OFF"), tr("STANDBY"), tr("OPERATE"), tr("RESET FAULT")};
    for (int i = 0; i < labels.size(); ++i) {
        auto* button = new QPushButton(labels.at(i), this);
        m_controls[i] = button;
        // A held click produces one request on release, never repeated writes.
        button->setAutoRepeat(false);
        connect(button, &QPushButton::clicked, this, [this, i]() { emit commandRequested(i); });
        button->setMinimumHeight(28);
        ThemeManager::instance().applyStyleSheet(button, commandButtonStyle(button, i, false));
        button->setEnabled(false);
        button->setAccessibleDescription(tr("Command blocked until radio, amplifier and session checks pass."));
        if (i < 2) {
            controls->addWidget(button, 0, i * 3, 1, 3);
        } else {
            controls->addWidget(button, 1, (i - 2) * 2, 1, 2);
        }
    }
    layout->addLayout(controls);
    auto* footer = new QHBoxLayout;
    m_linkButton = new QPushButton(tr("Connect"), this);
    m_linkButton->setEnabled(false);
    connect(m_linkButton, &QPushButton::clicked, this, &OmPowerApplet::connectionToggleRequested);
    m_linkButton->setAccessibleDescription(tr("Configure the amplifier endpoint in Peripherals first."));
    ThemeManager::instance().applyStyleSheet(m_linkButton, outlinedButton(ampNeutralBtnStyle()));
    footer->addWidget(m_linkButton);
    auto* reset = new QPushButton(tr("Reset peak"), this);
    reset->setAccessibleDescription(tr("Clear local output statistics; sends no amplifier command."));
    ThemeManager::instance().applyStyleSheet(reset, outlinedButton(ampNeutralBtnStyle()));
    connect(reset, &QPushButton::clicked, this, [this] {
        m_statistics.reset();
        refreshStatistics();
    });
    footer->addWidget(reset);
    auto* settings = new QPushButton(tr("Settings"), this);
    ThemeManager::instance().applyStyleSheet(settings, outlinedButton(ampNeutralBtnStyle()));
    footer->addWidget(settings);
    layout->addLayout(footer);
    connect(settings, &QPushButton::clicked, this, &OmPowerApplet::showMeterSettings);
    setSnapshot(false, {}, {}, false, false);
    setDrivePower({});
    auto* statisticsTimer = new QTimer(this);
    connect(statisticsTimer, &QTimer::timeout, this, &OmPowerApplet::refreshStatistics);
    statisticsTimer->start(250);
}

void OmPowerApplet::setSnapshot(bool connected, std::optional<int> raw,
                                std::optional<OmPower::EventKind> mode,
                                bool modeFresh, bool faultLatched)
{
    m_link->setText(connected ? tr("TCP ONLINE") : tr("TCP OFFLINE"));
    m_linkButton->setText(connected ? tr("Disconnect") : tr("Connect"));
    ThemeManager::instance().applyStyleSheet(m_link, connected ? statusPill(AmpPillState::OperateRx) : QStringLiteral("QLabel { color: {{color.accent.offline}}; border: 1px solid {{color.border.subtle}}; padding: 2px 6px; }"));
    const bool valid = connected && raw && *raw >= 0 && *raw <= 127;
    m_liveRaw = valid ? raw : std::nullopt;
    renderOutput(m_liveRaw);
    m_rawText->setText(m_liveRaw ? tr("RAW: %1 / 127").arg(*m_liveRaw) : tr("RAW: -- / 127"));
    if (!m_liveRaw) {
        m_statistics.clearWindow();
    }
    refreshStatistics();
    QString text = tr("UNKNOWN");
    if (connected && mode) {
        text = modeText(*mode);
        if (!modeFresh) {
            text = tr("%1 (last known)").arg(text);
        }
    }
    m_mode->setText(text);
    // Do not infer radio RX/TX or display a stale mode as live green.
    // A fresh reported OPERATE is a mode, not proof of radio RX or TX.
    const bool liveOperate = connected && modeFresh && mode == OmPower::EventKind::Operate && !faultLatched;
    const bool liveStandby = connected && modeFresh && mode == OmPower::EventKind::StandbyReady && !faultLatched;
    auto& theme = ThemeManager::instance();
    const QString standbyLabel = QStringLiteral("QLabel { background: {{color.accessory.key.standby.background}}; color: {{color.accessory.key.standby.foreground}}; border: 1px solid {{color.accessory.key.standby.foreground}}; border-radius: 3px; padding: 2px 6px; font-weight: bold; }");
    const bool liveFault = connected && modeFresh && mode == OmPower::EventKind::FatalFault;
    theme.applyStyleSheet(m_mode, liveOperate ? statusPill(AmpPillState::OperateRx)
        : liveStandby ? standbyLabel : statusPill(liveFault ? AmpPillState::OperateTx : AmpPillState::Neutral));
    // Highlight confirmed telemetry, never the last clicked command.
    const bool liveOn = connected && modeFresh && mode.has_value();
    theme.applyStyleSheet(m_controls[0], commandButtonStyle(m_controls[0], 0, liveOn));
    // The protocol does not confirm physical OFF; never infer it from silence.
    theme.applyStyleSheet(m_controls[1], commandButtonStyle(m_controls[1], 1, false));
    theme.applyStyleSheet(m_controls[2], commandButtonStyle(m_controls[2], 2, liveStandby));
    theme.applyStyleSheet(m_controls[3], commandButtonStyle(m_controls[3], 3, liveOperate));
    if (m_faultLatched != faultLatched) {
        m_faultLatched = faultLatched;
        m_faultBlink = faultLatched;
        if (faultLatched) {
            m_faultBlinkTimer.start();
        } else {
            m_faultBlinkTimer.stop();
        }
        updateFaultButton();
    }
    m_fault->setText(faultLatched ? tr("FAULT LATCHED") : tr("No latched fault reported"));
    theme.applyStyleSheet(m_fault, statusPill(faultLatched ? AmpPillState::OperateTx : AmpPillState::Neutral));
}

void OmPowerApplet::setCommandAcknowledgement(bool visible, bool enabled)
{
    m_ackCommandButton->setAccessibleDescription(visible && enabled
        ? tr("Acknowledge only after independently checking the amplifier state.")
        : tr("No interrupted command ready for acknowledgement."));
    m_ackCommandButton->setVisible(visible);
    m_ackCommandButton->setEnabled(visible && enabled);
}

void OmPowerApplet::setCommandStatus(const QString& text, bool timedOut)
{
    m_commandStatus->setText(text);
    ThemeManager::instance().applyStyleSheet(m_commandStatus, timedOut ? statusPill(AmpPillState::OperateTx) : QStringLiteral("QLabel { background: {{color.background.warning}}; color: {{color.accent.warning}}; border: 1px solid {{color.accent.warning}}; border-radius: 3px; font-size: 9px; font-weight: bold; padding: 2px 6px; }"));
    m_commandStatus->setVisible(!text.isEmpty());
}

void OmPowerApplet::setRadioSafety(const QString& text, int state)
{
    m_radioSafety->setText(tr("RADIO: %1").arg(text));
    m_radioSafety->setVisible(!text.isEmpty());
    auto& theme = ThemeManager::instance();
    if (state == 1) {
        theme.applyStyleSheet(m_radioSafety, statusPill(AmpPillState::OperateRx));
    } else if (state == 2) {
        theme.applyStyleSheet(m_radioSafety, statusPill(AmpPillState::OperateTx));
    } else {
        theme.applyStyleSheet(m_radioSafety, QStringLiteral("QLabel { background: {{color.background.2}}; color: {{color.accent.warning}}; border: 1px solid {{color.accent.warning}}; border-radius: 3px; padding: 2px 6px; font-weight: bold; }"));
    }
}

void OmPowerApplet::setConnectionControl(bool configured, bool connected, bool requested)
{
    m_linkButton->setEnabled(configured || connected || requested);
    m_linkButton->setText(connected ? tr("Disconnect") : requested ? tr("Cancel") : tr("Connect"));
    m_linkButton->setToolTip(tr("Manage TCP connection only. Does not switch amplifier power."));
    m_linkButton->setAccessibleDescription(configured || connected || requested
        ? tr("Manage TCP connection only. Does not switch amplifier power.")
        : tr("Configure the amplifier endpoint in Peripherals first."));
}

void OmPowerApplet::setCommandEnabled(int commandIndex, bool enabled)
{
    if (commandIndex < 0 || commandIndex >= static_cast<int>(m_controls.size())) {
        return;
    }
    auto* button = m_controls[commandIndex];
    button->setEnabled(enabled);
    m_controls[commandIndex]->setAccessibleDescription(enabled
        ? tr("Command available. Click to send a request subject to current checks.")
        : tr("Command blocked by current radio, amplifier or session checks."));
}

void OmPowerApplet::updateFaultButton()
{
    ThemeManager::instance().applyStyleSheet(m_controls[4],
        commandButtonStyle(m_controls[4], 4, m_faultLatched, m_faultBlink));
}

QString OmPowerApplet::meterConfiguration() const
{
    return OmPowerMeterConfiguration::encode({m_amplifierModel, m_avgWindowMs,
        m_peakWindowMs, m_points3500, m_points2500});
}

bool OmPowerApplet::restoreMeterConfiguration(const QString& json)
{
    if (json.isEmpty()) return true;
    const auto c = OmPowerMeterConfiguration::decode(json);
    if (!c) { m_meterConfigWritable = false; return false; }
    m_amplifierModel = c->model; m_avgWindowMs = c->avgMs; m_peakWindowMs = c->peakMs;
    m_points3500 = c->points3500; m_points2500 = c->points2500;
    m_statistics.reset(); applyOutputScale(); renderOutput(m_liveRaw); refreshStatistics();
    return true;
}

void OmPowerApplet::reportMeterConfigurationSaveFailure()
{
    QMessageBox::warning(this, tr("OM Power"),
        tr("Meter settings are active for this session, but could not be verified in the settings database. They may not survive a restart. Check the settings store and apply again."));
}

void OmPowerApplet::showMeterSettings()
{
    if (!m_meterConfigWritable) {
        QMessageBox::warning(this, tr("OM Power"), tr("Stored meter settings are invalid or newer than supported. Existing data was preserved. Repair the OmPowerMeterConfiguration setting before editing."));
        return;
    }
    QDialog dialog(this);
    dialog.setWindowTitle(tr("OM Power - Meter settings and calibration"));
    dialog.resize(720, 730);
    ThemeManager::instance().applyStyleSheet(&dialog, QStringLiteral(
        "QDialog { background: {{color.background.2}}; color: {{color.text.primary}}; }"
        "QLabel { color: {{color.text.primary}}; font-size: 13px; }"
        "QComboBox, QDoubleSpinBox, QLineEdit, QPushButton { background: {{color.background.1}}; color: {{color.text.primary}}; border: 1px solid {{color.border.subtle}}; border-radius: 3px; padding: 5px; font-size: 13px; }"
        "QComboBox QAbstractItemView { background: {{color.background.2}}; color: {{color.text.primary}}; selection-background-color: {{color.background.1}}; selection-color: {{color.text.primary}}; }"
        "QPushButton:hover, QPushButton:focus, QComboBox:focus, QDoubleSpinBox:focus, QLineEdit:focus { border: 1px solid {{color.text.primary}}; }"
        "QTabWidget::pane { border: 1px solid {{color.border.subtle}}; }"
        "QTabBar::tab { background: {{color.background.1}}; color: {{color.text.primary}}; padding: 7px 18px; border: 1px solid {{color.border.subtle}}; font-size: 13px; }"
        "QTabBar::tab:selected { background: {{color.background.2}}; font-weight: bold; border-bottom: 2px solid {{color.text.primary}}; }"
        "QTableWidget { background: {{color.background.1}}; alternate-background-color: {{color.background.2}}; color: {{color.text.primary}}; gridline-color: {{color.border.subtle}}; border: 0; font-size: 15px; font-weight: 600; }"
        "QTableWidget::item:selected { background: {{color.background.2}}; color: {{color.text.primary}}; border: 1px solid {{color.text.primary}}; }"
        "QHeaderView::section { background: {{color.background.2}}; color: {{color.text.primary}}; border: 1px solid {{color.border.subtle}}; padding: 4px; font-weight: bold; }"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    layout->addLayout(form);
    auto* model = new QComboBox(&dialog);
    model->addItem(tr("OM3500A"),3500); model->addItem(tr("OM2500A"),2500);
    model->setCurrentIndex(m_amplifierModel==3500?0:1);
    form->addRow(tr("Amplifier model"),model);
    auto* avg=new QDoubleSpinBox(&dialog); auto* peak=new QDoubleSpinBox(&dialog);
    for (auto* spin : {avg,peak}) { spin->setRange(0.5,10.0); spin->setDecimals(1); spin->setSingleStep(0.5); spin->setSuffix(tr(" s")); }
    avg->setValue(m_avgWindowMs/1000.0); peak->setValue(m_peakWindowMs/1000.0);
    form->addRow(tr("AVG time"),avg); form->addRow(tr("PEAK time"),peak);
    auto* readings=new QGridLayout; layout->addLayout(readings);
    std::array<QLabel*,3> live{};
    const QStringList labels{tr("RAW"),tr("LINEAR (estimate)"),tr("DRAFT CALIBRATION")};
    for(int i=0;i<3;++i) {
        auto* label=new QLabel(labels.at(i),&dialog);
        label->setAlignment(Qt::AlignCenter); readings->addWidget(label,0,i);
        live[i]=new QLabel(tr("--"),&dialog);
        live[i]->setAlignment(Qt::AlignCenter);
        live[i]->setWordWrap(true);
        live[i]->setAccessibleName(labels.at(i));
        ThemeManager::instance().applyStyleSheet(live[i],QStringLiteral(
            "QLabel { color: {{color.text.primary}}; background: {{color.background.1}}; border: 1px solid {{color.border.subtle}}; padding: 5px; font-size: 17px; font-weight: bold; }"));
        readings->addWidget(live[i],1,i); readings->setColumnStretch(i,1);
    }
    auto* info=new QLabel(tr("Display only. Linear estimate assumes rated power at RAW 127. OM2500A has no measured default curve. Blank table = RAW only. Extrapolation above last point is estimated."), &dialog);
    info->setWordWrap(true); layout->addWidget(info);
    auto* tabs=new QTabWidget(&dialog); layout->addWidget(tabs);
    std::array<QTableWidget*,2> tables{};
    // Keep column-major order; 14 rows show all 27 default points.
    auto fill=[](QTableWidget* table,const OmPowerCalibration::Points& points,int requestedRows=14) {
        const int rows=qBound(14,qMax(requestedRows,(int(points.size())+1)/2),64);
        table->clearContents(); table->setRowCount(rows);
        for (int i=0;i<int(points.size());++i) {
            auto* raw=new QTableWidgetItem(QString::number(points[i].first));
            auto* watts=new QTableWidgetItem(QString::number(points[i].second));
            raw->setTextAlignment(Qt::AlignCenter); watts->setTextAlignment(Qt::AlignCenter);
            table->setItem(i%rows,2*(i/rows),raw);
            table->setItem(i%rows,2*(i/rows)+1,watts);
        }
        table->scrollToTop();
    };
    auto read=[](QTableWidget* table,OmPowerCalibration::Points& points) {
        points.clear();
        const int rows=table->rowCount();
        for(int i=0;i<2*rows;++i) {
            auto cell=[&](int col) { auto* item=table->item(i%rows,2*(i/rows)+col); return item?item->text().trimmed():QString(); };
            const auto a=cell(0),b=cell(1);
            if(a.isEmpty() && b.isEmpty()) continue;
            bool okA=false,okB=false; const int raw=a.toInt(&okA), watts=b.toInt(&okB);
            if(!okA||!okB) return false;
            points.emplace_back(raw,watts);
        }
        return OmPowerCalibration::valid(points);
    };
    for (int i=0;i<2;++i) {
        auto* table=new QTableWidget(14,4,tabs); tables[i]=table;
        table->setHorizontalHeaderLabels({tr("RAW"),tr("Power (W)"),tr("RAW"),tr("Power (W)")});
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        table->verticalHeader()->hide();
        table->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
        table->verticalHeader()->setDefaultSectionSize(25);
        table->setAlternatingRowColors(true); table->setFrameShape(QFrame::NoFrame);
        table->setMinimumHeight(14*25+table->horizontalHeader()->sizeHint().height()+8);
        fill(table,i==0?m_points3500:m_points2500);
        tabs->addTab(table,i==0?tr("OM3500A"):tr("OM2500A"));
    }
    tabs->setCurrentIndex(model->currentIndex());
    auto* actions=new QHBoxLayout; layout->addLayout(actions);
    auto* restore=new QPushButton(tr("Restore defaults"),&dialog); actions->addWidget(restore);
    auto* importCsv=new QPushButton(tr("Import CSV"),&dialog); actions->addWidget(importCsv);
    auto* exportCsv=new QPushButton(tr("Export CSV"),&dialog); actions->addWidget(exportCsv);
    auto* moreRows=new QPushButton(tr("Add rows"),&dialog); actions->addWidget(moreRows);
    moreRows->setAccessibleDescription(tr("Expand the selected draft table, preserving valid calibration points, up to 128 points."));
    auto invalid=[&] { QMessageBox::warning(&dialog,tr("Invalid calibration"),tr("Use integer pairs, starting at 0,0; RAW 0-127 strictly increasing, watts 0-10000 nondecreasing. At least two points or an empty table.")); };
    connect(moreRows,&QPushButton::clicked,&dialog,[&] {
        auto* table=tables[tabs->currentIndex()];
        if(table->rowCount()>=64) return;
        OmPowerCalibration::Points points;
        if(!read(table,points)) { invalid(); return; }
        fill(table,points,qMin(64,table->rowCount()+8));
    });
    connect(restore,&QPushButton::clicked,&dialog,[&] {
        const int i=tabs->currentIndex();
        if(QMessageBox::question(&dialog,tr("Restore defaults"),tr("Replace the selected model's draft table?"))==QMessageBox::Yes)
            fill(tables[i],OmPowerCalibration::defaults(i==0?3500:2500));
    });
    connect(importCsv,&QPushButton::clicked,&dialog,[&] {
        const int i=tabs->currentIndex();
        const auto path=QFileDialog::getOpenFileName(&dialog,tr("Import calibration"),QString(),tr("CSV files (*.csv)"));
        if(path.isEmpty()) return;
        QFile file(path);
        if(!file.open(QIODevice::ReadOnly) || file.size()>32768) { invalid(); return; }
        const QByteArray data=file.readAll();
        if(file.error()!=QFileDevice::NoError) { invalid(); return; }
        const auto points=OmPowerCalibration::parseCsv(
            std::string_view(data.constData(), static_cast<std::size_t>(data.size())), i==0?3500:2500);
        if(!points) {
            QMessageBox::warning(&dialog,tr("Invalid CSV"),
                tr("Invalid calibration data or model mismatch. Use a matching model header and integer pairs separated by commas or semicolons."));
            return;
        }
        fill(tables[i],*points);
    });
    connect(exportCsv,&QPushButton::clicked,&dialog,[&] {
        const int i=tabs->currentIndex(); OmPowerCalibration::Points points;
        if(!read(tables[i],points)) { invalid(); return; }
        const auto path=QFileDialog::getSaveFileName(&dialog,tr("Export calibration"),QString(),tr("CSV files (*.csv)"));
        if(path.isEmpty()) return;
        const auto csv=OmPowerCalibration::exportCsv(points,i==0?3500:2500);
        if(csv.empty()) { invalid(); return; }
        const QByteArray data(csv.data(), static_cast<int>(csv.size()));
        QSaveFile file(path);
        if(!file.open(QIODevice::WriteOnly)||file.write(data)!=data.size()||!file.commit())
            QMessageBox::warning(&dialog,tr("Export failed"),file.errorString());
    });
    auto updateLive=[&] {
        if(!m_liveRaw) { for(auto* value:live) value->setText(tr("--")); return; }
        const int i=tabs->currentIndex(); const int rated=i==0?3500:2500;
        OmPowerCalibration::Points points;
        const auto r=read(tables[i],points)?OmPowerCalibration::convert(*m_liveRaw,points):std::nullopt;
        live[0]->setText(QString::number(*m_liveRaw));
        live[1]->setText(tr("~%1 W").arg(int(std::lround(*m_liveRaw*rated/127.0))));
        live[2]->setText(tr("OM%1A: %2").arg(rated)
            .arg(r?tr("~%1 W%2").arg(r->watts).arg(r->extrapolated?tr(" (extrapolated)"):QString()):tr("--")));
    };
    QTimer timer(&dialog); connect(&timer,&QTimer::timeout,&dialog,updateLive); timer.start(200); updateLive();
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel,&dialog); layout->addWidget(buttons);
    connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    connect(buttons,&QDialogButtonBox::accepted,&dialog,[&] {
        OmPowerCalibration::Points a,b;
        if(!read(tables[0],a)||!read(tables[1],b)) { invalid(); return; }
        const int selected=model->currentData().toInt();
        const bool changed=selected!=m_amplifierModel || (selected==3500?a!=m_points3500:b!=m_points2500);
        m_amplifierModel=selected; m_points3500=a; m_points2500=b;
        m_avgWindowMs=int(std::lround(avg->value()*1000)); m_peakWindowMs=int(std::lround(peak->value()*1000));
        if(changed) { m_statistics.reset(); applyOutputScale(); renderOutput(m_liveRaw); }
        refreshStatistics(); emit meterConfigurationChanged(); dialog.accept();
    });
    dialog.exec();
}

void OmPowerApplet::recordPowerSample(int raw)
{
    const auto reading = OmPowerCalibration::convert(raw, activePoints());
    if (reading) {
        m_statistics.record(m_sampleClock.elapsed(), reading->watts, reading->extrapolated);
    }
}

void OmPowerApplet::refreshStatistics()
{
    const auto values = m_statistics.values(m_sampleClock.elapsed(), m_avgWindowMs, m_peakWindowMs);
    const auto format = [](const std::optional<OmPowerStatistics::Value>& v) {
        return v ? QStringLiteral("~%1 W%2").arg(v->watts).arg(v->extrapolated ? QStringLiteral("*") : QString()) : QStringLiteral("--");
    };
    for (int i = 0; i < 4; ++i) {
        const auto text = format(values[i]);
        m_stats[i]->setToolTip(tr("Sample-based output; not RF PEP. * indicates extrapolation beyond measured calibration points."));
        if (m_stats[i]->text() != text) {
            m_stats[i]->setText(text);
        }
    }
    if (m_liveRaw && values[2] && values[2]->watts > 0) {
        m_output->setPeakValue(float(values[2]->watts));
    } else {
        m_output->clearPeak();
    }
}

void OmPowerApplet::applyOutputScale()
{
    m_output->clearPeak();
    m_output->setValueImmediate(0);
    m_output->setTickLabelCollisionAvoidanceEnabled(true);
    if (!activePoints().empty()) {
        QVector<HGauge::Tick> ticks;
        for (int w = 0; w <= m_amplifierModel; w += 500) {
            ticks.append({float(w), QString::number(w)});
        }
        m_output->setUnit(QStringLiteral("W"));
        m_output->setRange(0, m_amplifierModel, m_amplifierModel-500, ticks, m_amplifierModel-1000);
        m_output->setCautionColor(ThemeManager::instance().color(this, QStringLiteral("color.accent.warning")));
        m_output->setSegmentCount(m_amplifierModel/100);
        m_output->setAccessibleName(tr("Estimated amplifier output in watts, active calibration"));
    } else {
        m_output->setUnit(QString());
        m_output->setRange(0, 127, 128, {{0, QStringLiteral("0")}, {32, QStringLiteral("32")},
            {64, QStringLiteral("64")}, {96, QStringLiteral("96")}, {127, QStringLiteral("127")}});
        m_output->setSegmentCount(0);
        m_output->setAccessibleName(tr("Uncalibrated amplifier output, raw 0 to 127"));
    }
}

void OmPowerApplet::renderOutput(std::optional<int> raw)
{
    if (!raw) {
        m_outputText->setText(tr("OUTPUT: -- (unavailable)"));
        m_output->clearPeak();
        m_output->setValueImmediate(0);
        m_outputStack->setCurrentIndex(1);
        return;
    }
    const auto reading = OmPowerCalibration::convert(*raw, activePoints());
    if (reading) {
        QString label = reading->extrapolated
            ? tr("OUTPUT: ~%1 W (extrapolated)").arg(reading->watts)
            : tr("OUTPUT: ~%1 W (calibrated)").arg(reading->watts);
        if (reading->watts > m_amplifierModel) {
            label += tr(" - OVER RANGE");
        }
        m_outputText->setText(label);
        m_output->setValue(float(reading->watts));
    } else {
        m_outputText->setText(tr("OUTPUT RAW: %1 / 127 (uncalibrated)").arg(*raw));
        m_output->setValue(float(*raw));
    }
    m_output->setToolTip(tr("RAW: %1 / 127. Display only; not a protection threshold.").arg(*raw));
    m_outputStack->setCurrentIndex(0);
}

void OmPowerApplet::setDrivePower(std::optional<double> watts)
{
    const bool valid = watts && std::isfinite(*watts) && *watts >= 0;
    m_driveText->setText(valid ? tr("DRIVE: %1 W").arg(*watts, 0, 'f', 1) : tr("DRIVE: -- (unavailable)"));
    if (valid) {
        m_drive->setValue(float(std::min(*watts, 100.0)));
    } else {
        m_drive->clearPeak();
        m_drive->setValueImmediate(0);
    }
    m_driveStack->setCurrentIndex(valid ? 0 : 1);
}
} // namespace AetherSDR
