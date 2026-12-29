#include "PowerGeniusSetupDialog.h"

#include "AntennaGeniusSetupDialog.h"
#include "CanonIndicators.h"
#include "CanonMessageBox.h"
#include "CanonScrollBarStyle.h"
#include "ComboStyle.h"
#include "FramelessResizer.h"
#include "ModemChrome.h"
#include "core/PgxlConnection.h"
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
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyle>
#include <QTabBar>
#include <QTabWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace AetherSDR {

namespace {

constexpr const char* kSetupRules = R"(
QTabWidget::pane {
    background: {{color.canon.raised}};
    border: 1px solid {{color.canon.line}};
    border-radius: 10px;
    top: -1px;
}
QTabBar::tab {
    color: {{color.canon.muted}};
    background: transparent;
    border: none;
    border-bottom: 2px solid transparent;
    padding: 6px 12px;
    font-weight: 600;
}
QTabBar::tab:hover { color: {{color.canon.ink}}; }
QTabBar::tab:selected {
    color: {{color.canon.cyan}};
    border-bottom-color: {{color.canon.cyan}};
}
QGroupBox {
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 8px;
    margin-top: 14px;
    padding-top: 6px;
    font-weight: 700;
}
QGroupBox::title {
    subcontrol-origin: margin;
    left: 10px;
    padding: 0 4px;
    color: {{color.canon.cyan}};
}
QLineEdit { padding: 5px 10px; }
QSpinBox {
    color: {{color.canon.ink}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 6px;
    padding: 5px 10px;
}
QLineEdit:disabled, QComboBox:disabled, QSpinBox:disabled { color: {{color.canon.muted}}; }
QComboBox::drop-down { border: none; width: 24px; }
QPushButton { padding: 6px 14px; }
QLabel[tone="warning"] { color: {{color.accent.warning}}; }
)";

// The words `catradio type=` takes, as sent by 4O3A's utility. It offers more;
// a type missing here is still shown and kept when the amplifier reports it.
const QList<QPair<QString, QString>>& catTypes()
{
    static const QList<QPair<QString, QString>> kTypes{
        {QStringLiteral("Elecraft 1"), QStringLiteral("Elecraft_1")},
        {QStringLiteral("Icom"), QStringLiteral("Icom")},
        {QStringLiteral("Kenwood 2"), QStringLiteral("Kenwood_2")}};
    return kTypes;
}

const QString kSetup = QStringLiteral("setup");
const QString kNetwork = QStringLiteral("ifconf");
constexpr std::array<const char*, 2> kPortNames{"A", "B"};

QString portKey(const char* object, int port)
{
    return QStringLiteral("%1 %2").arg(QLatin1String(object),
                                       QLatin1String(kPortNames[static_cast<size_t>(port)]));
}

QString shownName(QString name)
{
    return name.replace(QLatin1Char('_'), QLatin1Char(' '));
}

QString flag(bool on)
{
    return on ? QStringLiteral("1") : QStringLiteral("0");
}

// The amplifier reports a CI-V address written as 00 as 0.
bool sameValue(const QString& field, const QString& a, const QString& b)
{
    if (field == QLatin1String("civ")) {
        bool okA = false;
        bool okB = false;
        const uint valueA = a.toUInt(&okA, 16);
        const uint valueB = b.toUInt(&okB, 16);
        return okA && okB ? valueA == valueB : a == b;
    }
    return a == b;
}

// Every write names its whole record, so one that is missing a value cannot be edited.
bool isComplete(const QString& key, const QMap<QString, QString>& fields)
{
    static const QMap<QString, QStringList> kRequired{
        {kSetup, {QStringLiteral("nickname"), QStringLiteral("ledintens")}},
        {kNetwork, {QStringLiteral("address"), QStringLiteral("netmask"), QStringLiteral("gateway"),
                    QStringLiteral("dhcp")}},
        {QStringLiteral("catradio"), {QStringLiteral("active"), QStringLiteral("type"),
                                      QStringLiteral("baud"), QStringLiteral("parity"),
                                      QStringLiteral("stopbits"), QStringLiteral("civ")}},
        {QStringLiteral("flexradio"), {QStringLiteral("serial"), QStringLiteral("txant"),
                                       QStringLiteral("ptt"), QStringLiteral("active")}}};
    const QStringList required = kRequired.value(key.section(QLatin1Char(' '), 0, 0));
    return std::all_of(required.cbegin(), required.cend(), [&fields](const QString& name) {
        const QString value = fields.value(name);
        if (name == QLatin1String("active")) {
            return value == QLatin1String("0") || value == QLatin1String("1");
        }
        if (name == QLatin1String("dhcp")) {
            return value == QLatin1String("true") || value == QLatin1String("false");
        }
        return name == QLatin1String("serial") || name == QLatin1String("nickname")
            ? fields.contains(name) : !value.isEmpty();
    });
}

// Select a value, adding it if the amplifier reported one the list lacks.
void selectData(QComboBox* combo, const QString& value)
{
    int index = combo->findData(value);
    if (index < 0) {
        combo->addItem(value, value);
        index = combo->count() - 1;
    }
    combo->setCurrentIndex(index);
}

QLabel* hintLabel(const QString& text)
{
    auto* label = new QLabel(text);
    label->setWordWrap(true);
    return label;
}

} // namespace

void PowerGeniusSetupDialog::open(PgxlConnection* connection,
                                  std::function<QStringList()> radioSerials,
                                  std::function<bool()> radioTransmitting, QWidget* owner)
{
    auto* window = owner->findChild<PowerGeniusSetupDialog*>(QString(), Qt::FindDirectChildrenOnly);
    if (!window) {
        window = new PowerGeniusSetupDialog(connection, std::move(radioSerials),
                                            std::move(radioTransmitting), owner);
    }
    window->m_closeWhenDone = false; // asked for again while it waited to close
    window->showAndActivate();
}

void PowerGeniusSetupDialog::updateOpener(QPushButton* button, bool connected)
{
    const QString why = connected
        ? tr("Radio ports, network, front panel, fan profile and MEffA")
        : tr("Needs a direct connection to the Power Genius XL.");
    button->setEnabled(connected);
    button->setToolTip(why);
    button->setAccessibleDescription(why);
}

PowerGeniusSetupDialog::PowerGeniusSetupDialog(PgxlConnection* connection,
                                               std::function<QStringList()> radioSerials,
                                               std::function<bool()> radioTransmitting,
                                               QWidget* parent)
    : CanonWindow(tr("Power Genius XL Setup"), parent)
    , m_connection(connection)
    , m_radioSerials(std::move(radioSerials))
    , m_radioTransmitting(std::move(radioTransmitting))
{
    setObjectName(QStringLiteral("powerGeniusSetupDialog"));
    setAttribute(Qt::WA_DeleteOnClose);
    setModal(false);
    setReturnClicksDefault(false);
    setGeometryKey(QStringLiteral("PowerGeniusSetupGeometry"));
    theme::setContainer(this, QStringLiteral("canon/powerGeniusSetup"));
    setMinimumSize(640, 460);
    resize(760, 500);
    FramelessResizer::install(this);
    applyCanonSheet(bodyWidget(), [] {
        return ModemChrome::styleSheet(ModemChrome::Scale::Dialog, ModemChrome::Look::Canon)
             + canonScrollBarRules() + QString::fromLatin1(kSetupRules)
             + canonSpinArrowRules() + comboArrowRule();
    });

    auto* root = new QVBoxLayout(bodyWidget());
    root->setContentsMargins(14, 12, 14, 14);
    root->setSpacing(8);
    root->addWidget(makeCanonHeader(tr("Power Genius XL Setup")));

    m_tabs = new QTabWidget;
    m_tabs->setObjectName(QStringLiteral("pgxlSetupTabs"));
    m_tabs->tabBar()->setObjectName(QStringLiteral("pgxlSetupTabBar"));
    m_tabs->tabBar()->setAccessibleName(tr("Power Genius XL settings pages"));
    m_tabs->addTab(buildNetworkTab(), tr("Network"));
    m_tabs->addTab(buildCatTab(), tr("CAT / CI-V"));
    m_tabs->addTab(buildRadioTab(), tr("FlexRadio"));
    m_tabs->addTab(buildOtherTab(), tr("Other"));
    root->addWidget(m_tabs, 1);

    auto* footer = new QHBoxLayout;
    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("pgxlSetupStatus"));
    m_status->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true);
    footer->addWidget(m_status, 1);
    m_reload = new QPushButton(tr("Reload"));
    m_reload->setObjectName(QStringLiteral("pgxlSetupReload"));
    m_reload->setAccessibleDescription(
        tr("Read the settings from the amplifier again. Changes not saved are lost."));
    m_reload->setToolTip(m_reload->accessibleDescription());
    footer->addWidget(m_reload);
    m_save = new QPushButton(tr("Apply and Restart…"));
    m_save->setObjectName(QStringLiteral("pgxlSetupSave"));
    footer->addWidget(m_save);
    root->addLayout(footer);

    connect(m_reload, &QPushButton::clicked, this, &PowerGeniusSetupDialog::reload);
    connect(m_save, &QPushButton::clicked, this, &PowerGeniusSetupDialog::save);
    if (m_connection) {
        connect(m_connection, &PgxlConnection::connected, this, [this]() {
            ++m_link;
            m_reconnected = m_restarting;
            reload();
        });
        connect(m_connection, &PgxlConnection::disconnected, this,
                &PowerGeniusSetupDialog::linkLost);
        connect(m_connection, &PgxlConnection::statusUpdated, this,
                &PowerGeniusSetupDialog::followStatus);
    }
    m_populating = false;
    reload();
}

QString PowerGeniusSetupDialog::writeCommand(const QString& key, const Fields& fields)
{
    // Every command names its whole record, in the documented order.
    static const QMap<QString, QStringList> kOrder{
        {kSetup, {QStringLiteral("nickname"), QStringLiteral("meffa"), QStringLiteral("ledintens"),
                  QStringLiteral("fanmode"), QStringLiteral("authcode")}},
        {kNetwork, {QStringLiteral("address"), QStringLiteral("netmask"), QStringLiteral("gateway"),
                    QStringLiteral("dhcp")}},
        {QStringLiteral("catradio"), {QStringLiteral("active"), QStringLiteral("type"),
                                      QStringLiteral("baud"), QStringLiteral("parity"),
                                      QStringLiteral("stopbits"), QStringLiteral("civ")}},
        {QStringLiteral("flexradio"), {QStringLiteral("serial"), QStringLiteral("txant"),
                                       QStringLiteral("ptt"), QStringLiteral("active")}}};
    const QString object = key.section(QLatin1Char(' '), 0, 0);
    const QString port = key.section(QLatin1Char(' '), 1, 1);
    QString command = object;
    if (!port.isEmpty()) {
        command += QStringLiteral(" ampslice=") + port;
    }
    for (const QString& field : kOrder.value(object)) {
        if (fields.contains(field)) {
            command += QLatin1Char(' ') + field + QLatin1Char('=') + fields.value(field);
        }
    }
    return command;
}

QString PowerGeniusSetupDialog::errorText(qint64 code)
{
    switch (code) {
    case PgxlConnection::kConfigNoReply:  return tr("no reply");
    case PgxlConnection::kConfigBadReply: return tr("unreadable reply");
    case 0x50000013:                      return tr("value not accepted");
    case 0x50000015:                      return tr("command not supported");
    default:                              return tr("error 0x%1").arg(code, 0, 16);
    }
}

// ── Pages ───────────────────────────────────────────────────────────────────

QWidget* PowerGeniusSetupDialog::buildRadioTab()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    layout->addWidget(hintLabel(tr("Choose the FlexRadio connected to each amplifier port, and the "
                                   "radio antenna connector wired to it. 4O3A recommends LAN for PTT.")));
    auto* columns = new QHBoxLayout;
    for (int index = 0; index < 2; ++index) {
        PortWidgets& port = m_ports[static_cast<size_t>(index)];
        const QString letter = QLatin1String(kPortNames[static_cast<size_t>(index)]);
        const QString name = tr("Port %1").arg(letter);
        const auto combo = [this, &name, &letter](const char* id, const QString& what) {
            auto* box = new QComboBox;
            box->setObjectName(QStringLiteral("pgxlSetup%1%2").arg(QLatin1String(id), letter));
            box->setAccessibleName(QStringLiteral("%1 %2").arg(name, what));
            connect(box, &QComboBox::currentTextChanged, this, [this]() { updateState(); });
            return box;
        };
        auto* group = new QGroupBox(name);
        auto* form = new QFormLayout(group);
        port.flexActive = new QCheckBox(tr("Enabled"));
        port.flexActive->setObjectName(QStringLiteral("pgxlSetupFlexEnabled%1").arg(letter));
        port.flexActive->setAccessibleName(tr("%1 FlexRadio enabled").arg(name));
        connect(port.flexActive, &QCheckBox::toggled, this, [this]() { updateState(); });
        port.serial = combo("Serial", tr("FlexRadio serial number"));
        port.serial->setEditable(true);
        port.serial->lineEdit()->setPlaceholderText(tr("Choose or type"));
        port.antenna = combo("Antenna", tr("radio antenna connector"));
        for (const char* connector : {"ANT1", "ANT2"}) {
            port.antenna->addItem(QLatin1String(connector), QLatin1String(connector));
        }
        port.ptt = combo("Ptt", tr("PTT source"));
        port.ptt->addItem(tr("LAN"), QStringLiteral("LAN"));
        port.ptt->addItem(tr("RCA"), QStringLiteral("RCA"));
        form->addRow(port.flexActive);
        form->addRow(tr("Serial number:"), port.serial);
        form->addRow(tr("TX antenna:"), port.antenna);
        form->addRow(tr("PTT source:"), port.ptt);
        columns->addWidget(group, 1);
    }
    layout->addLayout(columns);
    layout->addStretch();
    return page;
}

QWidget* PowerGeniusSetupDialog::buildCatTab()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    layout->addWidget(hintLabel(tr("For a radio that is not a FlexRadio. Do not connect one to a port "
                                   "that is set up for a FlexRadio. Set a radio type that is not "
                                   "listed here in 4O3A's utility.")));
    auto* columns = new QHBoxLayout;
    for (int index = 0; index < 2; ++index) {
        PortWidgets& port = m_ports[static_cast<size_t>(index)];
        const QString letter = QLatin1String(kPortNames[static_cast<size_t>(index)]);
        const QString name = tr("Port %1").arg(letter);
        const auto combo = [this, &name, &letter](const char* id, const QString& what,
                                                  const QStringList& values) {
            auto* box = new QComboBox;
            box->setObjectName(QStringLiteral("pgxlSetup%1%2").arg(QLatin1String(id), letter));
            box->setAccessibleName(QStringLiteral("%1 %2").arg(name, what));
            for (const QString& value : values) {
                box->addItem(value, value);
            }
            connect(box, &QComboBox::currentTextChanged, this, [this]() { updateState(); });
            return box;
        };
        auto* group = new QGroupBox(name);
        auto* form = new QFormLayout(group);
        port.catActive = new QCheckBox(tr("Enabled"));
        port.catActive->setObjectName(QStringLiteral("pgxlSetupCatEnabled%1").arg(letter));
        port.catActive->setAccessibleName(tr("%1 CAT / CI-V enabled").arg(name));
        connect(port.catActive, &QCheckBox::toggled, this, [this]() { updateState(); });
        port.catType = combo("CatType", tr("radio type"), {QStringLiteral("None")});
        for (const auto& [label, word] : catTypes()) {
            port.catType->addItem(label, word);
        }
        port.baud = combo("Baud", tr("baud rate"),
                          {QStringLiteral("4800"), QStringLiteral("9600"), QStringLiteral("19200"),
                           QStringLiteral("38400"), QStringLiteral("57600"), QStringLiteral("115200")});
        port.parity = combo("Parity", tr("parity"),
                            {QStringLiteral("N"), QStringLiteral("E"), QStringLiteral("O")});
        port.stopBits = combo("StopBits", tr("stop bits"), {QStringLiteral("1"), QStringLiteral("2")});
        port.civ = new QLineEdit;
        port.civ->setObjectName(QStringLiteral("pgxlSetupCiv%1").arg(letter));
        port.civ->setAccessibleName(tr("%1 CI-V address").arg(name));
        connect(port.civ, &QLineEdit::textChanged, this, [this]() { updateState(); });
        form->addRow(port.catActive);
        form->addRow(tr("Radio type:"), port.catType);
        form->addRow(tr("Baud rate:"), port.baud);
        form->addRow(tr("Parity:"), port.parity);
        form->addRow(tr("Stop bits:"), port.stopBits);
        form->addRow(tr("CI-V address:"), port.civ);
        columns->addWidget(group, 1);
    }
    layout->addLayout(columns);
    layout->addStretch();
    return page;
}

QWidget* PowerGeniusSetupDialog::buildNetworkTab()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    m_info = new QLabel;
    m_info->setObjectName(QStringLiteral("pgxlSetupInfo"));
    m_info->setTextFormat(Qt::PlainText);
    m_info->setWordWrap(true);
    layout->addWidget(m_info);
    const auto edit = [this](const char* id, const QString& name) {
        auto* line = new QLineEdit;
        line->setObjectName(QLatin1String(id));
        line->setAccessibleName(name);
        connect(line, &QLineEdit::textChanged, this, [this]() { updateState(); });
        return line;
    };
    auto* basic = new QGroupBox(tr("Basic settings"));
    auto* basicForm = new QFormLayout(basic);
    m_name = edit("pgxlSetupName", tr("Device name"));
    m_dhcp = new QCheckBox(tr("Get the address automatically (DHCP)"));
    m_dhcp->setObjectName(QStringLiteral("pgxlSetupDhcp"));
    connect(m_dhcp, &QCheckBox::toggled, this, [this]() { updateState(); });
    m_address = edit("pgxlSetupAddress", tr("IP address"));
    m_netmask = edit("pgxlSetupNetmask", tr("Subnet mask"));
    m_gateway = edit("pgxlSetupGateway", tr("Gateway"));
    basicForm->addRow(tr("Device name:"), m_name);
    basicForm->addRow(m_dhcp);
    basicForm->addRow(tr("IP address:"), m_address);
    basicForm->addRow(tr("Subnet mask:"), m_netmask);
    basicForm->addRow(tr("Gateway:"), m_gateway);
    layout->addWidget(basic);
    auto* remote = new QGroupBox(tr("Remote access"));
    auto* remoteForm = new QFormLayout(remote);
    m_authCode = edit("pgxlSetupAuthCode", tr("Remote access code"));
    m_authCode->setEchoMode(QLineEdit::Password);
    remoteForm->addRow(tr("Access code:"), m_authCode);
    layout->addWidget(remote);
    layout->addStretch();
    return page;
}

QWidget* PowerGeniusSetupDialog::buildOtherTab()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    auto* panel = new QGroupBox(tr("Front panel"));
    auto* panelForm = new QFormLayout(panel);
    m_led = new QSpinBox;
    m_led->setObjectName(QStringLiteral("pgxlSetupLed"));
    m_led->setAccessibleName(tr("Operation status LED intensity"));
    m_led->setRange(0, 150); // as in 4O3A's utility
    connect(m_led, &QSpinBox::valueChanged, this, [this]() { updateState(); });
    panelForm->addRow(tr("Status LED intensity:"), m_led);
    layout->addWidget(panel);

    auto* cooling = new QGroupBox(tr("Fan and efficiency"));
    auto* coolingForm = new QFormLayout(cooling);
    m_fan = new QComboBox;
    m_fan->setObjectName(QStringLiteral("pgxlSetupFan"));
    m_fan->setAccessibleName(tr("Fan profile"));
    m_fan->addItem(tr("Standard"), QStringLiteral("STANDARD"));
    m_fan->addItem(tr("Contest"), QStringLiteral("CONTEST"));
    m_fan->addItem(tr("Broadcast"), QStringLiteral("BROADCAST"));
    connect(m_fan, &QComboBox::currentIndexChanged, this, [this]() { updateState(); });
    m_meffa = new QCheckBox(tr("MEffA enabled"));
    m_meffa->setObjectName(QStringLiteral("pgxlSetupMeffa"));
    const QString meffaHint = tr("4O3A requires MEffA for CW and all digital modes, especially FT8. "
                                 "Without it the output stage runs hotter.");
    m_meffa->setAccessibleDescription(meffaHint);
    connect(m_meffa, &QCheckBox::toggled, this, [this]() { updateState(); });
    coolingForm->addRow(tr("Fan profile:"), m_fan);
    coolingForm->addRow(m_meffa);
    coolingForm->addRow(hintLabel(meffaHint));
    coolingForm->addRow(hintLabel(tr("The applet changes the fan profile and MEffA only until the "
                                     "amplifier restarts. Saving here keeps them.")));
    layout->addWidget(cooling);
    layout->addStretch();
    return page;
}

// ── Reading ─────────────────────────────────────────────────────────────────

void PowerGeniusSetupDialog::reload()
{
    if (m_busy) {
        return;
    }
    if (!m_connection || !m_connection->isConnected()) {
        m_loaded = false;
        m_saving = false;
        setStatus(tr("Connect directly to a Power Genius XL to see its settings."), true);
        updateState();
        return;
    }
    m_busy = true;
    m_device.clear();
    m_unread.clear();
    if (!m_saving) {
        setStatus(tr("Reading settings…"));
    }
    updateState();
    QList<Read> reads{{QStringLiteral("info"), QStringLiteral("info")},
                      {QStringLiteral("status"), QStringLiteral("status")},
                      {QStringLiteral("setup read"), kSetup},
                      {QStringLiteral("ifconf read"), kNetwork}};
    for (int port = 0; port < 2; ++port) {
        for (const char* object : {"flexradio", "catradio"}) {
            reads.append({QStringLiteral("%1 read=%2").arg(QLatin1String(object),
                              QLatin1String(kPortNames[static_cast<size_t>(port)])),
                          portKey(object, port)});
        }
    }
    readNext(reads);
}

void PowerGeniusSetupDialog::readNext(QList<Read> remaining)
{
    if (!m_busy || !m_connection) {
        return;
    }
    if (remaining.isEmpty()) {
        finishReading();
        return;
    }
    const Read read = remaining.takeFirst();
    m_connection->requestConfig(read.command, this,
        [this, read, remaining, link = m_link](qint64 code, const QString& body) {
            if (linkChanged(link)) {
                return;
            }
            const Fields fields = code == 0 ? PgxlConnection::parseFields(body) : Fields{};
            if (fields.isEmpty() || !isComplete(read.key, fields)) {
                m_unread.append(QStringLiteral("%1 (%2)").arg(read.key,
                    errorText(code == 0 ? PgxlConnection::kConfigBadReply : code)));
            } else {
                m_device.insert(read.key, fields);
            }
            readNext(remaining);
        });
}

QStringList PowerGeniusSetupDialog::settingsNotKept()
{
    const Records expected = std::exchange(m_expected, {});
    QStringList notKept;
    for (auto it = expected.cbegin(); it != expected.cend(); ++it) {
        const Fields now = m_device.value(it.key());
        if (now.isEmpty()) {
            continue; // reported as unread instead
        }
        for (auto field = it->cbegin(); field != it->cend(); ++field) {
            if (!sameValue(field.key(), now.value(field.key()), field.value())) {
                notKept.append(it.key() + QLatin1Char(' ') + field.key());
            }
        }
    }
    return notKept;
}

void PowerGeniusSetupDialog::finishReading()
{
    // MEffA and the fan profile are written with `setup` but reported by `status`,
    // which names what MEffA is doing rather than the word a write takes.
    const Fields status = m_device.value(QStringLiteral("status"));
    if (m_device.contains(kSetup)) {
        const QString meffa = status.value(QStringLiteral("meffa")).toUpper();
        Fields& setup = m_device[kSetup];
        setup.insert(QStringLiteral("fanmode"), status.value(QStringLiteral("fanmode")).toUpper());
        setup.insert(QStringLiteral("meffa"), meffa.isEmpty() ? QString()
            : meffa == QLatin1String("OFF") ? meffa : QStringLiteral("AUTO"));
    }
    const bool restarted = m_restarting && m_reconnected;
    const bool waiting = m_restarting && !m_reconnected;
    const QString device = m_device.value(QStringLiteral("info")).value(QStringLiteral("serial"));
    QStringList problems;
    if (const QString problem = std::exchange(m_problem, QString()); !problem.isEmpty()) {
        problems.append(problem);
    }
    if (restarted) {
        m_restarting = false;
    }
    if (restarted && (device.isEmpty() || device != m_expectedDevice)) {
        m_expected.clear();
        problems.append(tr("Could not confirm that this is the amplifier the settings were sent to. "
                           "They were not checked."));
    } else if (waiting) {
        problems.append(tr("The amplifier has not restarted, so the changes may not be stored."));
    } else if (const QStringList notKept = settingsNotKept(); !notKept.isEmpty()) {
        problems.append(tr("The amplifier did not keep: %1.").arg(notKept.join(QStringLiteral(", "))));
    }
    if (restarted && !m_saveConfirmed && problems.isEmpty()) {
        problems.append(tr("The amplifier has these settings but did not confirm storing them. Check "
                           "them again after it restarts."));
    }
    if (!m_unread.isEmpty()) {
        problems.append(tr("Could not read: %1.").arg(m_unread.join(QStringLiteral(", "))));
    }
    if (std::exchange(m_saving, false)) { // only a save given up gets here
        problems.append(tr("Nothing was saved. The amplifier may hold changes it already accepted "
                           "until it restarts."));
    }
    m_busy = false;
    m_loaded = true;
    populate();
    if (!problems.isEmpty()) {
        m_closeWhenDone = false;
        setStatus(problems.join(QLatin1Char(' ')), true);
    } else {
        setStatus(restarted ? tr("Settings saved. The amplifier reconnected and kept them.")
                           : tr("Settings read from the amplifier."));
    }
    updateState();
}

void PowerGeniusSetupDialog::populate()
{
    m_populating = true;
    const Fields info = m_device.value(QStringLiteral("info"));
    m_info->setText(tr("Firmware %1 · Serial %2").arg(info.value(QStringLiteral("version")),
                                                      info.value(QStringLiteral("serial"))));
    const Fields setup = m_device.value(kSetup);
    m_name->setText(shownName(setup.value(QStringLiteral("nickname"))));
    m_authCode->setText(setup.value(QStringLiteral("authcode")));
    const int led = setup.value(QStringLiteral("ledintens")).toInt();
    m_led->setMaximum(std::max(150, led));
    m_led->setValue(led);
    selectData(m_fan, setup.value(QStringLiteral("fanmode")));
    m_meffa->setChecked(setup.value(QStringLiteral("meffa")) == QLatin1String("AUTO"));

    const Fields network = m_device.value(kNetwork);
    const bool dhcp = network.value(QStringLiteral("dhcp")) == QLatin1String("true");
    m_dhcp->setChecked(dhcp);
    // With DHCP the lease is in the -status fields, a useful start for a fixed address.
    const auto shown = [&network, dhcp](const QString& field) {
        return network.value(dhcp ? field + QStringLiteral("-status") : field);
    };
    m_address->setText(shown(QStringLiteral("address")));
    m_netmask->setText(shown(QStringLiteral("netmask")));
    m_gateway->setText(shown(QStringLiteral("gateway")));

    for (int index = 0; index < 2; ++index) {
        PortWidgets& port = m_ports[static_cast<size_t>(index)];
        const Fields flex = m_device.value(portKey("flexradio", index));
        port.flexActive->setChecked(flex.value(QStringLiteral("active")) == QLatin1String("1"));
        port.serial->clear();
        const QString serial = flex.value(QStringLiteral("serial"));
        if (!serial.isEmpty()) {
            port.serial->addItem(serial);
        }
        port.serial->setCurrentIndex(port.serial->findText(serial));
        port.serial->setEditText(serial);
        selectData(port.antenna, flex.value(QStringLiteral("txant")));
        selectData(port.ptt, flex.value(QStringLiteral("ptt")));

        const Fields cat = m_device.value(portKey("catradio", index));
        port.catActive->setChecked(cat.value(QStringLiteral("active")) == QLatin1String("1"));
        selectData(port.catType, cat.value(QStringLiteral("type")));
        selectData(port.baud, cat.value(QStringLiteral("baud")));
        selectData(port.parity, cat.value(QStringLiteral("parity")));
        selectData(port.stopBits, cat.value(QStringLiteral("stopbits")));
        port.civ->setText(cat.value(QStringLiteral("civ")));
    }
    offerRadios();
    m_populating = false;
}

void PowerGeniusSetupDialog::offerRadios()
{
    static const QRegularExpression flexSerial(QStringLiteral("^\\d{4}(-\\d{4}){3}$"));
    const QStringList serials = m_radioSerials ? m_radioSerials() : QStringList();
    for (PortWidgets& port : m_ports) {
        for (const QString& serial : serials) {
            if (!flexSerial.match(serial).hasMatch() || port.serial->findText(serial) >= 0) {
                continue;
            }
            // The first item added to an empty list would become the entry.
            const QSignalBlocker blocker(port.serial);
            const QString entered = port.serial->currentText();
            port.serial->addItem(serial);
            port.serial->setCurrentIndex(port.serial->findText(entered));
            port.serial->setEditText(entered);
        }
    }
}

void PowerGeniusSetupDialog::followStatus(const Fields& status)
{
    if (m_loaded) {
        offerRadios();
    }
    // The applet, the utility or the front panel can change these two at any time.
    if (!m_loaded || m_busy || !m_device.contains(kSetup)) {
        return;
    }
    Fields& setup = m_device[kSetup];
    const QString fan = status.value(QStringLiteral("fanmode")).toUpper();
    const QString meffa = status.value(QStringLiteral("meffa")).toUpper();
    const QString meffaWord = meffa == QLatin1String("OFF") ? meffa : QStringLiteral("AUTO");
    bool changed = false;
    m_populating = true;
    if (!fan.isEmpty() && fan != setup.value(QStringLiteral("fanmode"))) {
        const bool edited = m_fan->currentData().toString() != setup.value(QStringLiteral("fanmode"));
        setup.insert(QStringLiteral("fanmode"), fan);
        if (!edited) {
            selectData(m_fan, fan);
        }
        changed = true;
    }
    if (!meffa.isEmpty() && meffaWord != setup.value(QStringLiteral("meffa"))) {
        const bool stored = setup.value(QStringLiteral("meffa")) == QLatin1String("AUTO");
        const bool edited = m_meffa->isChecked() != stored;
        setup.insert(QStringLiteral("meffa"), meffaWord);
        if (!edited) {
            m_meffa->setChecked(meffaWord == QLatin1String("AUTO"));
        }
        changed = true;
    }
    m_populating = false;
    if (changed) {
        updateState();
    }
}

// ── Widgets into commands ───────────────────────────────────────────────────

PowerGeniusSetupDialog::Records PowerGeniusSetupDialog::wantedRecords(QString* error) const
{
    Records wanted;
    const auto fail = [error](const QString& text) {
        if (error->isEmpty()) {
            *error = text;
        }
    };
    if (m_device.contains(kSetup)) {
        const Fields stored = m_device.value(kSetup);
        QString name = stored.value(QStringLiteral("nickname"));
        if (m_name->text() != shownName(name)) { // an unedited name keeps its spelling
            name = AntennaGeniusSetupDialog::deviceName(m_name->text());
            if (name.isEmpty()) {
                fail(tr("Enter a device name."));
            }
        }
        Fields fields{{QStringLiteral("nickname"), name},
                      {QStringLiteral("meffa"), m_meffa->isChecked() ? QStringLiteral("AUTO")
                                                                     : QStringLiteral("OFF")},
                      {QStringLiteral("ledintens"), QString::number(m_led->value())},
                      {QStringLiteral("fanmode"), m_fan->currentData().toString()}};
        // Firmware 3.9.8 refuses a `setup` that repeats the stored code, and keeps
        // the code when the key is left out.
        const QString code = m_authCode->text();
        const QString storedCode = stored.value(QStringLiteral("authcode"));
        if (stored.contains(QStringLiteral("authcode")) && (code != storedCode || code.isEmpty())) {
            fields.insert(QStringLiteral("authcode"), code);
        }
        static const QRegularExpression codePattern(QStringLiteral("^[!-~]*$"));
        if (code != storedCode && (!codePattern.match(code).hasMatch()
                                   || code.contains(QLatin1Char('|')) || code.contains(QLatin1Char('=')))) {
            fail(tr("The remote access code cannot contain spaces, | or =."));
        }
        wanted.insert(kSetup, fields);
    }
    if (m_device.contains(kNetwork)) {
        const Fields stored = m_device.value(kNetwork);
        Fields fields{{QStringLiteral("dhcp"), m_dhcp->isChecked() ? QStringLiteral("true")
                                                                   : QStringLiteral("false")}};
        for (const auto& [field, line] : {std::pair{QStringLiteral("address"), m_address},
                                          std::pair{QStringLiteral("netmask"), m_netmask},
                                          std::pair{QStringLiteral("gateway"), m_gateway}}) {
            if (m_dhcp->isChecked()) {
                fields.insert(field, stored.value(field));
                continue;
            }
            const QString text = line->text().trimmed();
            const QHostAddress parsed(text);
            // QHostAddress reads "192.0.2" as 192.0.0.2, and 010 as octal.
            if (parsed.protocol() != QAbstractSocket::IPv4Protocol || parsed.toString() != text) {
                fail(tr("%1 is not a valid IPv4 address.").arg(line->accessibleName()));
            }
            fields.insert(field, parsed.toString());
        }
        wanted.insert(kNetwork, fields);
    }
    for (int index = 0; index < 2; ++index) {
        const PortWidgets& port = m_ports[static_cast<size_t>(index)];
        const QString name = tr("Port %1").arg(QLatin1String(kPortNames[static_cast<size_t>(index)]));
        const QString flexKey = portKey("flexradio", index);
        if (m_device.contains(flexKey)) {
            const QString serial = port.serial->currentText().trimmed();
            static const QRegularExpression serialPattern(QStringLiteral("^[0-9A-Za-z-]*$"));
            if (!serialPattern.match(serial).hasMatch()) {
                fail(tr("%1: check the FlexRadio serial number.").arg(name));
            } else if (serial.isEmpty() && port.flexActive->isChecked()
                       && m_device.value(flexKey).value(QStringLiteral("active")) != QLatin1String("1")) {
                fail(tr("%1: enter the FlexRadio serial number.").arg(name));
            }
            wanted.insert(flexKey, {{QStringLiteral("serial"), serial},
                                    {QStringLiteral("txant"), port.antenna->currentData().toString()},
                                    {QStringLiteral("ptt"), port.ptt->currentData().toString()},
                                    {QStringLiteral("active"), flag(port.flexActive->isChecked())}});
        }
        const QString catKey = portKey("catradio", index);
        if (m_device.contains(catKey)) {
            const QString civ = port.civ->text().trimmed();
            static const QRegularExpression civPattern(QStringLiteral("^[0-9A-Fa-f]{1,2}$"));
            if (civ != m_device.value(catKey).value(QStringLiteral("civ"))
                && !civPattern.match(civ).hasMatch()) {
                fail(tr("%1: the CI-V address is one or two hexadecimal digits.").arg(name));
            }
            const QString type = port.catType->currentData().toString();
            // The amplifier stores such a port as disabled.
            if (port.catActive->isChecked() && type == QLatin1String("None")) {
                fail(tr("%1: choose the CAT radio type.").arg(name));
            }
            wanted.insert(catKey, {{QStringLiteral("active"), flag(port.catActive->isChecked())},
                                   {QStringLiteral("type"), type},
                                   {QStringLiteral("baud"), port.baud->currentData().toString()},
                                   {QStringLiteral("parity"), port.parity->currentData().toString()},
                                   {QStringLiteral("stopbits"), port.stopBits->currentData().toString()},
                                   {QStringLiteral("civ"), civ}});
        }
    }
    return wanted;
}

bool PowerGeniusSetupDialog::setupIsComplete() const
{
    const Fields setup = m_device.value(kSetup);
    return !setup.value(QStringLiteral("fanmode")).isEmpty()
        && !setup.value(QStringLiteral("meffa")).isEmpty()
        && !setup.value(QStringLiteral("ledintens")).isEmpty();
}

QList<PowerGeniusSetupDialog::Change> PowerGeniusSetupDialog::pendingChanges(QString* error) const
{
    QList<Change> changes;
    const Records wanted = wantedRecords(error);
    for (auto it = wanted.cbegin(); it != wanted.cend(); ++it) {
        const Fields stored = m_device.value(it.key());
        const bool changed = std::any_of(it->keyValueBegin(), it->keyValueEnd(), [&stored](const auto& field) {
            return !sameValue(field.first, stored.value(field.first), field.second);
        });
        if (!changed) {
            continue;
        }
        if (it.key() == kSetup && !setupIsComplete()) {
            // The command carries all of these, and a guess would overwrite them.
            if (error->isEmpty()) {
                *error = tr("The amplifier did not report its fan profile, MEffA and LED settings, so "
                            "they and the name cannot be changed. Click Reload.");
            }
        }
        changes.append({it.key(), it.value()});
    }
    return changes;
}

void PowerGeniusSetupDialog::updateState()
{
    if (m_populating) {
        return;
    }
    const bool ready = m_loaded && !m_busy;
    m_tabs->setEnabled(ready);
    m_reload->setEnabled(!m_busy && m_connection && m_connection->isConnected());
    QString error;
    const qsizetype changes = ready ? pendingChanges(&error).size() : 0;
    m_save->setEnabled(ready && error.isEmpty());
    const QString why = !error.isEmpty() ? error
        : ready ? tr("Send the changes, store the amplifier's settings and restart it.") : QString();
    m_save->setAccessibleDescription(why);
    m_save->setToolTip(why);
    for (QLineEdit* line : {m_address, m_netmask, m_gateway}) {
        line->setEnabled(!m_dhcp->isChecked());
        line->setAccessibleDescription(m_dhcp->isChecked() ? tr("Set by DHCP.") : QString());
        line->setToolTip(line->accessibleDescription());
    }
    const auto gate = [](std::initializer_list<QWidget*> widgets, const QString& reason) {
        for (QWidget* widget : widgets) {
            widget->setEnabled(reason.isEmpty());
            widget->setAccessibleDescription(reason);
            widget->setToolTip(reason);
        }
    };
    for (int index = 0; index < 2; ++index) {
        PortWidgets& port = m_ports[static_cast<size_t>(index)];
        const QString unread = tr("The amplifier did not report this port.");
        const bool haveFlex = m_device.contains(portKey("flexradio", index));
        gate({port.flexActive}, haveFlex ? QString() : unread);
        gate({port.serial, port.antenna, port.ptt},
             !haveFlex ? unread : port.flexActive->isChecked() ? QString()
                                                               : tr("Enable the port to change this."));
        const QString catReason = m_device.contains(portKey("catradio", index)) ? QString() : unread;
        gate({port.catActive}, catReason);
        gate({port.catType, port.baud, port.parity, port.stopBits, port.civ},
             !catReason.isEmpty() ? catReason : port.catActive->isChecked()
                 ? QString() : tr("Enable the port to change this."));
    }
    if (ready && !error.isEmpty()) {
        setStatus(error, true);
    } else if (changes > 0) {
        setStatus(tr("There are changes that are not saved."));
    }
}

void PowerGeniusSetupDialog::setStatus(const QString& text, bool warning)
{
    m_status->setText(text);
    m_status->setAccessibleName(text);
    const QString tone = warning ? QStringLiteral("warning") : QString();
    if (m_status->property("tone").toString() != tone) {
        m_status->setProperty("tone", tone);
        m_status->style()->unpolish(m_status);
        m_status->style()->polish(m_status);
    }
}

// ── Saving ──────────────────────────────────────────────────────────────────

bool PowerGeniusSetupDialog::confirmSave(bool networkChange, bool anyChange)
{
    QString text = anyChange
        ? tr("Apply the changes and restart the Power Genius XL? It comes back in STANDBY.")
        : tr("Save the amplifier's current settings, including its fan profile and MEffA, and restart "
             "it? It comes back in STANDBY.");
    if (networkChange) {
        text += QLatin1Char(' ') + tr("It may come back at another address. If that address is wrong, "
                                      "you may not be able to reach it.");
    }
    const QPointer<PowerGeniusSetupDialog> self(this);
    QPointer<CanonMessageBox> box = new CanonMessageBox(tr("Apply and Restart"), text, this);
    QPushButton* const cancel = box->addButton(tr("Cancel"), CanonMessageBox::Role::Reject);
    QPushButton* const accept = box->addButton(tr("Apply and Restart"), CanonMessageBox::Role::Destructive);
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
    // The answer is for the amplifier that was connected when the question opened.
    if (link != m_link) {
        if (!m_busy) {
            setStatus(tr("The connection changed. Nothing was sent."), true);
        }
        return false;
    }
    return !m_busy && m_loaded && m_connection && m_connection->isConnected();
}

void PowerGeniusSetupDialog::save()
{
    const auto refuseTransmitting = [this]() {
        if (transmitting()) {
            setStatus(tr("Settings can't change while transmitting."), true);
            return true;
        }
        return false;
    };
    QString error;
    QList<Change> changes = pendingChanges(&error);
    if (m_busy || !m_loaded || !m_connection || !error.isEmpty() || refuseTransmitting()) {
        return;
    }
    const auto isNetwork = [](const Change& change) { return change.key == kNetwork; };
    if (!confirmSave(std::any_of(changes.cbegin(), changes.cend(), isNetwork), !changes.isEmpty())
        || refuseTransmitting()) {
        return;
    }
    // The applet may have changed the fan profile or MEffA while the question was open.
    changes = pendingChanges(&error);
    if (!error.isEmpty()) {
        return;
    }
    // Write every group, as 4O3A's utility does: `save` also stores what the
    // amplifier accepted earlier, from an apply that was given up.
    changes.clear();
    const Records wanted = wantedRecords(&error);
    for (auto it = wanted.cbegin(); it != wanted.cend(); ++it) {
        if (it.key() != kSetup || setupIsComplete()) {
            changes.append({it.key(), it.value()});
        }
    }
    m_networkChange.clear();
    std::copy_if(changes.cbegin(), changes.cend(), std::back_inserter(m_networkChange), isNetwork);
    changes.removeIf(isNetwork);
    m_expected.clear();
    m_expectedDevice = m_device.value(QStringLiteral("info")).value(QStringLiteral("serial"));
    m_restarting = false;
    m_reconnected = false;
    m_busy = true;
    m_saving = true;
    setStatus(tr("Saving…"));
    updateState();
    writeNext(changes);
}

void PowerGeniusSetupDialog::writeNext(QList<Change> remaining)
{
    if (!m_busy || !m_connection) {
        return;
    }
    if (transmitting()) {
        abandonSave(tr("The radio or amplifier started transmitting."));
        return;
    }
    if (remaining.isEmpty()) {
        storeConfiguration();
        return;
    }
    const Change change = remaining.takeFirst();
    m_connection->requestConfig(writeCommand(change.key, change.wanted), this,
        [this, change, remaining, link = m_link](qint64 code, const QString&) {
            if (linkChanged(link)) {
                return;
            }
            if (code != 0) {
                abandonSave((code > 0 ? tr("The amplifier refused the change to %1 (%2).")
                                      : tr("The change to %1 is not confirmed (%2)."))
                                .arg(change.key, errorText(code)));
                return;
            }
            m_expected.insert(change.key, change.wanted);
            writeNext(remaining);
        });
}

void PowerGeniusSetupDialog::storeConfiguration()
{
    // The network goes last: a change could cut the link.
    if (!m_networkChange.isEmpty()) {
        const Change change = m_networkChange.takeFirst();
        m_connection->requestConfig(writeCommand(change.key, change.wanted), this,
            [this, change, link = m_link](qint64 code, const QString&) {
                if (linkChanged(link)) {
                    return;
                }
                if (code != 0) {
                    abandonSave((code > 0 ? tr("The amplifier refused the change to %1 (%2).")
                                          : tr("The change to %1 is not confirmed (%2)."))
                                    .arg(change.key, errorText(code)));
                    return;
                }
                // With DHCP the address may differ after the restart.
                m_expected.insert(change.key, m_dhcp->isChecked()
                    ? Fields{{QStringLiteral("dhcp"), QStringLiteral("true")}} : change.wanted);
                if (transmitting()) {
                    abandonSave(tr("The radio or amplifier started transmitting."));
                    return;
                }
                storeConfiguration();
            });
        return;
    }
    m_restarting = true;
    m_saveConfirmed = false;
    m_connection->requestConfig(QStringLiteral("save"), this,
        [this, link = m_link](qint64 code, const QString&) {
            if (linkChanged(link)) {
                return;
            }
            if (code > 0) {
                m_restarting = false;
                abandonSave(tr("The amplifier refused to save (%1).").arg(errorText(code)));
                return;
            }
            // Reading now would wait out a timeout for every record.
            m_busy = false;
            m_saving = false;
            m_loaded = false;
            const bool confirmed = code == 0;
            m_saveConfirmed = confirmed;
            updateState();
            setStatus((confirmed ? tr("Saved. The amplifier is restarting.")
                                 : tr("Save sent, but not confirmed. The amplifier may be restarting."))
                          + QLatin1Char(' ')
                          + tr("Its settings are read again when it reconnects. If it stays "
                               "disconnected, click Connect on the Peripherals page."), !confirmed);
            if (std::exchange(m_closeWhenDone, false) && confirmed) {
                reject();
            }
        });
}

void PowerGeniusSetupDialog::abandonSave(const QString& problem)
{
    m_problem = problem;
    m_expected.clear();
    m_networkChange.clear();
    m_busy = false;
    reload(); // m_saving is still set, so finishReading() says nothing was saved
}

bool PowerGeniusSetupDialog::transmitting() const
{
    return (m_connection && m_connection->isTransmitting())
        || (m_radioTransmitting && m_radioTransmitting());
}

bool PowerGeniusSetupDialog::linkChanged(quint64 link) const
{
    // A lost link answers what was outstanding first; linkLost() then reports it.
    return link != m_link || !m_busy || !m_connection || !m_connection->isConnected();
}

void PowerGeniusSetupDialog::linkLost()
{
    ++m_link;
    m_loaded = false;
    m_busy = false;
    m_problem.clear();
    m_networkChange.clear();
    const bool saving = std::exchange(m_saving, false);
    const bool restarting = m_restarting;
    if (!restarting) {
        m_expected.clear();
    }
    setStatus(restarting ? tr("The amplifier is restarting. Its settings are read again when it "
                              "reconnects. If it stays disconnected, click Connect on the "
                              "Peripherals page.")
              : saving   ? tr("Power Genius XL disconnected. The changes may not have been saved.")
                         : tr("Power Genius XL disconnected. Its settings are shown when it "
                              "reconnects."), !restarting);
    updateState();
    if (std::exchange(m_closeWhenDone, false) && restarting) {
        reject();
    }
}

void PowerGeniusSetupDialog::reject()
{
    if (m_saving) {
        m_closeWhenDone = true;
        setStatus(tr("Saving… This window closes when it is done."));
        return;
    }
    CanonWindow::reject();
}

} // namespace AetherSDR
