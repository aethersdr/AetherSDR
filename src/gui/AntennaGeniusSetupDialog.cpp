#include "AntennaGeniusSetupDialog.h"

#include "CanonMessageBox.h"
#include "FramelessResizer.h"
#include "GeniusSetup.h"
#include "core/AppSettings.h"
#include "core/ThemeManager.h"
#include "models/AntennaGeniusModel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHostAddress>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QTableWidget>
#include <QStyle>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <utility>

namespace AetherSDR {

using GeniusSetup::selectData;
using GeniusSetup::shownName;

namespace {

constexpr int kBandSlots = 16;
constexpr int kFirstCustomBand = 12; // to 15; undefined until given a range
constexpr int kFirstBandColumn = 1;
constexpr int kDeviceNameLength = 16;
constexpr const char* kSourceOff = "OFF"; // ours: auto=0 while the source is still AUTO

QTableWidgetItem* textItem(const QString& text)
{
    return new QTableWidgetItem(text);
}

QTableWidgetItem* checkItem(bool checked, const QString& accessibleText)
{
    auto* item = new QTableWidgetItem;
    item->setFlags((item->flags() | Qt::ItemIsUserCheckable) & ~Qt::ItemIsEditable);
    item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
    item->setData(Qt::AccessibleTextRole, accessibleText);
    item->setToolTip(accessibleText);
    return item;
}

QString cellText(const QTableWidget* table, int row, int column)
{
    const QTableWidgetItem* item = table->item(row, column);
    return item ? item->text().trimmed() : QString();
}

QString cellFlag(const QTableWidget* table, int row, int column)
{
    const QTableWidgetItem* item = table->item(row, column);
    return item && item->checkState() == Qt::Checked ? QStringLiteral("1") : QStringLiteral("0");
}

QString maskText(quint16 mask)
{
    return QStringLiteral("%1").arg(mask, 4, 16, QLatin1Char('0')).toUpper();
}

quint16 maskValue(const QString& text)
{
    return text.toUShort(nullptr, 16);
}

int idOf(const QString& key)
{
    return key.section(QLatin1Char(' '), 1, 1).toInt();
}

QList<int> idsOf(const AntennaGeniusSetupDialog::Records& records, const QString& object)
{
    QList<int> ids;
    for (auto it = records.cbegin(); it != records.cend(); ++it) {
        if (it.key().startsWith(object + QLatin1Char(' '))) {
            ids.append(idOf(it.key()));
        }
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

QString keyFor(const QString& object, int id)
{
    return QStringLiteral("%1 %2").arg(object).arg(id);
}

// Band numbers are bit positions in the antennas' masks.
bool validBand(const QString& key, const AntennaGeniusSetupDialog::Fields& fields)
{
    const int id = idOf(key);
    const auto finite = [&fields](const char* field) {
        bool ok = false;
        const double value = fields.value(QLatin1String(field)).toDouble(&ok);
        return ok && std::isfinite(value) && value >= 0.0;
    };
    return id >= 0 && id < kBandSlots && key == keyFor(QStringLiteral("band"), id)
        && finite("freq_start") && finite("freq_stop");
}

// Same setting, allowing for how the device formats it.
bool sameValue(const QString& field, const QString& a, const QString& b)
{
    static const QStringList kHex{QStringLiteral("tx"), QStringLiteral("rx"),
                                  QStringLiteral("inband"), QStringLiteral("bands"),
                                  QStringLiteral("state"), QStringLiteral("hotkey")};
    if (kHex.contains(field)) {
        return a.toULongLong(nullptr, 16) == b.toULongLong(nullptr, 16);
    }
    if (field.startsWith(QLatin1String("freq_"))) {
        return qAbs(a.toDouble() - b.toDouble()) < 0.0000005;
    }
    return a == b;
}

QTableWidget* makeTable(const QString& objectName, const QString& accessibleName,
                        const QStringList& headers)
{
    auto* table = new QTableWidget(0, static_cast<int>(headers.size()));
    table->setObjectName(objectName);
    table->setAccessibleName(accessibleName);
    table->setHorizontalHeaderLabels(headers);
    table->verticalHeader()->setDefaultSectionSize(30);
    return table;
}

} // namespace

void AntennaGeniusSetupDialog::open(AntennaGeniusModel* model, QWidget* owner)
{
    auto* window = owner->findChild<AntennaGeniusSetupDialog*>(QString(),
                                                              Qt::FindDirectChildrenOnly);
    if (!window) {
        window = new AntennaGeniusSetupDialog(model, owner);
    }
    window->m_closeWhenDone = false; // asked for again while it waited to close
    window->showAndActivate();
}

void AntennaGeniusSetupDialog::updateOpener(QPushButton* button, bool connected)
{
    const QString why = connected
        ? tr("Antenna names, bands, radio ports, outputs and device settings")
        : tr("Connect the Antenna Genius to change its settings.");
    button->setEnabled(connected);
    button->setToolTip(why);
    button->setAccessibleDescription(why);
}

AntennaGeniusSetupDialog::AntennaGeniusSetupDialog(AntennaGeniusModel* model, QWidget* parent)
    : CanonWindow(tr("Antenna Genius Setup"), parent)
    , m_model(model)
{
    setObjectName(QStringLiteral("antennaGeniusSetupDialog"));
    setAttribute(Qt::WA_DeleteOnClose);
    setModal(false);
    setReturnClicksDefault(false);
    setGeometryKey(QStringLiteral("AntennaGeniusSetupGeometry"));
    theme::setContainer(this, QStringLiteral("canon/antennaGeniusSetup"));
    setMinimumSize(760, 560);
    resize(1040, 640);
    FramelessResizer::install(this);
    applyCanonSheet(bodyWidget(), [] { return GeniusSetup::styleSheet(); });

    auto* root = new QVBoxLayout(bodyWidget());
    root->setContentsMargins(14, 12, 14, 14);
    root->setSpacing(8);
    root->addWidget(makeCanonHeader(tr("Antenna Genius Setup")));

    m_notice = new QLabel;
    m_notice->setObjectName(QStringLiteral("agSetupNotice"));
    m_notice->setWordWrap(true);
    m_notice->setProperty("tone", QStringLiteral("warning"));
    m_notice->hide();
    root->addWidget(m_notice);

    m_tabs = new QTabWidget;
    m_tabs->setObjectName(QStringLiteral("agSetupTabs"));
    m_tabs->tabBar()->setObjectName(QStringLiteral("agSetupTabBar"));
    m_tabs->tabBar()->setAccessibleName(tr("Antenna Genius settings pages"));
    m_tabs->addTab(buildAntennasTab(), tr("Antennas"));
    m_tabs->addTab(buildBandsTab(), tr("Bands"));
    m_tabs->addTab(buildPortsTab(), tr("Radio Ports"));
    m_tabs->addTab(buildOutputsTab(), tr("Outputs"));
    m_tabs->addTab(buildDeviceTab(), tr("Device"));
    m_tabs->addTab(buildAdvancedTab(), tr("Advanced"));
    root->addWidget(m_tabs, 1);

    auto* footer = new QHBoxLayout;
    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("agSetupStatus"));
    m_status->setWordWrap(true);
    m_status->setTextFormat(Qt::PlainText); // it can quote a file or the device
    footer->addWidget(m_status, 1);
    m_reload = new QPushButton(tr("Reload"));
    m_reload->setObjectName(QStringLiteral("agSetupReload"));
    m_reload->setAccessibleDescription(
        tr("Read the settings from the device again. Changes not applied are lost."));
    m_reload->setToolTip(m_reload->accessibleDescription());
    footer->addWidget(m_reload);
    m_apply = new QPushButton(tr("Apply"));
    m_apply->setObjectName(QStringLiteral("agSetupApply"));
    footer->addWidget(m_apply);
    root->addLayout(footer);

    connect(m_reload, &QPushButton::clicked, this, [this]() { reload(); });
    connect(m_apply, &QPushButton::clicked, this, &AntennaGeniusSetupDialog::apply);

    if (m_model) {
        connect(m_model, &AntennaGeniusModel::connected, this, [this]() {
            m_connectingTo.clear();
            saveConnectedUnit();
            ++m_link;
            reload();
        });
        connect(m_model, &AntennaGeniusModel::disconnected, this,
                &AntennaGeniusSetupDialog::linkLost);
        connect(m_model, &AntennaGeniusModel::connectionError, this, [this](const QString& reason) {
            if (const QString unit = std::exchange(m_connectingTo, QString()); !unit.isEmpty()) {
                setStatus(tr("Could not connect to %1: %2. If it needs an access code, connect it in "
                             "Radio Setup, on the Peripherals page.").arg(unit, reason), true);
            }
            // The socket reports the error before it leaves the connecting state.
            QTimer::singleShot(0, this, &AntennaGeniusSetupDialog::showUnits);
        });
        connect(m_model, &AntennaGeniusModel::deviceDiscovered,
                this, &AntennaGeniusSetupDialog::showUnits);
        connect(m_model, &AntennaGeniusModel::deviceLost,
                this, &AntennaGeniusSetupDialog::showUnits);
        connect(m_model, &AntennaGeniusModel::deviceChanged,
                this, &AntennaGeniusSetupDialog::showUnits);
        connect(m_model, &AntennaGeniusModel::attemptStarted,
                this, &AntennaGeniusSetupDialog::attemptStarted);
        connect(m_model, &AntennaGeniusModel::operatorDisconnected,
                this, [this]() { m_saveOnConnect.reset(); });
        connect(m_model, &AntennaGeniusModel::deviceInfoChanged,
                this, &AntennaGeniusSetupDialog::showUnits);
    }
    m_populating = false;
    reload();
}

// ── Protocol ────────────────────────────────────────────────────────────────

QPair<QString, AntennaGeniusSetupDialog::Fields>
AntennaGeniusSetupDialog::parseRecord(const QString& line)
{
    static const QRegularExpression head(QStringLiteral(R"(^\s*(\w+)(?:\s+(\d+))?(?=\s|$))"));
    static const QRegularExpression pair(QStringLiteral(R"((\w+)=(\S*))"));
    const QRegularExpressionMatch match = head.match(line);
    if (!match.hasMatch()) {
        return {};
    }
    Fields fields;
    auto it = pair.globalMatch(line);
    while (it.hasNext()) {
        const QRegularExpressionMatch field = it.next();
        fields.insert(field.captured(1), field.captured(2));
    }
    const QString key = match.captured(2).isEmpty()
        ? match.captured(1) : match.captured(1) + QLatin1Char(' ') + match.captured(2);
    return {key, fields};
}

QString AntennaGeniusSetupDialog::setCommand(const QString& key, const Fields& current,
                                             const Fields& wanted)
{
    bool changed = false;
    QStringList partial;
    QStringList whole;
    for (auto it = wanted.cbegin(); it != wanted.cend(); ++it) {
        const QString assignment = it.key() + QLatin1Char('=') + it.value();
        whole.append(assignment);
        if (!current.contains(it.key()) || !sameValue(it.key(), current.value(it.key()), it.value())) {
            changed = true;
            partial.append(assignment);
        }
    }
    if (!changed) {
        return {};
    }
    const QString object = key.section(QLatin1Char(' '), 0, 0);
    const auto changes = [&](const QString& field) {
        return wanted.contains(field) && wanted.value(field) != current.value(field);
    };
    if (object == QLatin1String("port")
        && (changes(QStringLiteral("auto")) || changes(QStringLiteral("source")))) {
        // The reported source and band can be detected ones, not the stored
        // setting, so what matches them is sent too. The device refuses auto=1
        // without source=AUTO.
        partial = whole;
        if (wanted.value(QStringLiteral("auto")) == QLatin1String("1")) {
            partial.append(QStringLiteral("source=AUTO"));
        }
    } else if (object == QLatin1String("network") && changes(QStringLiteral("dhcp"))) {
        // Likewise, the reported address can be a lease.
        partial = whole;
        if (!changes(QStringLiteral("auth"))) {
            partial.removeIf([](const QString& field) {
                return field.startsWith(QLatin1String("auth="));
            });
        }
    }
    // These document every field as required; the others take any subset.
    static const QStringList kWhole{QStringLiteral("flex"), QStringLiteral("group"),
                                    QStringLiteral("output"), QStringLiteral("stack")};
    const QString id = key.section(QLatin1Char(' '), 1, 1);
    return object + QStringLiteral(" set ") + (id.isEmpty() ? QString() : id + QLatin1Char(' '))
        + (kWhole.contains(object) ? whole : partial).join(QLatin1Char(' '));
}

QString AntennaGeniusSetupDialog::deviceName(const QString& text)
{
    return GeniusSetup::deviceName(text);
}

QString AntennaGeniusSetupDialog::errorText(int code)
{
    switch (code) {
    case AntennaGeniusModel::kConfigNoReply: return tr("no reply");
    case AntennaGeniusModel::kConfigBadReply: return tr("unreadable reply");
    case 0x01: return tr("invalid command format");
    case 0x10: return tr("command not supported");
    case 0x20: return tr("invalid value");
    case 0xff: return tr("not authorized");
    default:   return tr("error 0x%1").arg(code, 0, 16);
    }
}

void AntennaGeniusSetupDialog::reload(const QString& doneMessage)
{
    if (m_busy) {
        return;
    }
    if (!m_model || !m_model->isConnected()
        || AntennaGeniusModel::isShackSwitch(m_model->connectedDevice())) {
        m_loaded = false;
        setStatus(tr("Connect an Antenna Genius to see its settings."), true);
        updateState();
        return;
    }
    m_busy = true;
    m_device.clear();
    m_radios.clear();
    m_stackPeers.clear();
    m_unread.clear();
    m_unreadCommands.clear();
    m_restarting = false;
    setStatus(m_closeWhenDone ? tr("Applying… This window closes when it is done.")
                              : tr("Reading settings…"));
    updateState();
    // `info get` goes first: its reply says whether to read Port B too.
    readNext({{QStringLiteral("info get"), false},    {QStringLiteral("antenna list"), true},
              {QStringLiteral("band list"), true},    {QStringLiteral("port get 1"), false},
              {QStringLiteral("flex get 1"), false},  {QStringLiteral("flex list"), true},
              {QStringLiteral("group list"), true},   {QStringLiteral("output list"), true},
              {QStringLiteral("conf get"), false},    {QStringLiteral("network get"), false},
              {QStringLiteral("stack get"), false},   {QStringLiteral("stack list"), true}},
             doneMessage);
}

void AntennaGeniusSetupDialog::readNext(QList<QPair<QString, bool>> remaining,
                                        const QString& doneMessage)
{
    if (!m_busy || !m_model) {
        return; // the link dropped
    }
    if (remaining.isEmpty()) {
        finishReading(doneMessage);
        return;
    }
    const auto [command, list] = remaining.takeFirst();
    m_model->requestConfig(command, list, this,
        [this, command = command, remaining, doneMessage, link = m_link](
            int code, const QStringList& lines) mutable {
            if (linkChanged(link)) {
                return;
            }
            if (code != 0) {
                m_unreadCommands.append(command);
                m_unread.append(QStringLiteral("%1 (%2)").arg(command, errorText(code)));
            }
            bool badBand = false;
            for (const QString& line : lines) {
                const auto [key, fields] = parseRecord(line);
                if (key.isEmpty()) {
                    continue;
                }
                if (command == QLatin1String("band list") && !validBand(key, fields)) {
                    badBand = true;
                    continue;
                }
                if (command == QLatin1String("flex list")) {
                    m_radios.append(fields);
                } else if (command == QLatin1String("stack list")) {
                    m_stackPeers.append(fields);
                } else {
                    m_device.insert(key, fields);
                }
            }
            if (badBand) {
                m_unreadCommands.append(command);
                m_unread.append(QStringLiteral("%1 (%2)").arg(
                    command, errorText(AntennaGeniusModel::kConfigBadReply)));
            }
            if (command == QLatin1String("info get")) {
                const Fields info = m_device.value(QStringLiteral("info"));
                // An address-only connection has only guessed the port count.
                const int ports = info.contains(QStringLiteral("ports"))
                    ? info.value(QStringLiteral("ports")).toInt()
                    : m_model->connectedDevice().radioPorts;
                if (ports > 1) {
                    remaining.prepend({QStringLiteral("flex get 2"), false});
                    remaining.prepend({QStringLiteral("port get 2"), false});
                }
            }
            readNext(remaining, doneMessage);
        });
}

bool AntennaGeniusSetupDialog::unread(const QString& key) const
{
    return !m_device.contains(key)
        && std::any_of(m_unreadCommands.cbegin(), m_unreadCommands.cend(),
                       [&key](const QString& command) {
        const QStringList words = command.split(QLatin1Char(' ')); // "port get 1", "antenna list"
        const QString id = words.value(2);
        return key == words.first() + (id.isEmpty() ? QString() : QLatin1Char(' ') + id)
            || (id.isEmpty() && key.startsWith(words.first() + QLatin1Char(' ')));
    });
}

QStringList AntennaGeniusSetupDialog::settingsNotKept() const
{
    QStringList notKept;
    for (auto it = m_lastWanted.cbegin(); it != m_lastWanted.cend(); ++it) {
        const Fields now = m_device.value(it.key());
        if (now.isEmpty() && (it->value(QStringLiteral("in_use")) == QLatin1String("0")
                              || unread(it.key()))) {
            continue; // no longer listed once removed, or reported as unread instead
        }
        for (auto field = it->cbegin(); field != it->cend(); ++field) {
            if (!sameValue(field.key(), now.value(field.key()), field.value())) {
                notKept.append(it.key() + QLatin1Char(' ') + field.key());
            }
        }
    }
    return notKept;
}

void AntennaGeniusSetupDialog::finishReading(const QString& doneMessage)
{
    m_loaded = true;
    populate();
    const QStringList notKept = settingsNotKept();
    const bool unconfirmed = std::any_of(m_lastWanted.keyBegin(), m_lastWanted.keyEnd(),
                                         [this](const QString& key) { return unread(key); });
    m_lastWanted.clear();
    QStringList problems;
    if (std::exchange(m_failed, false)) {
        problems.append(doneMessage);
    }
    if (!notKept.isEmpty()) {
        problems.append(tr("The Antenna Genius did not keep: %1.").arg(notKept.join(QStringLiteral(", "))));
    }
    const bool applied = problems.isEmpty() && !unconfirmed;
    if (!m_unread.isEmpty()) {
        problems.append(tr("Could not read: %1.").arg(m_unread.join(QStringLiteral(", "))));
    }
    // The network change goes out last and alone: it can restart the device,
    // which would leave everything before it unchecked.
    if (const QString network = std::exchange(m_networkCommand, QString()); !network.isEmpty()) {
        if (applied && !m_model->isTransmitting()) {
            sendNetworkChange(network);
            return;
        }
        if (applied) {
            problems.append(tr("A port started transmitting."));
        }
        problems.append(tr("The network change was not sent."));
    }
    m_busy = false;
    m_writing = false;
    if (!problems.isEmpty()) {
        setStatus(problems.join(QLatin1Char(' ')), true);
    } else {
        setStatus(doneMessage.isEmpty() ? tr("Settings read from the device.") : doneMessage);
    }
    updateState();
    if (std::exchange(m_closeWhenDone, false) && problems.isEmpty()) {
        reject();
    }
}

bool AntennaGeniusSetupDialog::linkChanged(quint64 link) const
{
    // A lost link answers what was outstanding first; linkLost() then reports it.
    return link != m_link || !m_busy || !m_model || !m_model->isConnected();
}

void AntennaGeniusSetupDialog::linkLost()
{
    ++m_link;
    m_loaded = false;
    m_busy = false;
    m_failed = false;
    m_lastWanted.clear();
    m_networkCommand.clear();
    const bool writing = std::exchange(m_writing, false);
    const bool restarting = std::exchange(m_restarting, false);
    setStatus(restarting ? tr("The Antenna Genius disconnected to restart. Its settings are read again "
                              "when it reconnects.")
              : writing  ? tr("Antenna Genius disconnected. Some changes may not have been applied.")
                         : tr("Antenna Genius disconnected."), true);
    updateState();
    if (std::exchange(m_closeWhenDone, false) && restarting) {
        reject();
    }
}

void AntennaGeniusSetupDialog::awaitRestart(const QString& message, bool confirmed)
{
    // Reading now would wait out a timeout for every record.
    m_busy = false;
    m_writing = false;
    m_loaded = false;
    updateState();
    setStatus(message + QLatin1Char(' ')
                  + tr("Its settings are read again when it reconnects, or click Reload."), !confirmed);
    if (std::exchange(m_closeWhenDone, false) && confirmed) {
        reject();
    }
}

void AntennaGeniusSetupDialog::reject()
{
    if (m_writing) {
        m_closeWhenDone = true;
        setStatus(tr("Applying… This window closes when it is done."));
        return;
    }
    CanonWindow::reject();
}

// ── Pages ───────────────────────────────────────────────────────────────────

QWidget* AntennaGeniusSetupDialog::buildAntennasTab()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    auto* row = new QHBoxLayout;
    auto* label = new QLabel(tr("Band permissions for:"));
    m_permission = new QComboBox;
    m_permission->setObjectName(QStringLiteral("agSetupPermission"));
    m_permission->setAccessibleName(tr("Band permission shown in the table"));
    m_permission->addItems({tr("Transmit"), tr("Receive"), tr("In-band")});
    label->setBuddy(m_permission);
    row->addWidget(label);
    row->addWidget(m_permission);
    row->addStretch();
    layout->addLayout(row);
    auto* hint = new QLabel(tr("Allow transmit only where a suitable antenna is connected. "
                               "Double-click a name to change it."));
    hint->setWordWrap(true);
    layout->addWidget(hint);
    m_antennas = makeTable(QStringLiteral("agSetupAntennas"),
                           tr("Antenna names and band permissions"), {tr("Name")});
    layout->addWidget(m_antennas, 1);
    connect(m_permission, &QComboBox::currentIndexChanged, this,
            &AntennaGeniusSetupDialog::showPermissions);
    connect(m_antennas, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (m_populating) {
            return;
        }
        if (item->column() >= kFirstBandColumn) {
            const int antenna = m_antennas->item(item->row(), 0)->data(Qt::UserRole).toInt();
            const int band = m_bandColumns.at(item->column() - kFirstBandColumn).first;
            const quint16 bit = static_cast<quint16>(1U << band);
            quint16& mask = m_masks[antenna][static_cast<size_t>(m_permission->currentIndex())];
            mask = static_cast<quint16>(item->checkState() == Qt::Checked ? mask | bit : mask & ~bit);
        }
        updateState();
    });
    return page;
}

QWidget* AntennaGeniusSetupDialog::buildBandsTab()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    m_bands = makeTable(QStringLiteral("agSetupBands"), tr("Band names and edges"),
                        {tr("Name"), tr("Start (MHz)"), tr("Stop (MHz)")});
    m_bands->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    layout->addWidget(m_bands, 1);
    auto* reset = new QPushButton(tr("Restore Default Bands…"));
    reset->setObjectName(QStringLiteral("agSetupBandInit"));
    markCanonDestructive(reset);
    layout->addWidget(reset, 0, Qt::AlignLeft);
    connect(m_bands, &QTableWidget::itemChanged, this, [this]() { updateState(); });
    connect(reset, &QPushButton::clicked, this, [this]() {
        runMaintenance(QStringLiteral("band init"), tr("Restore Default Bands"),
                       tr("Replace every band name and edge in the Antenna Genius with the factory "
                          "defaults? Changes not applied are lost."), tr("Restore Bands"));
    });
    return page;
}

QWidget* AntennaGeniusSetupDialog::buildPortsTab()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    auto* columns = new QHBoxLayout; // stacked, the ports would not fit the minimum height
    layout->addLayout(columns);
    for (int index = 0; index < 2; ++index) {
        PortWidgets& port = m_ports[static_cast<size_t>(index)];
        const QString name = index == 0 ? tr("Port A") : tr("Port B");
        const auto combo = [this, &name, index](const char* id, const QString& what) {
            auto* box = new QComboBox;
            box->setObjectName(QStringLiteral("agSetupPort%1%2").arg(index + 1).arg(QLatin1String(id)));
            box->setAccessibleName(QStringLiteral("%1 %2").arg(name, what));
            connect(box, &QComboBox::currentIndexChanged, this, [this]() { updateState(); });
            return box;
        };
        auto* group = new QGroupBox(name);
        auto* form = new QFormLayout(group);
        port.source = combo("Source", tr("band source"));
        for (const char* source : {"AUTO", "FLEX", "BCD", "P2P", "MANUAL"}) {
            port.source->addItem(QLatin1String(source), QLatin1String(source));
        }
        port.band = combo("Band", tr("manual band"));
        port.radio = combo("Radio", tr("FlexRadio"));
        port.antenna = combo("RadioAntenna", tr("radio antenna connector"));
        port.ptt = combo("Ptt", tr("PTT source"));
        port.ptt->addItem(tr("LAN"), QStringLiteral("LAN"));
        port.ptt->addItem(tr("RCA"), QStringLiteral("RCA"));
        port.live = new QLabel;
        form->addRow(tr("Band source:"), port.source);
        form->addRow(tr("Manual band:"), port.band);
        form->addRow(tr("FlexRadio:"), port.radio);
        form->addRow(tr("Connected to:"), port.antenna);
        form->addRow(tr("PTT source:"), port.ptt);
        form->addRow(tr("Now:"), port.live);
        port.live->setWordWrap(true);
        columns->addWidget(group, 1);
    }
    layout->addStretch();
    return page;
}

QWidget* AntennaGeniusSetupDialog::buildOutputsTab()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    m_outputsHint = new QLabel(tr("The Antenna Genius reports no output groups or outputs. "
                                  "They need an output module (OM). Initialize the outputs once before "
                                  "adding the first group. Clear In use to remove one."));
    m_outputsHint->setWordWrap(true);
    layout->addWidget(m_outputsHint);
    m_groups = makeTable(QStringLiteral("agSetupGroups"), tr("Output groups"),
                         {tr("In use"), tr("Group name"), tr("Mode (ANT/BAND)"), tr("Antenna"),
                          tr("Bands (hex)"), tr("Allow none")});
    m_outputs = makeTable(QStringLiteral("agSetupOutputs"), tr("Outputs"),
                          {tr("In use"), tr("Output name"), tr("Group"), tr("Relays (hex)"),
                           tr("Hotkey (hex)"), tr("Toggle")});
    for (QTableWidget* table : {m_groups, m_outputs}) {
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        layout->addWidget(table, 1);
        connect(table, &QTableWidget::itemChanged, this, [this]() { updateState(); });
    }
    auto* row = new QHBoxLayout;
    m_addGroup = new QPushButton(tr("Add Group"));
    m_addGroup->setObjectName(QStringLiteral("agSetupAddGroup"));
    m_addOutput = new QPushButton(tr("Add Output"));
    m_addOutput->setObjectName(QStringLiteral("agSetupAddOutput"));
    row->addWidget(m_addGroup);
    row->addWidget(m_addOutput);
    row->addStretch();
    const auto nextId = [](const QTableWidget* table) {
        int id = 0;
        for (int i = 0; i < table->rowCount(); ++i) {
            id = std::max(id, table->item(i, 0)->data(Qt::UserRole).toInt());
        }
        return id + 1;
    };
    connect(m_addGroup, &QPushButton::clicked, this, [this, nextId]() {
        const int id = nextId(m_groups);
        addGroupRow(id, {{QStringLiteral("in_use"), QStringLiteral("1")},
                         {QStringLiteral("name"), QStringLiteral("Group_%1").arg(id)},
                         {QStringLiteral("mode"), QStringLiteral("ANT")},
                         {QStringLiteral("antenna"), QStringLiteral("1")},
                         {QStringLiteral("allow_none"), QStringLiteral("1")}});
        updateState();
    });
    connect(m_addOutput, &QPushButton::clicked, this, [this, nextId]() {
        const int id = nextId(m_outputs);
        addOutputRow(id, {{QStringLiteral("in_use"), QStringLiteral("1")},
                          {QStringLiteral("name"), QStringLiteral("Output_%1").arg(id)},
                          {QStringLiteral("group"), m_groups->item(0, 0)->data(Qt::UserRole).toString()},
                          {QStringLiteral("state"), QStringLiteral("00")},
                          {QStringLiteral("hotkey"), QStringLiteral("0")},
                          {QStringLiteral("trx"), QStringLiteral("0")}});
        updateState();
    });
    auto* init = new QPushButton(tr("Initialize Outputs…"));
    init->setObjectName(QStringLiteral("agSetupOutputInit"));
    markCanonDestructive(init);
    row->addWidget(init);
    layout->addLayout(row);
    connect(init, &QPushButton::clicked, this, [this]() {
        runMaintenance(QStringLiteral("output init"), tr("Initialize Outputs"),
                       tr("Reset every output group and output in the Antenna Genius? Existing output "
                          "settings, and changes not applied, are lost."), tr("Initialize"));
    });
    return page;
}

QWidget* AntennaGeniusSetupDialog::buildDeviceTab()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    m_info = new QLabel;
    m_info->setObjectName(QStringLiteral("agSetupInfo"));
    m_info->setWordWrap(true);
    layout->addWidget(m_info);
    layout->addWidget(buildUnitsCard());

    const auto edit = [this](const char* id, const QString& name) {
        auto* line = new QLineEdit;
        line->setObjectName(QLatin1String(id));
        line->setAccessibleName(name);
        connect(line, &QLineEdit::textChanged, this, [this]() { updateState(); });
        return line;
    };
    const auto combo = [this](const char* id, const QString& name) {
        auto* box = new QComboBox;
        box->setObjectName(QLatin1String(id));
        box->setAccessibleName(name);
        connect(box, &QComboBox::currentIndexChanged, this, [this]() { updateState(); });
        return box;
    };
    const auto check = [this](const char* id, const QString& text) {
        auto* box = new QCheckBox(text);
        box->setObjectName(QLatin1String(id));
        connect(box, &QCheckBox::toggled, this, [this]() { updateState(); });
        return box;
    };

    m_deviceSettings = new QWidget;
    auto* columns = new QHBoxLayout(m_deviceSettings);
    columns->setContentsMargins(0, 0, 0, 0);
    auto* left = new QVBoxLayout;
    auto* general = new QGroupBox(tr("General"));
    auto* generalForm = new QFormLayout(general);
    m_name = edit("agSetupName", tr("Device name"));
    m_name->setMaxLength(kDeviceNameLength);
    generalForm->addRow(tr("Name:"), m_name);
    left->addWidget(general);

    auto* stack = new QGroupBox(tr("Stack"));
    auto* stackForm = new QFormLayout(stack);
    m_stackInUse = check("agSetupStackInUse", tr("Stack with another Antenna Genius"));
    m_stackSerial = combo("agSetupStackSerial", tr("Stacked device"));
    m_stackMode = combo("agSetupStackMode", tr("Stack mode"));
    m_stackMode->addItem(tr("A/B switch"), QStringLiteral("0"));
    m_stackMode->addItem(tr("Using ports 7 and 8"), QStringLiteral("1"));
    stackForm->addRow(m_stackInUse);
    stackForm->addRow(tr("Device:"), m_stackSerial);
    stackForm->addRow(tr("Mode:"), m_stackMode);
    left->addWidget(stack);
    left->addStretch();
    columns->addLayout(left, 1);

    auto* network = new QGroupBox(tr("Network"));
    auto* networkForm = new QFormLayout(network);
    m_dhcp = check("agSetupDhcp", tr("Get the address automatically (DHCP)"));
    m_address = edit("agSetupAddress", tr("IP address"));
    m_netmask = edit("agSetupNetmask", tr("Network mask"));
    m_gateway = edit("agSetupGateway", tr("Gateway"));
    m_authCode = edit("agSetupAuthCode", tr("Remote access code"));
    m_authCode->setEchoMode(QLineEdit::Password);
    networkForm->addRow(m_dhcp);
    networkForm->addRow(tr("IP address:"), m_address);
    networkForm->addRow(tr("Network mask:"), m_netmask);
    networkForm->addRow(tr("Gateway:"), m_gateway);
    networkForm->addRow(tr("Remote access code:"), m_authCode);
    auto* right = new QVBoxLayout;
    right->addWidget(network);
    right->addStretch();
    columns->addLayout(right, 1);
    layout->addWidget(m_deviceSettings);
    layout->addStretch();
    return page;
}

QWidget* AntennaGeniusSetupDialog::buildUnitsCard()
{
    auto* card = new QGroupBox(tr("Antenna Genius units"));
    auto* layout = new QVBoxLayout(card);
    m_unitTable = makeTable(QStringLiteral("agSetupUnits"), tr("Antenna Genius units"),
                            {tr("Name"), tr("Address"), tr("Status")});
    m_unitTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_unitTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_unitTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_unitTable->setTabKeyNavigation(false);
    m_unitTable->verticalHeader()->hide();
    m_unitTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_unitTable->setFixedHeight(126);
    layout->addWidget(m_unitTable);

    auto* row = new QHBoxLayout;
    auto* hint = new QLabel(tr("Units found on the network and the address saved on the Peripherals "
                               "page. A unit you connect to becomes the saved one."));
    hint->setWordWrap(true);
    row->addWidget(hint, 1);
    m_connectUnit = new QPushButton(tr("Connect"));
    m_connectUnit->setObjectName(QStringLiteral("agSetupConnectUnit"));
    m_connectUnit->setAccessibleName(tr("Connect to the selected Antenna Genius"));
    row->addWidget(m_connectUnit);
    layout->addLayout(row);

    connect(m_unitTable, &QTableWidget::currentCellChanged, this,
            &AntennaGeniusSetupDialog::updateConnectButton);
    connect(m_connectUnit, &QPushButton::clicked, this, &AntennaGeniusSetupDialog::connectUnit);
    return card;
}

QList<AntennaGeniusSetupDialog::Unit> AntennaGeniusSetupDialog::units() const
{
    QList<Unit> list;
    if (!m_model) {
        return list;
    }
    const AgDeviceInfo current = m_model->connectedDevice();
    const bool active = (m_model->isConnected() || m_model->isConnecting())
        && !AntennaGeniusModel::isShackSwitch(current);
    const auto hostOf = [](const AgDeviceInfo& info) {
        return info.host.isEmpty() ? info.ip.toString() : info.host;
    };
    const auto add = [&](const AgDeviceInfo& info, bool live, bool byAddress) {
        Unit unit;
        unit.name = shownName(info.name);
        unit.serial = byAddress ? QString() : info.serial;
        unit.host = hostOf(info);
        unit.port = info.port;
        unit.live = live;
        unit.state = live ? (m_model->isConnected() ? tr("Connected") : tr("Connecting…"))
            : byAddress ? tr("Saved address") : tr("Found on network");
        list.append(unit);
    };
    const auto listed = [&](const QString& host, quint16 port) {
        return std::any_of(list.cbegin(), list.cend(), [&](const Unit& unit) {
            return unit.host.compare(host, Qt::CaseInsensitive) == 0 && unit.port == port;
        });
    };
    bool shown = false;
    for (const AgDeviceInfo& info : m_model->discoveredDevices()) {
        // A connection by address is listed too, under a made-up serial.
        if (info.ip.isNull() || AntennaGeniusModel::isShackSwitch(info)
            || AntennaGeniusModel::isPlaceholderSerial(info.serial)) {
            continue;
        }
        const bool live = active && (info.serial == current.serial
                                     || (info.ip == current.ip && info.port == current.port));
        shown = shown || live;
        add(info, live, false);
    }
    if (active && !shown) {
        add(current, true, true);
    }
    const auto& settings = AppSettings::instance();
    AgDeviceInfo saved;
    const QString host = settings.value("AG_ManualIp", QString()).toString().trimmed();
    saved.ip = QHostAddress(host);
    saved.host = saved.ip.isNull() ? host : QString();
    saved.port = static_cast<quint16>(settings.value("AG_ManualPort", 9007).toUInt());
    saved.name = tr("Antenna Genius");
    if (!host.isEmpty() && !listed(host, saved.port)) {
        add(saved, false, true);
    }
    return list;
}

void AntennaGeniusSetupDialog::showUnits()
{
    const QList<Unit> now = units();
    const bool same = std::equal(now.cbegin(), now.cend(), m_units.cbegin(), m_units.cend(),
                                 [](const Unit& a, const Unit& b) {
        return a.name == b.name && a.serial == b.serial && a.address() == b.address() && a.state == b.state;
    });
    if (!same) {
        // Beacons arrive all the time: keep the operator's selection by address.
        const int before = m_unitTable->currentRow();
        const Unit selected = before >= 0 && before < m_units.size() ? m_units[before] : Unit{};
        const QSignalBlocker blocker(m_unitTable);
        m_unitTable->setRowCount(static_cast<int>(now.size()));
        int select = -1;
        bool chosen = false;
        for (int row = 0; row < now.size(); ++row) {
            m_unitTable->setItem(row, 0, textItem(now[row].name));
            m_unitTable->setItem(row, 1, textItem(now[row].address()));
            m_unitTable->setItem(row, 2, textItem(now[row].state));
            if (before >= 0 && (selected.serial.isEmpty() ? now[row].address() == selected.address()
                                                          : now[row].serial == selected.serial)) {
                select = row;
                chosen = true;
            } else if (!chosen && (select < 0 && now[row].live)) {
                select = row;
            }
        }
        m_units = now;
        m_unitTable->setCurrentCell(select, select < 0 ? -1 : 0);
    }
    updateConnectButton();
}

void AntennaGeniusSetupDialog::updateConnectButton()
{
    const int row = m_unitTable->currentRow();
    const bool chosen = row >= 0 && row < m_units.size();
    const QString why = m_units.isEmpty() ? tr("No Antenna Genius found on the network.")
        : !chosen             ? tr("Select a unit first.")
        : m_units[row].live   ? tr("This unit is in use.")
        : m_writing           ? tr("Wait until the changes are applied.")
                              : QString();
    m_connectUnit->setEnabled(why.isEmpty());
    m_connectUnit->setToolTip(why);
    m_connectUnit->setAccessibleDescription(why);
}

void AntennaGeniusSetupDialog::connectUnit()
{
    const int row = m_unitTable->currentRow();
    if (!m_model || m_writing || row < 0 || row >= m_units.size() || m_units[row].live) {
        return;
    }
    const Unit unit = m_units[row]; // the list can change while a question is open
    const QString name = QStringLiteral("%1 (%2)").arg(unit.name, unit.address());
    if (refuseWhileTransmitting()) {
        return;
    }
    QStringList losses;
    QString error;
    if (m_loaded && !m_busy && (!pendingChanges(&error).isEmpty() || !error.isEmpty())) {
        losses.append(tr("The changes you have not applied are lost."));
    }
    // A saved address that nothing announces is listed nowhere else.
    for (const Unit& other : std::as_const(m_units)) {
        if (other.serial.isEmpty() && other.address() != unit.address()) {
            losses.append(tr("It replaces the saved address %1, which was not found on the network.")
                              .arg(other.address()));
        }
    }
    if (!losses.isEmpty()
        && !ask(tr("Connect to Another Unit"),
                tr("Connect to %1?").arg(name) + QLatin1Char(' ') + losses.join(QLatin1Char(' ')),
                tr("Connect"))) {
        return;
    }
    if (!m_model || m_writing || refuseWhileTransmitting()) {
        return;
    }
    const QList<AgDeviceInfo> found = m_model->discoveredDevices();
    const auto device = std::find_if(found.cbegin(), found.cend(), [&unit](const AgDeviceInfo& info) {
        return !unit.serial.isEmpty() && info.serial == unit.serial;
    });
    // Connect only to the address the operator saw and chose.
    if (device != found.cend() && (device->ip.toString() != unit.host || device->port != unit.port)) {
        showUnits();
        setStatus(tr("The address of %1 has changed. Check it and click Connect again.").arg(unit.name),
                  true);
        return;
    }
    m_connectingTo = name;
    m_attemptStarted = false;
    m_saveOnConnect = unit;
    if (device != found.cend()) {
        m_model->connectToDevice(*device);
    } else {
        m_model->connectToAddress(unit.host, unit.port);
    }
    if (m_connectingTo.isEmpty()) {
        return; // failed at once, and connectionError has said why
    }
    if (!m_attemptStarted) {
        m_connectingTo.clear();
        m_saveOnConnect.reset();
        setStatus(tr("Could not connect to %1: the Antenna Genius is still being removed on the "
                     "Peripherals page. Try again in a moment.").arg(name), true);
        return;
    }
    setStatus(tr("Connecting to %1…").arg(name));
    showUnits();
}

void AntennaGeniusSetupDialog::attemptStarted(const QString& host)
{
    m_attemptStarted = true;
    // A retry of the chosen unit still saves it; another target does not.
    if (m_saveOnConnect && (m_saveOnConnect->host.compare(host, Qt::CaseInsensitive) != 0
                            || m_saveOnConnect->port != m_model->connectedDevice().port)) {
        m_saveOnConnect.reset();
        m_connectingTo.clear();
    }
    showUnits();
}

void AntennaGeniusSetupDialog::saveConnectedUnit()
{
    const std::optional<Unit> unit = std::exchange(m_saveOnConnect, std::nullopt);
    if (!unit) {
        return;
    }
    // The one saved target, also set by Connect on the Peripherals page.
    auto& settings = AppSettings::instance();
    settings.setValue("AG_ManualIp", unit->host);
    settings.setValue("AG_ManualPort", QString::number(unit->port));
    settings.save();
}

QWidget* AntennaGeniusSetupDialog::buildAdvancedTab()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    const auto hint = [](const QString& text) {
        auto* label = new QLabel(text);
        label->setWordWrap(true);
        return label;
    };

    auto* sharing = new QGroupBox(tr("Both ports on one band"));
    auto* sharingLayout = new QVBoxLayout(sharing);
    m_bandProtection = new QCheckBox(tr("Band protection"));
    m_bandProtection->setObjectName(QStringLiteral("agSetupBandProtection"));
    const QString protectionHint =
        tr("Inhibits the second port when both are on one band. Leave it on for SO2R. Turn it "
           "off for diversity reception, where both ports have to share a band.");
    m_bandProtection->setAccessibleDescription(protectionHint);
    connect(m_bandProtection, &QCheckBox::toggled, this, [this]() { updateState(); });
    sharingLayout->addWidget(m_bandProtection);
    m_bandProtectionHint = hint(protectionHint);
    sharingLayout->addWidget(m_bandProtectionHint);

    m_inbandPort = new QComboBox;
    m_inbandPort->setObjectName(QStringLiteral("agSetupInbandPort"));
    m_inbandPort->setAccessibleName(tr("In-band port"));
    m_inbandPort->addItem(tr("Not configured"), QStringLiteral("0"));
    m_inbandPort->addItem(tr("Port A"), QStringLiteral("1"));
    m_inbandPort->addItem(tr("Port B"), QStringLiteral("2"));
    const QString inbandHint =
        tr("This port offers only the antennas marked In-band on the Antennas page, and the other "
           "port no longer offers them.");
    m_inbandPort->setAccessibleDescription(inbandHint);
    connect(m_inbandPort, &QComboBox::currentIndexChanged, this, [this]() { updateState(); });
    auto* inbandForm = new QFormLayout;
    inbandForm->addRow(tr("In-band port:"), m_inbandPort);
    sharingLayout->addLayout(inbandForm);
    sharingLayout->addWidget(hint(inbandHint));
    layout->addWidget(sharing);

    const auto addButtonRow = [&](const QString& title, const QString& text,
                                  std::initializer_list<QPushButton*> buttons) {
        auto* group = new QGroupBox(title);
        auto* groupLayout = new QVBoxLayout(group);
        groupLayout->addWidget(hint(text));
        auto* row = new QHBoxLayout;
        for (QPushButton* button : buttons) {
            row->addWidget(button);
        }
        row->addStretch();
        groupLayout->addLayout(row);
        layout->addWidget(group);
    };

    auto* importButton = new QPushButton(tr("Import…"));
    importButton->setObjectName(QStringLiteral("agSetupImport"));
    importButton->setAccessibleName(tr("Import settings from a file"));
    importButton->setAccessibleDescription(
        tr("Fill the pages from a settings file. Nothing is sent until you click Apply."));
    importButton->setToolTip(importButton->accessibleDescription());
    auto* exportButton = new QPushButton(tr("Export…"));
    exportButton->setObjectName(QStringLiteral("agSetupExport"));
    exportButton->setAccessibleName(tr("Export settings to a file"));
    exportButton->setAccessibleDescription(
        tr("Save the settings last read from the device. Changes not applied are not included."));
    exportButton->setToolTip(exportButton->accessibleDescription());
    connect(importButton, &QPushButton::clicked, this, &AntennaGeniusSetupDialog::importSettings);
    connect(exportButton, &QPushButton::clicked, this, &AntennaGeniusSetupDialog::exportSettings);
    addButtonRow(tr("Settings file"),
                 tr("Antennas, bands, output groups and outputs, in the format of the 4O3A utility. "
                    "The file does not hold the device name, in-band port, band protection, radio "
                    "ports, output hotkeys, stacking or network settings, and Import leaves those "
                    "unchanged. Import also leaves antenna hotkeys unchanged."),
                 {importButton, exportButton});

    auto* reboot = new QPushButton(tr("Reboot…"));
    reboot->setObjectName(QStringLiteral("agSetupReboot"));
    auto* factory = new QPushButton(tr("Factory Reset…"));
    factory->setObjectName(QStringLiteral("agSetupFactoryReset"));
    markCanonDestructive(factory);
    connect(reboot, &QPushButton::clicked, this, [this]() {
        runMaintenance(QStringLiteral("reboot"), tr("Reboot Antenna Genius"),
                       tr("Reboot the Antenna Genius? It is unavailable for about 20 seconds."),
                       tr("Reboot"));
    });
    connect(factory, &QPushButton::clicked, this, [this]() {
        runMaintenance(QStringLiteral("conf init"), tr("Factory Reset"),
                       tr("Erase the whole Antenna Genius configuration, including antenna names, band "
                          "permissions and radio ports, and reboot it? This cannot be undone."),
                       tr("Factory Reset"));
    });
    addButtonRow(tr("Maintenance"), tr("Both ask first. A factory reset erases every setting."),
                 {reboot, factory});
    layout->addStretch();
    return page;
}

// ── Device state into the widgets ───────────────────────────────────────────

void AntennaGeniusSetupDialog::populate()
{
    m_populating = true;
    const QList<int> bandIds = idsOf(m_device, QStringLiteral("band"));
    const auto bandLabel = [this](int band) {
        const QString name = m_device.value(keyFor(QStringLiteral("band"), band))
                                 .value(QStringLiteral("name"));
        return name.isEmpty() ? tr("Band %1").arg(band) : shownName(name);
    };

    const QList<int> antennaIds = idsOf(m_device, QStringLiteral("antenna"));
    m_antennas->setColumnCount(kFirstBandColumn);
    m_antennas->setHorizontalHeaderLabels({tr("Name")});
    m_antennas->setRowCount(static_cast<int>(antennaIds.size()));
    m_masks.clear();
    for (int row = 0; row < antennaIds.size(); ++row) {
        const int id = antennaIds.at(row);
        const Fields fields = m_device.value(keyFor(QStringLiteral("antenna"), id));
        m_masks.insert(id, {maskValue(fields.value(QStringLiteral("tx"))),
                            maskValue(fields.value(QStringLiteral("rx"))),
                            maskValue(fields.value(QStringLiteral("inband")))});
        auto* name = textItem(shownName(fields.value(QStringLiteral("name"))));
        name->setData(Qt::UserRole, id);
        m_antennas->setItem(row, 0, name);
        m_antennas->setVerticalHeaderItem(row, new QTableWidgetItem(QString::number(id)));
    }
    m_bands->setRowCount(0);
    for (const int id : bandIds) {
        if (id == 0) {
            continue; // reserved by the device for "no band"
        }
        const Fields fields = m_device.value(keyFor(QStringLiteral("band"), id));
        const int row = m_bands->rowCount();
        m_bands->insertRow(row);
        m_bands->setVerticalHeaderItem(row, new QTableWidgetItem(QString::number(id)));
        auto* name = textItem(shownName(fields.value(QStringLiteral("name"))));
        name->setData(Qt::UserRole, id);
        m_bands->setItem(row, 0, name);
        m_bands->setItem(row, 1, textItem(fields.value(QStringLiteral("freq_start"))));
        m_bands->setItem(row, 2, textItem(fields.value(QStringLiteral("freq_stop"))));
    }
    m_bandColumns.clear();
    layoutBandColumns();

    for (int index = 0; index < 2; ++index) {
        PortWidgets& port = m_ports[static_cast<size_t>(index)];
        const Fields status = m_device.value(keyFor(QStringLiteral("port"), index + 1));
        const Fields flex = m_device.value(keyFor(QStringLiteral("flex"), index + 1));
        port.source->parentWidget()->setVisible(index == 0 || !status.isEmpty());
        // With auto=1 the reported source is the one detected, not the setting.
        const QString source = status.value(QStringLiteral("source"));
        const bool automatic = status.value(QStringLiteral("auto")) == QLatin1String("1");
        // Detection switched off with no other source chosen, as the applet can leave it.
        const int off = port.source->findData(QString::fromLatin1(kSourceOff));
        if (!automatic && source == QLatin1String("AUTO")) {
            if (off < 0) {
                port.source->addItem(tr("AUTO (off)"), QString::fromLatin1(kSourceOff));
            }
            selectData(port.source, QString::fromLatin1(kSourceOff));
        } else {
            if (off >= 0) {
                port.source->removeItem(off);
            }
            selectData(port.source, automatic ? QStringLiteral("AUTO") : source);
        }
        port.band->clear();
        for (const int id : bandIds) {
            port.band->addItem(bandLabel(id), QString::number(id));
        }
        selectData(port.band, status.value(QStringLiteral("band")));
        port.radio->clear();
        port.radio->addItem(tr("None"), QString());
        for (const Fields& radio : m_radios) {
            const QString serial = radio.value(QStringLiteral("serial"));
            port.radio->addItem(QStringLiteral("%1 — %2 (%3)").arg(
                                    shownName(radio.value(QStringLiteral("nickname"))),
                                    radio.value(QStringLiteral("model")), serial), serial);
        }
        selectData(port.radio, flex.value(QStringLiteral("serial")));
        port.antenna->clear();
        for (const char* connector : {"ANT1", "ANT2", "XVRT"}) {
            port.antenna->addItem(QLatin1String(connector), QLatin1String(connector));
        }
        selectData(port.antenna, flex.value(QStringLiteral("ant")));
        selectData(port.ptt, flex.value(QStringLiteral("ptt")));
        const int band = status.value(QStringLiteral("band")).toInt();
        port.live->setText(tr("%1, source %2, RX antenna %3, TX antenna %4").arg(
            band > 0 ? bandLabel(band) : tr("no band detected"), status.value(QStringLiteral("source")),
            status.value(QStringLiteral("rxant")), status.value(QStringLiteral("txant"))));
    }

    const QList<int> groups = idsOf(m_device, QStringLiteral("group"));
    const QList<int> outputs = idsOf(m_device, QStringLiteral("output"));
    m_outputsHint->setVisible(groups.isEmpty() && outputs.isEmpty());
    m_groups->setRowCount(0);
    for (const int id : groups) {
        addGroupRow(id, m_device.value(keyFor(QStringLiteral("group"), id)));
    }
    m_outputs->setRowCount(0);
    for (const int id : outputs) {
        addOutputRow(id, m_device.value(keyFor(QStringLiteral("output"), id)));
    }

    const Fields info = m_device.value(QStringLiteral("info"));
    m_info->setText(tr("Firmware %1 · Hardware %2 · Serial %3 · %4 radio ports · %5 antennas · %6")
                        .arg(info.value(QStringLiteral("v")), info.value(QStringLiteral("hw")),
                             info.value(QStringLiteral("serial")), info.value(QStringLiteral("ports")),
                             info.value(QStringLiteral("antennas")), info.value(QStringLiteral("mode"))));
    m_notice->setText(tr("This Antenna Genius reports its configuration as read-only. "
                         "It may refuse changes. Try Reboot on the Advanced page before changing settings."));
    m_notice->setVisible(info.value(QStringLiteral("config")) == QLatin1String("readonly"));

    const Fields conf = m_device.value(QStringLiteral("conf"));
    m_name->setText(shownName(conf.value(QStringLiteral("name"))));
    selectData(m_inbandPort, conf.value(QStringLiteral("inband_port")));
    const QString protectionWhy = conf.contains(QStringLiteral("bandcheck")) ? QString()
        : conf.isEmpty() ? tr("The Antenna Genius did not report this setting.")
                         : tr("Needs Antenna Genius firmware 4.1.7 or later.");
    m_bandProtection->setEnabled(protectionWhy.isEmpty());
    m_bandProtection->setToolTip(protectionWhy);
    m_bandProtection->setAccessibleDescription(protectionWhy.isEmpty() ? m_bandProtectionHint->text()
                                                                       : protectionWhy);
    m_bandProtection->setChecked(conf.value(QStringLiteral("bandcheck")) == QLatin1String("1"));
    const Fields network = m_device.value(QStringLiteral("network"));
    m_dhcp->setChecked(network.value(QStringLiteral("dhcp")) == QLatin1String("1"));
    m_address->setText(network.value(QStringLiteral("address")));
    m_netmask->setText(network.value(QStringLiteral("netmask")));
    m_gateway->setText(network.value(QStringLiteral("gateway")));
    m_authCode->setText(network.value(QStringLiteral("auth")));
    const Fields stack = m_device.value(QStringLiteral("stack"));
    m_stackInUse->setChecked(stack.value(QStringLiteral("in_use")) == QLatin1String("1"));
    m_stackSerial->clear();
    m_stackSerial->addItem(tr("None"), QString());
    for (const Fields& peer : m_stackPeers) {
        const QString serial = peer.value(QStringLiteral("serial"));
        m_stackSerial->addItem(QStringLiteral("%1 (%2)").arg(
                                   shownName(peer.value(QStringLiteral("name"))), serial), serial);
    }
    selectData(m_stackSerial, stack.value(QStringLiteral("serial")));
    selectData(m_stackMode, stack.value(QStringLiteral("mode")));
    m_populating = false;
}

void AntennaGeniusSetupDialog::addGroupRow(int id, const Fields& fields)
{
    const QSignalBlocker blocker(m_groups);
    const int row = m_groups->rowCount();
    m_groups->insertRow(row);
    m_groups->setVerticalHeaderItem(row, new QTableWidgetItem(QString::number(id)));
    auto* inUse = checkItem(fields.value(QStringLiteral("in_use")) == QLatin1String("1"),
                            tr("Group %1 in use").arg(id));
    inUse->setData(Qt::UserRole, id);
    m_groups->setItem(row, 0, inUse);
    m_groups->setItem(row, 1, textItem(shownName(fields.value(QStringLiteral("name")))));
    m_groups->setItem(row, 2, textItem(fields.value(QStringLiteral("mode"))));
    m_groups->setItem(row, 3, textItem(fields.value(QStringLiteral("antenna"))));
    m_groups->setItem(row, 4, textItem(fields.value(QStringLiteral("bands"))));
    m_groups->setItem(row, 5, checkItem(fields.value(QStringLiteral("allow_none")) == QLatin1String("1"),
                                        tr("Group %1 allows no active output").arg(id)));
}

void AntennaGeniusSetupDialog::addOutputRow(int id, const Fields& fields)
{
    const QSignalBlocker blocker(m_outputs);
    const int row = m_outputs->rowCount();
    m_outputs->insertRow(row);
    m_outputs->setVerticalHeaderItem(row, new QTableWidgetItem(QString::number(id)));
    auto* inUse = checkItem(fields.value(QStringLiteral("in_use")) == QLatin1String("1"),
                            tr("Output %1 in use").arg(id));
    inUse->setData(Qt::UserRole, id);
    m_outputs->setItem(row, 0, inUse);
    m_outputs->setItem(row, 1, textItem(shownName(fields.value(QStringLiteral("name")))));
    m_outputs->setItem(row, 2, textItem(fields.value(QStringLiteral("group"))));
    m_outputs->setItem(row, 3, textItem(fields.value(QStringLiteral("state"))));
    m_outputs->setItem(row, 4, textItem(fields.value(QStringLiteral("hotkey"))));
    m_outputs->setItem(row, 5, checkItem(fields.value(QStringLiteral("trx")) == QLatin1String("1"),
                                         tr("Output %1 turns off the other outputs in its group").arg(id)));
}

void AntennaGeniusSetupDialog::layoutBandColumns()
{
    // "None" first, then the bands by frequency, as the Bands page has them. A
    // custom band without a frequency range is not shown; its permissions are
    // kept. The others stay: BCD selects them by number, whatever their range.
    struct Column { double start; int band; QString name; };
    QList<Column> bands;
    for (int row = 0; row < m_bands->rowCount(); ++row) {
        const int id = m_bands->item(row, 0)->data(Qt::UserRole).toInt();
        const Fields stored = m_device.value(keyFor(QStringLiteral("band"), id));
        // Text that is not a number yet does not move or hide the column.
        const auto frequency = [this, row, &stored](int column, const char* field) {
            bool ok = false;
            const double value = cellText(m_bands, row, column).toDouble(&ok);
            return ok && std::isfinite(value) ? value : stored.value(QLatin1String(field)).toDouble();
        };
        if (id < kFirstCustomBand || frequency(2, "freq_stop") > 0.0) {
            const QString name = cellText(m_bands, row, 0);
            bands.append({frequency(1, "freq_start"), id, name.isEmpty() ? tr("Band %1").arg(id) : name});
        }
    }
    std::stable_sort(bands.begin(), bands.end(),
                     [](const Column& a, const Column& b) { return a.start < b.start; });
    const QString none = shownName(m_device.value(QStringLiteral("band 0")).value(QStringLiteral("name")));
    QList<QPair<int, QString>> columns{{0, none.isEmpty() ? tr("Band %1").arg(0) : none}};
    for (const Column& column : std::as_const(bands)) {
        columns.append({column.band, column.name});
    }
    if (m_bands->rowCount() == 0) { // the band list was not read
        for (int band = 1; band < kBandSlots; ++band) {
            columns.append({band, tr("Band %1").arg(band)});
        }
    }
    if (columns == m_bandColumns) {
        return;
    }
    m_bandColumns = columns;
    QStringList headers{tr("Name")};
    for (const auto& column : std::as_const(m_bandColumns)) {
        headers.append(column.second);
    }
    m_antennas->setColumnCount(static_cast<int>(headers.size()));
    m_antennas->setHorizontalHeaderLabels(headers);
    showPermissions();
    m_antennas->resizeColumnsToContents();
    m_antennas->setColumnWidth(0, 150);
}

void AntennaGeniusSetupDialog::showPermissions()
{
    const bool wasPopulating = m_populating;
    m_populating = true;
    const size_t kind = static_cast<size_t>(m_permission->currentIndex());
    for (int row = 0; row < m_antennas->rowCount(); ++row) {
        const int id = m_antennas->item(row, 0)->data(Qt::UserRole).toInt();
        const quint16 mask = m_masks.value(id)[kind];
        for (int index = 0; index < m_bandColumns.size(); ++index) {
            const auto& [band, name] = m_bandColumns.at(index);
            m_antennas->setItem(row, kFirstBandColumn + index, checkItem((mask >> band) & 1U,
                tr("Antenna %1, %2, %3").arg(QString::number(id), name, m_permission->currentText())));
        }
    }
    m_populating = wasPopulating;
}

// ── Widgets into commands ───────────────────────────────────────────────────

AntennaGeniusSetupDialog::Records AntennaGeniusSetupDialog::wantedRecords(QString* error) const
{
    Records wanted;
    const auto fail = [error](const QString& text) {
        if (error && error->isEmpty()) {
            *error = text;
        }
    };
    // An unedited name keeps its stored spelling.
    const auto name = [this, &fail](const QString& key, const QString& shown) {
        const QString stored = m_device.value(key).value(QStringLiteral("name"));
        if (shown == shownName(stored)) {
            return stored;
        }
        const QString result = deviceName(shown);
        if (result.isEmpty()) {
            fail(tr("Enter a name for %1.").arg(key));
        }
        return result;
    };
    const auto hex = [&fail](const QString& text, const QString& what) {
        bool ok = false;
        text.toULongLong(&ok, 16); // relay masks span up to 48 outputs
        if (!ok) {
            fail(tr("%1 must be a hexadecimal number.").arg(what));
        }
        return text;
    };
    const auto number = [&fail](const QString& text, const QString& what) {
        bool ok = false;
        text.toUInt(&ok);
        if (!ok) {
            fail(tr("%1 must be a number.").arg(what));
        }
        return text;
    };

    for (int row = 0; row < m_antennas->rowCount(); ++row) {
        const int id = m_antennas->item(row, 0)->data(Qt::UserRole).toInt();
        const QString key = keyFor(QStringLiteral("antenna"), id);
        const auto masks = m_masks.value(id);
        wanted.insert(key, {{QStringLiteral("name"), name(key, cellText(m_antennas, row, 0))},
                            {QStringLiteral("tx"), maskText(masks[0])},
                            {QStringLiteral("rx"), maskText(masks[1])},
                            {QStringLiteral("inband"), maskText(masks[2])}});
    }
    for (int row = 0; row < m_bands->rowCount(); ++row) {
        const QString key = keyFor(QStringLiteral("band"),
                                   m_bands->item(row, 0)->data(Qt::UserRole).toInt());
        bool startOk = false;
        bool stopOk = false;
        const double start = cellText(m_bands, row, 1).toDouble(&startOk);
        const double stop = cellText(m_bands, row, 2).toDouble(&stopOk);
        if (!startOk || !stopOk || !(start >= 0.0) || !(stop >= start) || stop > 100000.0) {
            fail(tr("Check the start and stop frequencies of %1.").arg(key));
        }
        wanted.insert(key, {{QStringLiteral("name"), name(key, cellText(m_bands, row, 0))},
                            {QStringLiteral("freq_start"), QString::number(start, 'f', 6)},
                            {QStringLiteral("freq_stop"), QString::number(stop, 'f', 6)}});
    }
    for (int index = 0; index < 2; ++index) {
        const PortWidgets& port = m_ports[static_cast<size_t>(index)];
        const QString portKey = keyFor(QStringLiteral("port"), index + 1);
        const QString flexKey = keyFor(QStringLiteral("flex"), index + 1);
        if (m_device.contains(portKey)) {
            const QString source = port.source->currentData().toString();
            Fields fields{{QStringLiteral("auto"), source == QLatin1String("AUTO")
                                                       ? QStringLiteral("1") : QStringLiteral("0")}};
            if (source != QLatin1String("AUTO") && source != QLatin1String(kSourceOff)) {
                fields.insert(QStringLiteral("source"), source);
            }
            if (source == QLatin1String("MANUAL")) {
                fields.insert(QStringLiteral("band"), port.band->currentData().toString());
            }
            wanted.insert(portKey, fields);
        }
        if (m_device.contains(flexKey)) {
            wanted.insert(flexKey, {{QStringLiteral("serial"), port.radio->currentData().toString()},
                                    {QStringLiteral("ant"), port.antenna->currentData().toString()},
                                    {QStringLiteral("ptt"), port.ptt->currentData().toString()}});
        }
    }
    for (int row = 0; row < m_groups->rowCount(); ++row) {
        const QString key = keyFor(QStringLiteral("group"),
                                   m_groups->item(row, 0)->data(Qt::UserRole).toInt());
        const QString mode = cellText(m_groups, row, 2).toUpper();
        Fields fields{{QStringLiteral("in_use"), cellFlag(m_groups, row, 0)},
                      {QStringLiteral("name"), name(key, cellText(m_groups, row, 1))},
                      {QStringLiteral("mode"), mode},
                      {QStringLiteral("allow_none"), cellFlag(m_groups, row, 5)}};
        if (mode == QLatin1String("ANT")) {
            fields.insert(QStringLiteral("antenna"),
                          number(cellText(m_groups, row, 3), tr("The antenna of %1").arg(key)));
        } else if (mode == QLatin1String("BAND")) {
            fields.insert(QStringLiteral("bands"),
                          hex(cellText(m_groups, row, 4), tr("The bands of %1").arg(key)));
        } else {
            fail(tr("The mode of %1 must be ANT or BAND.").arg(key));
        }
        wanted.insert(key, fields);
    }
    for (int row = 0; row < m_outputs->rowCount(); ++row) {
        const QString key = keyFor(QStringLiteral("output"),
                                   m_outputs->item(row, 0)->data(Qt::UserRole).toInt());
        wanted.insert(key, {
            {QStringLiteral("in_use"), cellFlag(m_outputs, row, 0)},
            {QStringLiteral("name"), name(key, cellText(m_outputs, row, 1))},
            {QStringLiteral("group"), number(cellText(m_outputs, row, 2), tr("The group of %1").arg(key))},
            {QStringLiteral("state"), hex(cellText(m_outputs, row, 3), tr("The relays of %1").arg(key))},
            {QStringLiteral("hotkey"), hex(cellText(m_outputs, row, 4), tr("The hotkey of %1").arg(key))},
            {QStringLiteral("trx"), cellFlag(m_outputs, row, 5)}});
    }
    if (m_device.contains(QStringLiteral("conf"))) {
        Fields fields{{QStringLiteral("name"), name(QStringLiteral("conf"), m_name->text().trimmed())},
                      {QStringLiteral("inband_port"), m_inbandPort->currentData().toString()}};
        if (m_device.value(QStringLiteral("conf")).contains(QStringLiteral("bandcheck"))) {
            fields.insert(QStringLiteral("bandcheck"), m_bandProtection->isChecked()
                                                           ? QStringLiteral("1") : QStringLiteral("0"));
        }
        wanted.insert(QStringLiteral("conf"), fields);
    }
    if (m_device.contains(QStringLiteral("stack"))) {
        const QString serial = m_stackSerial->currentData().toString();
        if (m_stackInUse->isChecked() && serial.isEmpty()) {
            fail(tr("Choose the Antenna Genius to stack with."));
        }
        wanted.insert(QStringLiteral("stack"),
                      {{QStringLiteral("in_use"), m_stackInUse->isChecked() ? QStringLiteral("1")
                                                                              : QStringLiteral("0")},
                       {QStringLiteral("serial"), serial},
                       {QStringLiteral("mode"), m_stackMode->currentData().toString()}});
    }
    if (m_device.contains(QStringLiteral("network"))) {
        const QString code = m_authCode->text();
        static const QRegularExpression codePattern(QStringLiteral("^[!-~]*$"));
        const QString stored = m_device.value(QStringLiteral("network")).value(QStringLiteral("auth"));
        if (code != stored && (!codePattern.match(code).hasMatch() || code.contains(QLatin1Char('|'))
                               || code.contains(QLatin1Char('=')))) {
            fail(tr("The remote access code cannot contain spaces, | or =."));
        }
        Fields fields{{QStringLiteral("dhcp"), m_dhcp->isChecked() ? QStringLiteral("1")
                                                                     : QStringLiteral("0")},
                      {QStringLiteral("auth"), code}};
        if (!m_dhcp->isChecked()) {
            for (const auto& [field, line] : {std::pair{QStringLiteral("address"), m_address},
                                              std::pair{QStringLiteral("netmask"), m_netmask},
                                              std::pair{QStringLiteral("gateway"), m_gateway}}) {
                const QHostAddress parsed(line->text().trimmed());
                if (parsed.protocol() != QAbstractSocket::IPv4Protocol) {
                    fail(tr("%1 is not a valid IPv4 address.").arg(line->accessibleName()));
                }
                fields.insert(field, parsed.toString());
            }
        }
        wanted.insert(QStringLiteral("network"), fields);
    }
    return wanted;
}

QList<AntennaGeniusSetupDialog::Change> AntennaGeniusSetupDialog::pendingChanges(QString* error) const
{
    QList<Change> changes;
    const Records wanted = wantedRecords(error);
    for (auto it = wanted.cbegin(); it != wanted.cend(); ++it) {
        const QString command = setCommand(it.key(), m_device.value(it.key()), it.value());
        if (!command.isEmpty()) {
            changes.append({it.key(), it.value(), command});
        }
    }
    // A group goes out of use last, after its outputs have left it.
    std::stable_partition(changes.begin(), changes.end(), [](const Change& change) {
        return !change.key.startsWith(QLatin1String("group "))
            || change.wanted.value(QStringLiteral("in_use")) != QLatin1String("0");
    });
    return changes;
}

QString AntennaGeniusSetupDialog::removalText(const QList<Change>& changes) const
{
    int groups = 0;
    int outputs = 0;
    const QString inUse = QStringLiteral("in_use");
    for (const Change& change : changes) {
        if (change.wanted.value(inUse) != QLatin1String("0")
            || m_device.value(change.key).value(inUse) != QLatin1String("1")) {
            continue;
        }
        if (change.key.startsWith(QLatin1String("group "))) {
            ++groups;
        } else if (change.key.startsWith(QLatin1String("output "))) {
            ++outputs;
        }
    }
    return groups + outputs == 0 ? QString()
        : tr("Apply will remove output groups: %1, outputs: %2.").arg(groups).arg(outputs);
}

void AntennaGeniusSetupDialog::updateState()
{
    if (m_populating) {
        return;
    }
    if (m_loaded) {
        layoutBandColumns(); // the Bands page may have changed
    }
    const bool ready = m_loaded && !m_busy;
    // The unit list stays usable without a connection.
    for (int i = 0; i < m_tabs->count(); ++i) {
        QWidget* const page = m_tabs->widget(i);
        (page->isAncestorOf(m_deviceSettings) ? m_deviceSettings : page)->setEnabled(ready);
    }
    showUnits();
    m_reload->setEnabled(!m_busy && m_model && m_model->isConnected());
    QString error;
    const QList<Change> pending = ready ? pendingChanges(&error) : QList<Change>();
    const qsizetype changes = pending.size();
    m_apply->setEnabled(changes > 0 && error.isEmpty());
    m_apply->setAccessibleDescription(m_apply->isEnabled() ? QString()
        : !error.isEmpty() ? error : tr("There are no changes to apply."));
    m_addOutput->setEnabled(m_groups->rowCount() > 0);
    m_addOutput->setAccessibleDescription(m_addOutput->isEnabled() ? QString()
        : tr("Add an output group first."));
    m_addOutput->setToolTip(m_addOutput->accessibleDescription());
    for (PortWidgets& port : m_ports) {
        const bool manual = port.source->currentData().toString() == QLatin1String("MANUAL");
        port.band->setEnabled(manual);
        port.band->setAccessibleDescription(manual ? QString()
            : tr("Used only when the band source is MANUAL."));
        port.band->setToolTip(port.band->accessibleDescription());
    }
    for (QLineEdit* line : {m_address, m_netmask, m_gateway}) {
        line->setEnabled(!m_dhcp->isChecked());
        line->setAccessibleDescription(m_dhcp->isChecked() ? tr("Set by DHCP.") : QString());
        line->setToolTip(line->accessibleDescription());
    }
    if (ready && !error.isEmpty()) {
        setStatus(error, true);
    } else if (changes > 0) {
        const QString removal = removalText(pending);
        QString message = tr("%n setting(s) changed, not applied.", nullptr, static_cast<int>(changes));
        if (!removal.isEmpty()) {
            message += QLatin1Char(' ') + removal;
        }
        setStatus(message, !removal.isEmpty());
    }
}

void AntennaGeniusSetupDialog::setStatus(const QString& text, bool warning)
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

bool AntennaGeniusSetupDialog::refuseWhileTransmitting()
{
    if (m_model && m_model->isTransmitting()) {
        setStatus(tr("Settings can't change while transmitting."), true);
        return true;
    }
    return false;
}

bool AntennaGeniusSetupDialog::ask(const QString& title, const QString& text,
                                   const QString& confirmLabel)
{
    const QPointer<AntennaGeniusSetupDialog> self(this);
    QPointer<CanonMessageBox> box = new CanonMessageBox(title, text, this);
    QPushButton* const cancel = box->addButton(tr("Cancel"), CanonMessageBox::Role::Reject);
    QPushButton* const accept = box->addButton(confirmLabel, CanonMessageBox::Role::Destructive);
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
    // The answer is for the device that was connected when the question opened.
    if (link != m_link) {
        if (!m_busy) {
            setStatus(tr("The connection changed. Nothing was sent."), true);
        }
        return false;
    }
    return true;
}

bool AntennaGeniusSetupDialog::confirm(const QString& title, const QString& text,
                                       const QString& confirmLabel)
{
    return ask(title, text, confirmLabel)
        && !m_busy && m_loaded && m_model && m_model->isConnected() && !refuseWhileTransmitting();
}

// ── Settings file ───────────────────────────────────────────────────────────

bool AntennaGeniusSetupDialog::fileListsRead()
{
    for (const char* list : {"antenna list", "band list", "group list", "output list"}) {
        if (m_unreadCommands.contains(QLatin1String(list))) {
            setStatus(tr("Could not read %1 from the device. Click Reload and try again.")
                          .arg(QLatin1String(list)), true);
            return false;
        }
    }
    return true;
}

QString AntennaGeniusSetupDialog::chooseFile(bool save)
{
    const QPointer<AntennaGeniusSetupDialog> self(this);
    QPointer<QFileDialog> chooser = new QFileDialog(
        this, save ? tr("Export Antenna Genius Settings") : tr("Import Antenna Genius Settings"),
        QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation),
        tr("Antenna Genius settings (*.json);;All files (*)"));
    chooser->setAcceptMode(save ? QFileDialog::AcceptSave : QFileDialog::AcceptOpen);
    chooser->setFileMode(save ? QFileDialog::AnyFile : QFileDialog::ExistingFile);
    if (save) {
        chooser->setDefaultSuffix(QStringLiteral("json"));
        chooser->selectFile(QStringLiteral("AG_Export.json"));
    }
    const quint64 link = m_link;
    const bool accepted = chooser->exec() == QDialog::Accepted;
    if (!self || !chooser) {
        return {};
    }
    const QString path = accepted ? chooser->selectedFiles().value(0) : QString();
    chooser->deleteLater();
    if (path.isEmpty()) {
        return {};
    }
    // The file was chosen for the device that was connected when the chooser opened.
    if (link != m_link || m_busy || !m_loaded) {
        if (!m_busy) {
            setStatus(tr("The connection changed. No file was read or written."), true);
        }
        return {};
    }
    return path;
}

void AntennaGeniusSetupDialog::exportSettings()
{
    if (m_busy || !m_loaded || !fileListsRead()) {
        return;
    }
    const QPointer<AntennaGeniusSetupDialog> self(this);
    const QString path = chooseFile(true);
    if (!self || path.isEmpty()) {
        return;
    }
    QString error;
    int skipped = 0;
    const QByteArray json = AntennaGeniusSettingsFile::write(m_device, &error, &skipped);
    if (!error.isEmpty()) {
        setStatus(tr("Not exported. %1").arg(error), true);
        return;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(json) != json.size() || !file.commit()) {
        setStatus(tr("Could not write %1: %2").arg(QDir::toNativeSeparators(path), file.errorString()),
                  true);
        return;
    }
    QString message = tr("Exported to %1.").arg(QDir::toNativeSeparators(path));
    if (!pendingChanges(nullptr).isEmpty()) {
        message += QLatin1Char(' ') + tr("Changes not applied are not in the file.");
    }
    if (skipped > 0) {
        message += QLatin1Char(' ') + tr("%n output(s) in no group were left out.", nullptr, skipped);
    }
    setStatus(message);
}

void AntennaGeniusSetupDialog::importSettings()
{
    if (m_busy || !m_loaded || !fileListsRead()) {
        return;
    }
    const QPointer<AntennaGeniusSetupDialog> self(this);
    const QString path = chooseFile(false);
    if (!self || path.isEmpty()) {
        return;
    }
    const QFileInfo info(path);
    QFile file(path);
    // A pipe or device node could block or never end.
    if (!info.isFile() || !file.open(QIODevice::ReadOnly)) {
        setStatus(tr("Could not read %1.").arg(QDir::toNativeSeparators(path)), true);
        return;
    }
    const QByteArray json = file.read(AntennaGeniusSettingsFile::kMaxBytes + 1);
    if (file.error() != QFileDevice::NoError) {
        setStatus(tr("Could not read %1.").arg(QDir::toNativeSeparators(path)), true);
        return;
    }
    QString error;
    const AntennaGeniusSettingsFile::Contents contents =
        AntennaGeniusSettingsFile::read(json, m_device, &error);
    if (!error.isEmpty()) {
        setStatus(tr("Nothing imported. %1").arg(error), true);
        return;
    }
    showImported(contents, info.fileName());
}

void AntennaGeniusSetupDialog::showImported(const AntennaGeniusSettingsFile::Contents& contents,
                                            const QString& fileName)
{
    m_populating = true;
    for (int row = 0; row < m_antennas->rowCount(); ++row) {
        const int id = m_antennas->item(row, 0)->data(Qt::UserRole).toInt();
        const auto it = contents.records.constFind(keyFor(QStringLiteral("antenna"), id));
        if (it != contents.records.cend()) {
            m_antennas->item(row, 0)->setText(it->value(QStringLiteral("name")));
            m_masks.insert(id, {maskValue(it->value(QStringLiteral("tx"))),
                                maskValue(it->value(QStringLiteral("rx"))),
                                maskValue(it->value(QStringLiteral("inband")))});
        }
    }
    showPermissions();
    for (int row = 0; row < m_bands->rowCount(); ++row) {
        const int id = m_bands->item(row, 0)->data(Qt::UserRole).toInt();
        const auto it = contents.records.constFind(keyFor(QStringLiteral("band"), id));
        if (it != contents.records.cend()) {
            m_bands->item(row, 0)->setText(it->value(QStringLiteral("name")));
            m_bands->item(row, 1)->setText(it->value(QStringLiteral("freq_start")));
            m_bands->item(row, 2)->setText(it->value(QStringLiteral("freq_stop")));
        }
    }

    // The file has no output hotkeys; those shown, edited or not, stay.
    QMap<int, QString> hotkeys;
    for (int row = 0; row < m_outputs->rowCount(); ++row) {
        hotkeys.insert(m_outputs->item(row, 0)->data(Qt::UserRole).toInt(), cellText(m_outputs, row, 4));
    }
    // The file lists every group and output, so one it lacks is to be removed.
    const auto merged = [this, &contents, &hotkeys](const QString& object) {
        QMap<int, Fields> rows;
        for (const int id : idsOf(m_device, object)) {
            Fields fields = m_device.value(keyFor(object, id));
            if (!contents.records.contains(keyFor(object, id))
                && fields.value(QStringLiteral("in_use")) == QLatin1String("1")) {
                fields.insert(QStringLiteral("in_use"), QStringLiteral("0"));
            }
            rows.insert(id, fields);
        }
        for (const int id : idsOf(contents.records, object)) {
            Fields fields = contents.records.value(keyFor(object, id));
            if (object == QLatin1String("output")) {
                fields.insert(QStringLiteral("hotkey"), hotkeys.value(id, QStringLiteral("0")));
            }
            rows.insert(id, fields);
        }
        return rows;
    };
    if (contents.hasGroups) {
        const QMap<int, Fields> groups = merged(QStringLiteral("group"));
        const QMap<int, Fields> outputs = merged(QStringLiteral("output"));
        m_groups->setRowCount(0);
        for (auto it = groups.cbegin(); it != groups.cend(); ++it) {
            addGroupRow(it.key(), it.value());
        }
        m_outputs->setRowCount(0);
        for (auto it = outputs.cbegin(); it != outputs.cend(); ++it) {
            addOutputRow(it.key(), it.value());
        }
    }
    m_populating = false;
    updateState();

    QString error;
    const QList<Change> pending = pendingChanges(&error);
    const qsizetype changes = pending.size();
    if (!error.isEmpty()) {
        return; // updateState() shows what to correct before Apply
    }
    QStringList message{changes > 0
        ? tr("Imported %1: %n setting(s) changed, not applied.", nullptr, static_cast<int>(changes))
              .arg(fileName)
        : tr("Imported %1: it matches the device.").arg(fileName)};
    const QString removal = removalText(pending);
    if (!removal.isEmpty()) {
        message.append(removal);
    }
    if (contents.unknownFields) {
        message.append(tr("The file also has fields AetherSDR does not know; they were ignored."));
    }
    setStatus(message.join(QLatin1Char(' ')), !removal.isEmpty());
}

void AntennaGeniusSetupDialog::apply()
{
    QString error;
    QList<Change> changes = pendingChanges(&error);
    if (m_busy || !m_loaded || !m_model || changes.isEmpty() || !error.isEmpty()
        || refuseWhileTransmitting()) {
        return;
    }
    QStringList warnings;
    const QString removal = removalText(changes);
    if (!removal.isEmpty()) {
        warnings.append(removal + QLatin1Char(' ') + tr("To get them back, you must enter them again."));
    }
    QString network;
    changes.removeIf([&network](const Change& change) {
        if (change.key != QLatin1String("network")) {
            return false;
        }
        network = change.command;
        return true;
    });
    if (!network.isEmpty()) {
        warnings.append(tr("The Antenna Genius may reboot and come back at another address. If that "
                           "address is wrong, you may not be able to reach it."));
    }
    if (!warnings.isEmpty()
        && !confirm(removal.isEmpty() ? tr("Change Network Settings") : tr("Remove Outputs"),
                    warnings.join(QStringLiteral("\n\n")), tr("Apply"))) {
        return;
    }
    m_lastWanted.clear();
    m_busy = true;
    m_writing = true;
    setStatus(tr("Applying…"));
    updateState();
    if (changes.isEmpty()) {
        sendNetworkChange(network);
        return;
    }
    m_networkCommand = network;
    writeNext(changes);
}

void AntennaGeniusSetupDialog::finishWriting(const QString& message, bool failed)
{
    m_failed = failed;
    m_busy = false;
    m_model->reloadConfiguration();
    reload(message);
}

void AntennaGeniusSetupDialog::writeNext(QList<Change> remaining)
{
    if (!m_busy || !m_model) {
        return;
    }
    if (remaining.isEmpty()) {
        finishWriting(tr("Settings applied and read back."), false);
        return;
    }
    if (m_model->isTransmitting()) {
        finishWriting(tr("A port started transmitting. Later changes were not sent."), true);
        return;
    }
    const Change change = remaining.takeFirst();
    m_model->requestConfig(change.command, false, this,
        [this, change, remaining, link = m_link](int code, const QStringList&) {
            if (linkChanged(link)) {
                return;
            }
            if (code == 0) {
                m_lastWanted.insert(change.key, change.wanted); // checked against the read-back
                writeNext(remaining);
                return;
            }
            const QString problem = code > 0
                ? tr("The Antenna Genius refused the change to %1 (%2). Later changes were not sent.")
                : tr("The change to %1 is not confirmed (%2). Later changes were not sent.");
            finishWriting(problem.arg(change.key, errorText(code)), true);
        });
}

void AntennaGeniusSetupDialog::sendNetworkChange(const QString& command)
{
    const Fields sent = parseRecord(command).second;
    // Per the vendor's `network` page, everything but the code restarts it.
    m_restarting = sent.size() > (sent.contains(QStringLiteral("auth")) ? 1 : 0);
    const QString codeNote = sent.contains(QStringLiteral("auth"))
        ? QLatin1Char(' ') + tr("Enter the new access code on the Peripherals page before the next "
                                "remote connection.")
        : QString();
    m_model->requestConfig(command, false, this,
        [this, sent, codeNote, link = m_link](int code, const QStringList&) {
            if (linkChanged(link)) {
                return;
            }
            if (code == 0 && m_restarting) {
                awaitRestart(tr("Network change sent. The Antenna Genius restarts and may change "
                                "address.") + codeNote, true);
            } else if (code == AntennaGeniusModel::kConfigNoReply && m_restarting) {
                awaitRestart(tr("Network change sent, but not confirmed. The Antenna Genius may be "
                                "restarting.") + codeNote, false);
            } else if (code == 0) {
                m_lastWanted.insert(QStringLiteral("network"), sent);
                finishWriting(tr("Settings applied and read back.") + codeNote, false);
            } else {
                m_restarting = false;
                finishWriting(tr("The Antenna Genius refused the change to %1 (%2).")
                                  .arg(QStringLiteral("network"), errorText(code)), true);
            }
        });
}

void AntennaGeniusSetupDialog::runMaintenance(const QString& command, const QString& title,
                                              const QString& text, const QString& confirmLabel)
{
    if (m_busy || !m_loaded || refuseWhileTransmitting() || !confirm(title, text, confirmLabel)) {
        return;
    }
    m_busy = true;
    setStatus(tr("Working…"));
    updateState();
    m_restarting = command == QLatin1String("reboot") || command == QLatin1String("conf init");
    m_model->requestConfig(command, false, this,
        [this, title, link = m_link](int code, const QStringList&) {
            if (linkChanged(link)) {
                return; // reconnecting reads the settings again
            }
            if (m_restarting && (code == 0 || code == AntennaGeniusModel::kConfigNoReply)) {
                awaitRestart(code == 0 ? tr("%1: done. The Antenna Genius is restarting.").arg(title)
                                       : tr("%1: sent, but not confirmed.").arg(title), code == 0);
                return;
            }
            finishWriting(code == 0 ? tr("%1: done.").arg(title)
                                    : tr("%1 failed (%2).").arg(title, errorText(code)), code != 0);
        });
}

} // namespace AetherSDR
