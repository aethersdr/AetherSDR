#include "TunerGeniusSetupDialog.h"

#include "CanonMessageBox.h"
#include "FramelessResizer.h"
#include "GeniusSetup.h"
#include "core/PeripheralAuthCodeValidation.h"
#include "core/TgxlConnection.h"
#include "core/ThemeManager.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHostAddress>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QStyle>
#include <QTabBar>
#include <QTabWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace AetherSDR {

using GeniusSetup::selectData;
using GeniusSetup::shownName;

namespace {

constexpr int kNameLength = 32;      // the protocol gives no limit; the read-back shows a cut
constexpr int kMaxBacklight = 128;
constexpr int kProbeIntervalMs = 8000; // an answer sooner may precede the restart
constexpr int kProbes = 8;

QString flag(bool on)
{
    return on ? QStringLiteral("1") : QStringLiteral("0");
}

bool isSet(const TunerGeniusSetupDialog::Fields& fields, const char* field)
{
    return fields.value(QLatin1String(field)) == QLatin1String("1");
}

QString portKey(const char* object, size_t index)
{
    return QStringLiteral("%1 %2").arg(QLatin1String(object)).arg(index + 1);
}

QString portName(size_t index)
{
    return index == 0 ? TunerGeniusSetupDialog::tr("Port A") : TunerGeniusSetupDialog::tr("Port B");
}

// The same CI-V address, however it is written: "5" and "05", "9a" and "9A".
bool sameCiv(const QString& a, const QString& b)
{
    bool aOk = false;
    bool bOk = false;
    const uint aValue = a.toUInt(&aOk, 16);
    const uint bValue = b.toUInt(&bOk, 16);
    return a == b || (aOk && bOk && aValue == bValue);
}

// Dim or enable a control; the reason also reaches a screen reader.
void setAvailable(QWidget* widget, bool available, const QString& why)
{
    widget->setEnabled(available);
    widget->setAccessibleDescription(available ? QString() : why);
    widget->setToolTip(widget->accessibleDescription());
}

} // namespace

void TunerGeniusSetupDialog::open(TgxlConnection* tuner, QWidget* owner)
{
    auto* window = owner->findChild<TunerGeniusSetupDialog*>(QString(), Qt::FindDirectChildrenOnly);
    if (!window) {
        window = new TunerGeniusSetupDialog(tuner, owner);
    }
    window->m_closeWhenDone = false; // asked for again while it waited to close
    window->showAndActivate();
}

void TunerGeniusSetupDialog::updateOpener(QPushButton* button, bool connected)
{
    const QString why = connected
        ? tr("FlexRadio, CAT / CI-V, display and network settings")
        : tr("Connect directly to the Tuner Genius XL to change its settings.");
    button->setEnabled(connected);
    button->setToolTip(why);
    button->setAccessibleDescription(why);
}

TunerGeniusSetupDialog::TunerGeniusSetupDialog(TgxlConnection* tuner, QWidget* parent)
    : CanonWindow(tr("Tuner Genius XL Setup"), parent)
    , m_tuner(tuner)
{
    setObjectName(QStringLiteral("tunerGeniusSetupDialog"));
    setAttribute(Qt::WA_DeleteOnClose);
    setModal(false);
    setReturnClicksDefault(false);
    setGeometryKey(QStringLiteral("TunerGeniusSetupGeometry"));
    theme::setContainer(this, QStringLiteral("canon/tunerGeniusSetup"));
    setMinimumSize(720, 520);
    resize(820, 560);
    FramelessResizer::install(this);
    applyCanonSheet(bodyWidget(), [] {
        return GeniusSetup::styleSheet() + canonSpinArrowRules()
             + QStringLiteral("QLineEdit:disabled, QComboBox:disabled, QSpinBox:disabled {"
                              " color: {{color.button.foreground.disabled}}; }");
    });

    auto* root = new QVBoxLayout(bodyWidget());
    root->setContentsMargins(14, 12, 14, 14);
    root->setSpacing(8);
    root->addWidget(makeCanonHeader(tr("Tuner Genius XL Setup")));

    m_tabs = new QTabWidget;
    m_tabs->setObjectName(QStringLiteral("tgSetupTabs"));
    m_tabs->tabBar()->setObjectName(QStringLiteral("tgSetupTabBar"));
    m_tabs->tabBar()->setAccessibleName(tr("Tuner Genius XL settings pages"));
    m_tabs->addTab(buildFlexTab(), tr("FlexRadio"));
    m_tabs->addTab(buildCatTab(), tr("CAT / CI-V"));
    m_tabs->addTab(buildDeviceTab(), tr("Device"));
    root->addWidget(m_tabs, 1);

    auto* footer = new QHBoxLayout;
    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("tgSetupStatus"));
    m_status->setWordWrap(true);
    m_status->setTextFormat(Qt::PlainText); // it can name fields the tuner reported
    footer->addWidget(m_status, 1);
    m_reload = new QPushButton(tr("Reload"));
    m_reload->setObjectName(QStringLiteral("tgSetupReload"));
    m_reload->setAccessibleDescription(
        tr("Read the settings from the tuner again. Changes not applied are lost."));
    m_reload->setToolTip(m_reload->accessibleDescription());
    footer->addWidget(m_reload);
    m_apply = new QPushButton(tr("Apply"));
    m_apply->setObjectName(QStringLiteral("tgSetupApply"));
    footer->addWidget(m_apply);
    root->addLayout(footer);

    m_probe.setParent(this);
    m_probe.setObjectName(QStringLiteral("tgSetupProbe"));
    m_probe.setInterval(kProbeIntervalMs);
    connect(&m_probe, &QTimer::timeout, this, &TunerGeniusSetupDialog::probeRestart);
    connect(m_reload, &QPushButton::clicked, this, [this]() { reload(); });
    connect(m_apply, &QPushButton::clicked, this, &TunerGeniusSetupDialog::apply);

    if (m_tuner) {
        connect(m_tuner, &TgxlConnection::connected, this, [this]() {
            ++m_link;
            reload();
        });
        connect(m_tuner, &TgxlConnection::disconnected, this, &TunerGeniusSetupDialog::linkLost);
        connect(m_tuner, &TgxlConnection::stateUpdated, this, &TunerGeniusSetupDialog::noteTuning);
        connect(m_tuner, &TgxlConnection::statusUpdated, this, &TunerGeniusSetupDialog::noteTuning);
    }
    ModemChrome::insetSpinText(bodyWidget(), 8);
    m_populating = false;
    reload();
}

// ── Protocol ────────────────────────────────────────────────────────────────

QPair<QString, TunerGeniusSetupDialog::Fields>
TunerGeniusSetupDialog::parseRecord(const QString& line)
{
    const QStringList words = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (words.isEmpty() || words.first().contains(QLatin1Char('='))) {
        return {};
    }
    Fields fields;
    for (const QString& word : words.sliced(1)) {
        const qsizetype equals = word.indexOf(QLatin1Char('='));
        if (equals > 0) {
            fields.insert(word.left(equals), word.mid(equals + 1));
        }
    }
    QString key = words.first();
    if (const QString channel = fields.take(QStringLiteral("ch")); !channel.isEmpty()) {
        key += QLatin1Char(' ') + channel;
    }
    return {key, fields};
}

QString TunerGeniusSetupDialog::setCommand(const QString& key, const Fields& current,
                                           const Fields& wanted)
{
    QStringList changed;
    QStringList whole;
    for (auto it = wanted.cbegin(); it != wanted.cend(); ++it) {
        const QString assignment = it.key() + QLatin1Char('=') + it.value();
        whole.append(assignment);
        if (!current.contains(it.key()) || current.value(it.key()) != it.value()) {
            changed.append(assignment);
        }
    }
    if (changed.isEmpty()) {
        return {};
    }
    // 4O3A shows `setup` and `ifconf` sent whole, and the per-port records with
    // only some fields.
    const QString object = key.section(QLatin1Char(' '), 0, 0);
    const QString channel = key.section(QLatin1Char(' '), 1, 1);
    return channel.isEmpty()
        ? QStringLiteral("%1 set %2").arg(object, whole.join(QLatin1Char(' ')))
        : QStringLiteral("%1 set ch=%2 %3").arg(object, channel, changed.join(QLatin1Char(' ')));
}

QString TunerGeniusSetupDialog::errorText(int code)
{
    switch (code) {
    case TgxlConnection::kConfigNoReply:  return tr("no reply");
    case TgxlConnection::kConfigBadReply: return tr("unreadable reply");
    default:                              return tr("error 0x%1").arg(code, 0, 16);
    }
}

void TunerGeniusSetupDialog::reload(const QString& doneMessage)
{
    if (m_busy) {
        return;
    }
    m_probe.stop();
    if (!m_tuner || !m_tuner->isConnected()) {
        m_loaded = false;
        setStatus(tr("Connect directly to a Tuner Genius XL to see its settings."), true);
        updateState();
        return;
    }
    m_busy = true;
    m_device.clear();
    m_radios.clear();
    m_unread.clear();
    setStatus(tr("Reading settings…"));
    updateState();
    // `info` goes first: its reply says whether there is a Port B to read.
    readNext({{QStringLiteral("info"), false},
              {QStringLiteral("setup read"), false},
              {QStringLiteral("ifconf read"), false},
              {QStringLiteral("flexradio get ch=1"), false},
              {QStringLiteral("catradio get ch=1"), false},
              {QStringLiteral("flexradio list"), true}},
             doneMessage);
}

void TunerGeniusSetupDialog::readNext(QList<QPair<QString, bool>> remaining,
                                      const QString& doneMessage)
{
    if (!m_busy || !m_tuner) {
        return; // the link dropped
    }
    if (remaining.isEmpty()) {
        finishReading(doneMessage);
        return;
    }
    const auto [command, list] = remaining.takeFirst();
    m_tuner->requestConfig(command, list, this,
        [this, command = command, remaining, doneMessage, link = m_link](
            int code, const QStringList& lines) mutable {
            if (linkChanged(link)) {
                return;
            }
            const auto [key, fields] = parseRecord(lines.value(0));
            // The record the command names: "flexradio get ch=1" -> "flexradio 1".
            const QString asked = command.section(QLatin1Char(' '), 0, 0)
                + (command.contains(QLatin1String("ch="))
                       ? QLatin1Char(' ') + command.section(QLatin1Char('='), 1) : QString());
            if (command == QLatin1String("flexradio list")) {
                for (const QString& line : lines) {
                    m_radios.append(parseRecord(line).second);
                }
            } else if (code == 0 && key == asked) {
                m_device.insert(key, fields);
            } else if (code == 0) {
                code = TgxlConnection::kConfigBadReply;
            }
            if (code != 0) {
                m_unread.append(QStringLiteral("%1 (%2)").arg(command, errorText(code)));
            }
            // Only Port A works on the 1x3 model.
            if (command == QLatin1String("info") && !isSet(fields, "3way")) {
                remaining.append({QStringLiteral("flexradio get ch=2"), false});
                remaining.append({QStringLiteral("catradio get ch=2"), false});
            }
            readNext(remaining, doneMessage);
        });
}

QStringList TunerGeniusSetupDialog::settingsNotKept() const
{
    QStringList notKept;
    for (auto it = m_expected.cbegin(); it != m_expected.cend(); ++it) {
        if (!m_device.contains(it.key())) {
            continue; // reported as unread instead
        }
        const Fields now = m_device.value(it.key());
        for (auto field = it->cbegin(); field != it->cend(); ++field) {
            const QString value = now.value(field.key());
            const bool same = field.key() == QLatin1String("civ")
                ? sameCiv(value, field.value()) : value == field.value();
            if (!same) {
                notKept.append(it.key() + QLatin1Char(' ') + field.key());
            }
        }
    }
    return notKept;
}

void TunerGeniusSetupDialog::finishReading(const QString& doneMessage)
{
    m_busy = false;
    m_writing = false;
    m_loaded = true;
    m_restarting = false;
    const QString serial = m_device.value(QStringLiteral("info")).value(QStringLiteral("serial"));
    if (!serial.isEmpty() && serial != m_expectedSerial) {
        m_expected.clear(); // another tuner answered
    }
    populate();
    QStringList problems;
    if (std::exchange(m_failed, false)) {
        problems.append(doneMessage);
    }
    if (const QStringList notKept = settingsNotKept(); !notKept.isEmpty()) {
        problems.append(tr("The tuner did not keep: %1.").arg(notKept.join(QStringLiteral(", "))));
    }
    const bool applied = !m_expected.isEmpty();
    const bool restarted = m_link != m_saveLink;
    if (applied && !restarted) {
        m_unrestarted = m_expected; // checked again if the restart is still to come
    }
    m_expected.clear();
    if (!m_unread.isEmpty()) {
        problems.append(tr("Could not read: %1.").arg(m_unread.join(QStringLiteral(", "))));
    }
    if (!problems.isEmpty()) {
        setStatus(problems.join(QLatin1Char(' ')), true);
    } else {
        setStatus(applied ? (restarted ? tr("Settings saved and read back.")
                                       : tr("Settings saved and read back. The tuner has not restarted."))
                                + m_restartNote
                  : doneMessage.isEmpty() ? tr("Settings read from the tuner.") : doneMessage);
    }
    updateState();
    if (std::exchange(m_closeWhenDone, false) && problems.isEmpty()) {
        reject();
    }
}

bool TunerGeniusSetupDialog::linkChanged(quint64 link) const
{
    // A lost link answers what was outstanding first; linkLost() then reports it.
    return link != m_link || !m_busy || !m_tuner || !m_tuner->isConnected();
}

void TunerGeniusSetupDialog::linkLost()
{
    ++m_link;
    m_probe.stop();
    m_loaded = false;
    m_busy = false;
    m_failed = false;
    m_tuning = false;
    const bool writing = std::exchange(m_writing, false);
    if (const Records late = std::exchange(m_unrestarted, {});
        !late.isEmpty() && !writing && m_tuner && m_tuner->isRestartExpected()) {
        m_restarting = true;
        m_expected = late;
    }
    if (!m_restarting) {
        m_expected.clear();
    }
    setStatus(m_restarting ? tr("The tuner disconnected to restart. Its settings are read again when it "
                                "reconnects.") + m_restartNote
              : writing    ? tr("Tuner disconnected. The changes were not saved.")
                           : tr("Tuner disconnected."), !m_restarting);
    updateState();
    if (std::exchange(m_closeWhenDone, false) && m_restarting) {
        reject();
    }
}

void TunerGeniusSetupDialog::reject()
{
    if (m_writing) {
        m_closeWhenDone = true;
        setStatus(tr("Applying… This window closes when it is done."));
        return;
    }
    CanonWindow::reject();
}

// ── Pages ───────────────────────────────────────────────────────────────────

QWidget* TunerGeniusSetupDialog::buildFlexTab()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    auto* hint = new QLabel(tr("The tuner follows the frequency of the radio connected to each port. Choose "
                               "the antenna connector the cable is plugged into."));
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto* columns = new QHBoxLayout;
    layout->addLayout(columns);
    for (size_t index = 0; index < m_ports.size(); ++index) {
        PortWidgets& port = m_ports[index];
        const QString name = portName(index);
        const auto combo = [this, &name, index](const char* id, const QString& what) {
            auto* box = new QComboBox;
            box->setObjectName(QStringLiteral("tgSetupPort%1%2").arg(index + 1).arg(QLatin1String(id)));
            box->setAccessibleName(QStringLiteral("%1 %2").arg(name, what));
            connect(box, &QComboBox::currentIndexChanged, this, [this]() { updateState(); });
            return box;
        };
        port.flexGroup = new QGroupBox(name);
        auto* form = new QFormLayout(port.flexGroup);
        port.flexActive = new QCheckBox(tr("Follow a FlexRadio"));
        port.flexActive->setObjectName(QStringLiteral("tgSetupPort%1Flex").arg(index + 1));
        port.flexActive->setAccessibleName(tr("%1 follows a FlexRadio").arg(name));
        connect(port.flexActive, &QCheckBox::toggled, this, [this]() { updateState(); });
        port.radio = combo("Radio", tr("FlexRadio"));
        port.antenna = combo("RadioAntenna", tr("radio antenna connector"));
        port.ptt = combo("Ptt", tr("PTT source"));
        form->addRow(port.flexActive);
        form->addRow(tr("FlexRadio:"), port.radio);
        form->addRow(tr("Connected to:"), port.antenna);
        form->addRow(tr("PTT source:"), port.ptt);
        columns->addWidget(port.flexGroup, 1);
    }
    auto* pttHint = new QLabel(tr("LAN is the recommended PTT source for a FlexRadio. RCA needs a cable to the "
                                  "tuner's PTT input and at least 20 ms of TX delay in the radio."));
    pttHint->setWordWrap(true);
    layout->addWidget(pttHint);
    layout->addStretch();
    return page;
}

QWidget* TunerGeniusSetupDialog::buildCatTab()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    auto* hint = new QLabel(tr("For a radio that is not a FlexRadio, connected to the tuner's CAT or CI-V input. "
                               "CAT and CI-V take priority over a FlexRadio on the same port."));
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto* columns = new QHBoxLayout;
    layout->addLayout(columns);
    for (size_t index = 0; index < m_ports.size(); ++index) {
        PortWidgets& port = m_ports[index];
        const QString name = portName(index);
        const auto combo = [this, &name, index](const char* id, const QString& what) {
            auto* box = new QComboBox;
            box->setObjectName(QStringLiteral("tgSetupPort%1%2").arg(index + 1).arg(QLatin1String(id)));
            box->setAccessibleName(QStringLiteral("%1 %2").arg(name, what));
            connect(box, &QComboBox::currentIndexChanged, this, [this]() { updateState(); });
            return box;
        };
        port.catGroup = new QGroupBox(name);
        auto* form = new QFormLayout(port.catGroup);
        port.catActive = new QCheckBox(tr("Read the frequency from CAT or CI-V"));
        port.catActive->setObjectName(QStringLiteral("tgSetupPort%1Cat").arg(index + 1));
        port.catActive->setAccessibleName(tr("%1 reads the frequency from CAT or CI-V").arg(name));
        connect(port.catActive, &QCheckBox::toggled, this, [this]() { updateState(); });
        port.type = combo("Type", tr("radio type"));
        port.baud = combo("Baud", tr("baud rate"));
        port.control = combo("Control", tr("data, parity and stop bits"));
        port.civ = new QLineEdit;
        port.civ->setObjectName(QStringLiteral("tgSetupPort%1Civ").arg(index + 1));
        port.civ->setAccessibleName(tr("%1 CI-V address, hexadecimal").arg(name));
        port.civ->setMaxLength(2);
        connect(port.civ, &QLineEdit::textChanged, this, [this]() { updateState(); });
        form->addRow(port.catActive);
        form->addRow(tr("Radio type:"), port.type);
        form->addRow(tr("Baud rate:"), port.baud);
        form->addRow(tr("Format:"), port.control);
        form->addRow(tr("CI-V address (hex):"), port.civ);
        columns->addWidget(port.catGroup, 1);
    }
    layout->addStretch();
    return page;
}

QWidget* TunerGeniusSetupDialog::buildDeviceTab()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    m_info = new QLabel;
    m_info->setObjectName(QStringLiteral("tgSetupInfo"));
    m_info->setWordWrap(true);
    m_info->setTextFormat(Qt::PlainText); // text from the tuner
    layout->addWidget(m_info);

    const auto edit = [this](const char* id, const QString& name) {
        auto* line = new QLineEdit;
        line->setObjectName(QLatin1String(id));
        line->setAccessibleName(name);
        connect(line, &QLineEdit::textChanged, this, [this]() { updateState(); });
        return line;
    };
    const auto check = [this](const QString& id, const QString& text) {
        auto* box = new QCheckBox(text);
        box->setObjectName(id);
        connect(box, &QCheckBox::toggled, this, [this]() { updateState(); });
        return box;
    };

    auto* columns = new QHBoxLayout;
    auto* left = new QVBoxLayout;
    auto* general = new QGroupBox(tr("General"));
    auto* generalForm = new QFormLayout(general);
    m_name = edit("tgSetupName", tr("Device name"));
    m_name->setMaxLength(kNameLength);
    m_backlight = new QSpinBox;
    m_backlight->setObjectName(QStringLiteral("tgSetupBacklight"));
    m_backlight->setAccessibleName(tr("Front panel brightness, 1 to %1").arg(kMaxBacklight));
    m_backlight->setRange(1, kMaxBacklight);
    connect(m_backlight, &QSpinBox::valueChanged, this, [this]() { updateState(); });
    generalForm->addRow(tr("Name:"), m_name);
    generalForm->addRow(tr("Display brightness:"), m_backlight);
    left->addWidget(general);

    auto* ports = new QGroupBox(tr("Ports"));
    auto* portsLayout = new QVBoxLayout(ports);
    for (size_t index = 0; index < m_ports.size(); ++index) {
        PortWidgets& port = m_ports[index];
        const QString name = portName(index);
        port.rxBypass = check(QStringLiteral("tgSetupPort%1RxBypass").arg(index + 1),
                              tr("%1: bypass the tuner while receiving").arg(name));
        port.tunePtt = check(QStringLiteral("tgSetupPort%1TunePtt").arg(index + 1),
                             tr("%1: key PTT OUT while tuning").arg(name));
        portsLayout->addWidget(port.rxBypass);
        portsLayout->addWidget(port.tunePtt);
    }
    left->addWidget(ports);
    left->addStretch();
    columns->addLayout(left, 1);

    auto* network = new QGroupBox(tr("Network"));
    auto* networkForm = new QFormLayout(network);
    m_dhcp = check(QStringLiteral("tgSetupDhcp"), tr("Get the address automatically (DHCP)"));
    m_address = edit("tgSetupAddress", tr("IP address"));
    m_netmask = edit("tgSetupNetmask", tr("Network mask"));
    m_gateway = edit("tgSetupGateway", tr("Gateway"));
    m_code = edit("tgSetupAuthCode", tr("Remote access code"));
    m_code->setEchoMode(QLineEdit::Password);
    networkForm->addRow(m_dhcp);
    networkForm->addRow(tr("IP address:"), m_address);
    networkForm->addRow(tr("Network mask:"), m_netmask);
    networkForm->addRow(tr("Gateway:"), m_gateway);
    networkForm->addRow(tr("Remote access code:"), m_code);
    auto* right = new QVBoxLayout;
    right->addWidget(network);
    right->addStretch();
    columns->addLayout(right, 1);
    layout->addLayout(columns);

    auto* elsewhere = new QLabel(tr("Genius Integration, the Band Configurator, Screen Dim, the LAN page and "
                                    "firmware upgrades are in 4O3A's Windows utility."));
    elsewhere->setWordWrap(true);
    layout->addWidget(elsewhere);
    layout->addStretch();
    return page;
}

// ── Device state into the widgets ───────────────────────────────────────────

void TunerGeniusSetupDialog::populate()
{
    m_populating = true;
    const Fields info = m_device.value(QStringLiteral("info"));
    const bool oneByThree = isSet(info, "3way");
    m_info->setText(tr("Firmware %1 · Serial %2 · %3").arg(
        info.value(QStringLiteral("version")), info.value(QStringLiteral("serial")),
        oneByThree ? tr("1x3 model") : tr("SO2R model")));

    const Fields setup = m_device.value(QStringLiteral("setup"));
    for (size_t index = 0; index < m_ports.size(); ++index) {
        PortWidgets& port = m_ports[index];
        const Fields flex = m_device.value(portKey("flexradio", index));
        port.flexActive->setChecked(isSet(flex, "active"));
        port.radio->clear();
        port.radio->addItem(tr("None"), QString());
        for (const Fields& radio : std::as_const(m_radios)) {
            const QString serial = radio.value(QStringLiteral("serial"));
            port.radio->addItem(QStringLiteral("%1 (%2)").arg(
                                    shownName(radio.value(QStringLiteral("nickname"))), serial), serial);
        }
        selectData(port.radio, flex.value(QStringLiteral("serial")));
        port.antenna->clear();
        for (const char* connector : {"ANT1", "ANT2", "XVRT"}) {
            port.antenna->addItem(QLatin1String(connector), QLatin1String(connector));
        }
        selectData(port.antenna, flex.value(QStringLiteral("antenna")));
        port.ptt->clear();
        for (const char* source : {"LAN", "RCA"}) {
            port.ptt->addItem(QLatin1String(source), QLatin1String(source));
        }
        selectData(port.ptt, flex.value(QStringLiteral("source")));

        const Fields cat = m_device.value(portKey("catradio", index));
        port.catActive->setChecked(isSet(cat, "active"));
        port.type->clear();
        port.type->addItem(tr("None"), QStringLiteral("None"));
        for (const char* type : {"ICOM", "KENWOOD", "FT1000", "FTDX"}) {
            port.type->addItem(QLatin1String(type), QLatin1String(type));
        }
        selectData(port.type, cat.value(QStringLiteral("type")));
        port.baud->clear();
        for (const char* baud : {"1200", "2400", "4800", "9600", "19200", "38400", "57600", "115200"}) {
            port.baud->addItem(QLatin1String(baud), QLatin1String(baud));
        }
        selectData(port.baud, cat.value(QStringLiteral("baud")));
        port.control->clear();
        for (const char* control : {"8N1", "8N2", "9N1", "9N2", "8E1", "8E2", "8O1", "8O2"}) {
            port.control->addItem(QLatin1String(control), QLatin1String(control));
        }
        selectData(port.control, cat.value(QStringLiteral("control")));
        port.civ->setText(cat.value(QStringLiteral("civ")));

        const QString number = QString::number(index + 1);
        port.rxBypass->setChecked(setup.value(QStringLiteral("bypass") + number) == QLatin1String("1"));
        port.tunePtt->setChecked(setup.value(QStringLiteral("tuneptt") + number) == QLatin1String("1"));
        const bool present = index == 0 || !oneByThree;
        for (QWidget* widget : std::initializer_list<QWidget*>{port.flexGroup, port.catGroup,
                                                              port.rxBypass, port.tunePtt}) {
            widget->setVisible(present);
        }
    }

    m_name->setText(shownName(setup.value(QStringLiteral("nickname"))));
    m_backlight->setValue(setup.value(QStringLiteral("backlight")).toInt());
    m_code->setText(setup.value(QStringLiteral("code")));
    const Fields network = m_device.value(QStringLiteral("ifconf"));
    m_dhcp->setChecked(isSet(network, "dhcp"));
    m_address->setText(network.value(QStringLiteral("ip")));
    m_netmask->setText(network.value(QStringLiteral("netmask")));
    m_gateway->setText(network.value(QStringLiteral("gateway")));
    m_populating = false;
}

// ── Widgets into commands ───────────────────────────────────────────────────

TunerGeniusSetupDialog::Records TunerGeniusSetupDialog::wantedRecords(QString* error) const
{
    Records wanted;
    const auto fail = [error](const QString& text) {
        if (error && error->isEmpty()) {
            *error = text;
        }
    };
    if (const Fields stored = m_device.value(QStringLiteral("setup")); !stored.isEmpty()) {
        Fields fields;
        // Only what the tuner reported is sent back; dimming and other fields
        // that 4O3A has not documented are left alone.
        const auto put = [&fields, &stored](const QString& field, const QString& value) {
            if (stored.contains(field)) {
                fields.insert(field, value);
            }
        };
        const QString storedName = stored.value(QStringLiteral("nickname"));
        // An unedited name keeps its stored spelling.
        const QString name = m_name->text() == shownName(storedName)
            ? storedName : GeniusSetup::deviceName(m_name->text());
        if (name.isEmpty() && !storedName.isEmpty()) {
            fail(tr("Enter a name for the tuner."));
        }
        put(QStringLiteral("nickname"), name);
        const QString code = m_code->text();
        if (code != stored.value(QStringLiteral("code")) && !code.isEmpty()
            && (!validPeripheralAuthCode(code) || code.contains(QLatin1Char('=')))) {
            fail(tr("The remote access code cannot contain spaces, accents, | or =."));
        }
        put(QStringLiteral("code"), code);
        // A value outside the documented range stays until the box is changed.
        const QString storedLight = stored.value(QStringLiteral("backlight"));
        put(QStringLiteral("backlight"),
            m_backlight->value() == qBound(1, storedLight.toInt(), kMaxBacklight)
                ? storedLight : QString::number(m_backlight->value()));
        for (size_t index = 0; index < m_ports.size(); ++index) {
            const QString number = QString::number(index + 1);
            put(QStringLiteral("bypass") + number, flag(m_ports[index].rxBypass->isChecked()));
            put(QStringLiteral("tuneptt") + number, flag(m_ports[index].tunePtt->isChecked()));
        }
        wanted.insert(QStringLiteral("setup"), fields);
    }
    for (size_t index = 0; index < m_ports.size(); ++index) {
        const PortWidgets& port = m_ports[index];
        if (const QString key = portKey("flexradio", index); m_device.contains(key)) {
            Fields fields{{QStringLiteral("active"), flag(port.flexActive->isChecked())}};
            if (port.flexActive->isChecked()) {
                const QString serial = port.radio->currentData().toString();
                if (serial.isEmpty()) {
                    fail(tr("Choose the FlexRadio on %1.").arg(portName(index)));
                }
                fields.insert(QStringLiteral("serial"), serial);
                fields.insert(QStringLiteral("antenna"), port.antenna->currentData().toString());
                fields.insert(QStringLiteral("source"), port.ptt->currentData().toString());
            }
            wanted.insert(key, fields);
        }
        if (const QString key = portKey("catradio", index); m_device.contains(key)) {
            Fields fields{{QStringLiteral("active"), flag(port.catActive->isChecked())}};
            if (port.catActive->isChecked()) {
                const QString type = port.type->currentData().toString();
                if (type == QLatin1String("None")) {
                    fail(tr("Choose the radio type on %1.").arg(portName(index)));
                }
                fields.insert(QStringLiteral("type"), type);
                fields.insert(QStringLiteral("baud"), port.baud->currentData().toString());
                fields.insert(QStringLiteral("control"), port.control->currentData().toString());
                if (type == QLatin1String("ICOM")) {
                    static const QRegularExpression hex(QStringLiteral("^[0-9A-Fa-f]{1,2}$"));
                    if (!hex.match(port.civ->text()).hasMatch()) {
                        fail(tr("The CI-V address on %1 must be a hexadecimal number from 00 to FF.")
                                 .arg(portName(index)));
                    }
                    const QString stored = m_device.value(key).value(QStringLiteral("civ"));
                    fields.insert(QStringLiteral("civ"),
                                  sameCiv(stored, port.civ->text()) ? stored : port.civ->text());
                }
            }
            wanted.insert(key, fields);
        }
    }
    if (const Fields stored = m_device.value(QStringLiteral("ifconf")); !stored.isEmpty()) {
        Fields fields = stored;
        fields.insert(QStringLiteral("dhcp"), flag(m_dhcp->isChecked()));
        if (!m_dhcp->isChecked()) {
            for (const auto& [field, line] : {std::pair{QStringLiteral("ip"), m_address},
                                              std::pair{QStringLiteral("netmask"), m_netmask},
                                              std::pair{QStringLiteral("gateway"), m_gateway}}) {
                const QString text = line->text().trimmed();
                const QHostAddress parsed(text);
                // Qt also reads short forms: "192.0.2" would become 192.0.0.2.
                if (parsed.protocol() != QAbstractSocket::IPv4Protocol || parsed.toString() != text) {
                    fail(tr("%1 is not a valid IPv4 address.").arg(line->accessibleName()));
                }
                fields.insert(field, text);
            }
        }
        wanted.insert(QStringLiteral("ifconf"), fields);
    }
    return wanted;
}

QList<TunerGeniusSetupDialog::Change> TunerGeniusSetupDialog::pendingChanges(QString* error) const
{
    QList<Change> changes;
    const Records wanted = wantedRecords(error);
    for (auto it = wanted.cbegin(); it != wanted.cend(); ++it) {
        const QString command = setCommand(it.key(), m_device.value(it.key()), it.value());
        if (!command.isEmpty()) {
            changes.append({it.key(), it.value(), command});
        }
    }
    // The network change goes last, once the others are accepted.
    std::stable_partition(changes.begin(), changes.end(),
                          [](const Change& change) { return change.key != QLatin1String("ifconf"); });
    return changes;
}

void TunerGeniusSetupDialog::updateState()
{
    if (m_populating) {
        return;
    }
    const bool ready = m_loaded && !m_busy;
    m_tabs->setEnabled(ready);
    m_reload->setEnabled(!m_busy && m_tuner && m_tuner->isConnected());
    QString error;
    const qsizetype changes = ready ? pendingChanges(&error).size() : 0;
    m_apply->setEnabled(changes > 0 && error.isEmpty());
    m_apply->setAccessibleDescription(m_apply->isEnabled() ? tr("Saves the changes, which restarts the tuner.")
        : !error.isEmpty() ? error : tr("There are no changes to apply."));
    m_apply->setToolTip(m_apply->accessibleDescription());
    for (const PortWidgets& port : m_ports) {
        const bool flex = port.flexActive->isChecked();
        for (QComboBox* box : {port.radio, port.antenna, port.ptt}) {
            setAvailable(box, flex, tr("Used only when the port follows a FlexRadio."));
        }
        const bool cat = port.catActive->isChecked();
        for (QComboBox* box : {port.type, port.baud, port.control}) {
            setAvailable(box, cat, tr("Used only when the port reads CAT or CI-V."));
        }
        setAvailable(port.civ, cat && port.type->currentData().toString() == QLatin1String("ICOM"),
                     tr("Used only for an ICOM radio."));
    }
    for (QLineEdit* line : {m_address, m_netmask, m_gateway}) {
        setAvailable(line, !m_dhcp->isChecked(), tr("Set by DHCP."));
    }
    if (ready && !error.isEmpty()) {
        setStatus(error, true);
        m_editStatus = true;
    } else if (changes > 0) {
        setStatus(tr("Changes not applied. Apply saves them and restarts the tuner."));
        m_editStatus = true;
    } else if (ready && m_editStatus) {
        setStatus(tr("No changes to apply."));
    }
}

void TunerGeniusSetupDialog::setStatus(const QString& text, bool warning)
{
    m_editStatus = false;
    m_status->setText(text);
    m_status->setAccessibleName(text);
    const QString tone = warning ? QStringLiteral("warning") : QString();
    if (m_status->property("tone").toString() != tone) {
        m_status->setProperty("tone", tone);
        m_status->style()->unpolish(m_status);
        m_status->style()->polish(m_status);
    }
}

void TunerGeniusSetupDialog::noteTuning(const QMap<QString, QString>& status)
{
    if (const auto it = status.constFind(QStringLiteral("tuning")); it != status.cend()) {
        m_tuning = *it == QLatin1String("1");
    }
}

bool TunerGeniusSetupDialog::isKeyed() const
{
    return m_tuning || (m_tuner && m_tuner->isTransmitting());
}

bool TunerGeniusSetupDialog::refuseWhileTransmitting()
{
    if (isKeyed()) {
        setStatus(tr("Settings can't change while transmitting or tuning."), true);
        return true;
    }
    return false;
}

bool TunerGeniusSetupDialog::confirmNetworkChange()
{
    const QPointer<TunerGeniusSetupDialog> self(this);
    QPointer<CanonMessageBox> box = new CanonMessageBox(tr("Change Network Settings"),
        tr("The tuner restarts and may come back at another address. If that address is wrong, you may "
           "not be able to reach it without a factory reset at its front panel."), this);
    QPushButton* const cancel = box->addButton(tr("Cancel"), CanonMessageBox::Role::Reject);
    QPushButton* const accept = box->addButton(tr("Apply"), CanonMessageBox::Role::Destructive);
    box->setDefaultButton(cancel);
    const quint64 link = m_link;
    box->exec();
    if (!self || !box) {
        return false;
    }
    const bool accepted = box->clickedButton() == accept;
    box->deleteLater();
    if (!accepted) {
        return false;
    }
    // The answer is for the tuner that was connected when the question opened.
    if (link != m_link) {
        if (!m_busy) {
            setStatus(tr("The connection changed. Nothing was sent."), true);
        }
        return false;
    }
    return !m_busy && m_loaded && m_tuner && m_tuner->isConnected() && !refuseWhileTransmitting();
}

void TunerGeniusSetupDialog::apply()
{
    QString error;
    const QList<Change> changes = pendingChanges(&error);
    if (m_busy || !m_loaded || !m_tuner || changes.isEmpty() || !error.isEmpty()
        || refuseWhileTransmitting()) {
        return;
    }
    const bool network = changes.last().key == QLatin1String("ifconf");
    if (network && !confirmNetworkChange()) {
        return;
    }
    m_restartNote.clear();
    m_unrestarted.clear();
    if (network) {
        m_restartNote += QLatin1Char(' ')
            + tr("If its address changed, connect to the new one on the Peripherals page.");
    }
    m_expected.clear();
    m_expectedSerial = m_device.value(QStringLiteral("info")).value(QStringLiteral("serial"));
    for (const Change& change : changes) {
        // Everything the tuner reported in the record, so that a field this
        // window does not send is also seen to survive.
        Fields expected = m_device.value(change.key);
        expected.insert(change.wanted);
        if (change.key == QLatin1String("ifconf") && isSet(expected, "dhcp")) {
            expected = {{QStringLiteral("dhcp"), flag(true)}}; // the rest is the next lease
        }
        if (change.key == QLatin1String("setup")
            && expected.value(QStringLiteral("code"))
                != m_device.value(change.key).value(QStringLiteral("code"))) {
            m_restartNote += QLatin1Char(' ')
                + tr("Enter the new access code on the Peripherals page before the next remote connection.");
        }
        m_expected.insert(change.key, expected);
    }
    m_busy = true;
    m_writing = true;
    m_sent = false;
    setStatus(tr("Applying…"));
    updateState();
    writeNext(changes);
}

void TunerGeniusSetupDialog::finishWriting(const QString& problem)
{
    m_expected.clear();
    m_restarting = false;
    m_failed = true;
    m_busy = false;
    reload(m_sent ? problem + QLatin1Char(' ')
                        + tr("Changes already sent may stay in use until the tuner restarts.")
                  : problem);
}

void TunerGeniusSetupDialog::writeNext(QList<Change> remaining)
{
    if (!m_busy || !m_tuner) {
        return;
    }
    if (isKeyed()) {
        finishWriting(tr("The tuner started transmitting or tuning. The changes were not saved."));
        return;
    }
    if (remaining.isEmpty()) {
        save();
        return;
    }
    const Change change = remaining.takeFirst();
    m_tuner->requestConfig(change.command, false, this,
        [this, change, remaining, link = m_link](int code, const QStringList&) {
            if (linkChanged(link)) {
                return;
            }
            if (code == 0) {
                m_sent = true;
                writeNext(remaining);
                return;
            }
            const QString problem = code > 0
                ? tr("The tuner refused the change to %1 (%2). Nothing was saved.")
                : tr("The change to %1 is not confirmed (%2). Nothing was saved.");
            finishWriting(problem.arg(change.key, errorText(code)));
        });
}

void TunerGeniusSetupDialog::save()
{
    m_restarting = true; // a restarting tuner can drop the link before it answers
    m_saveLink = m_link;
    m_tuner->expectRestart();
    m_tuner->requestConfig(QStringLiteral("save"), false, this,
        [this, link = m_link](int code, const QStringList&) {
            if (linkChanged(link)) {
                return;
            }
            if (code > 0) {
                m_tuner->cancelRestart();
                finishWriting(tr("The tuner refused to save the changes (%1).").arg(errorText(code)));
                return;
            }
            awaitRestart(code == 0 ? tr("Settings saved. The tuner is restarting.")
                                   : tr("Save sent, but not confirmed. The tuner may be restarting."),
                         code == 0);
        });
}

void TunerGeniusSetupDialog::awaitRestart(const QString& message, bool confirmed)
{
    m_busy = false;
    m_writing = false;
    m_loaded = false;
    updateState();
    setStatus(message + m_restartNote, !confirmed);
    if (std::exchange(m_closeWhenDone, false) && confirmed) {
        reject();
        return;
    }
    // A dropped link is read again on reconnect. The tuner may also carry on
    // without restarting, or go away without closing the link.
    m_probesLeft = kProbes;
    m_probe.start();
}

void TunerGeniusSetupDialog::probeRestart()
{
    m_probe.stop();
    if (!m_restarting || m_busy || !m_tuner || !m_tuner->isConnected()) {
        return;
    }
    if (m_probesLeft-- <= 0) {
        setStatus(tr("The tuner has not answered since the save. Check it, then click Reload."), true);
        return;
    }
    m_tuner->requestConfig(QStringLiteral("info"), false, this,
        [this, link = m_link](int code, const QStringList&) {
            if (link != m_link || !m_restarting || m_busy || !m_tuner || !m_tuner->isConnected()) {
                return;
            }
            if (code == 0) {
                reload();
            } else {
                m_probe.start();
            }
        });
}

} // namespace AetherSDR
