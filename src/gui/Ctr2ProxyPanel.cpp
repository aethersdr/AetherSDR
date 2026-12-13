#include "Ctr2ProxyPanel.h"

#include "CanonMessageBox.h"
#include "Ctr2AccessRule.h"
#include "GuardedSlider.h"
#include "ScopedChildWidget.h"
#include "models/Ctr2ProxyModel.h"

#include <QFile>
#include <QCheckBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIntValidator>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QPushButton>
#include <QSet>
#include <QSignalBlocker>
#include <QStyle>
#include <QStandardPaths>
#include <QVBoxLayout>

#ifdef Q_OS_LINUX
#include "core/LogManager.h"

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QTimer>

#include <utility>
#endif

namespace AetherSDR {

namespace {
// A USB row's key in m_usbRows, on its item and its widget.
constexpr int kRowKeyRole = Qt::UserRole + 1;
const char kRowKeyProperty[] = "ctr2UsbRowKey";


// A row label (the sheet's SectionLabel), or a value in the given tone.
QLabel* makeLabel(const QString& text, QWidget* parent, const char* tone = nullptr,
                  bool wrap = false)
{
    auto* label = new QLabel(text, parent);
    label->setWordWrap(wrap);
    if (tone)
        label->setProperty("tone", QString::fromLatin1(tone));
    return label;
}

QLabel* makeRowLabel(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    label->setObjectName(QStringLiteral("SectionLabel"));
    return label;
}

void setAvailability(QWidget* w, bool enabled, const QString& reason)
{
    w->setEnabled(enabled);
    w->setAccessibleDescription(enabled ? QString() : reason);
}

} // namespace

Ctr2ProxyPanel::Ctr2ProxyPanel(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("ctr2ProxyPanel"));
    setAccessibleName(tr("CTR2 Proxy"));
    buildUi();
    syncConfiguration();
    syncStatus();
    syncStats();
}

void Ctr2ProxyPanel::buildUi()
{
    auto* vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(8);

    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(6);

    grid->addWidget(makeRowLabel(tr("Mode"), this), 0, 0);
    m_modeCombo = new GuardedComboBox(this);
    m_modeCombo->setObjectName(QStringLiteral("ctr2ProxyMode"));
    m_modeCombo->setAccessibleName(tr("CTR2 connection mode"));
    m_modeCombo->addItem(tr("Wi-Fi"));
    m_modeCombo->addItem(tr("USB"));
    grid->addWidget(m_modeCombo, 0, 1, 1, 2);

    m_refreshBtn = new QPushButton(tr("Rescan"), this);
    m_refreshBtn->setObjectName(QStringLiteral("ctr2ProxyRescan"));
    m_refreshBtn->setAccessibleName(tr("Rescan local addresses and USB devices"));
    grid->addWidget(m_refreshBtn, 0, 3);

    m_listenRowLabel = makeRowLabel(tr("Listen"), this);
    grid->addWidget(m_listenRowLabel, 1, 0);
    m_listenCombo = new GuardedComboBox(this);
    m_listenCombo->setObjectName(QStringLiteral("ctr2ProxyListenAddress"));
    m_listenCombo->setAccessibleName(tr("CTR2 proxy listen address"));
    grid->addWidget(m_listenCombo, 1, 1);

    m_listenPortEdit = new QLineEdit(this);
    m_listenPortEdit->setObjectName(QStringLiteral("ctr2ProxyListenPort"));
    m_listenPortEdit->setAccessibleName(tr("CTR2 proxy listen port"));
    m_listenPortEdit->setValidator(new QIntValidator(1, 65535, m_listenPortEdit));
    m_listenPortEdit->setFixedWidth(64);
    grid->addWidget(m_listenPortEdit, 1, 2);

    m_usbRowLabel = makeRowLabel(tr("USB"), this);
    grid->addWidget(m_usbRowLabel, 2, 0, Qt::AlignTop);
    // A row per controller, each with its own Start/Stop; the selected row's
    // state, traffic and error show below.
    m_usbList = new QListWidget(this);
    m_usbList->setObjectName(QStringLiteral("ctr2ProxyUsbDevices"));
    m_usbList->setAccessibleName(tr("CTR2 USB devices"));
    m_usbList->setAccessibleDescription(
        tr("Each controller can relay at the same time; select one to see its details"));
    m_usbList->setSelectionMode(QAbstractItemView::SingleSelection);
    m_usbList->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
    m_usbList->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_usbList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    grid->addWidget(m_usbList, 2, 1, 1, 3);

    grid->addWidget(makeRowLabel(tr("Radio"), this), 3, 0);
    // Always the radio AetherSDR is connected to; captured when Start is pressed.
    m_radioLabel = makeLabel(QString(), this);
    m_radioLabel->setObjectName(QStringLiteral("ctr2ProxyRadio"));
    grid->addWidget(m_radioLabel, 3, 1, 1, 2);

    m_startBtn = new QPushButton(tr("Start"), this);
    m_startBtn->setObjectName(QStringLiteral("ctr2ProxyStart"));
    m_startBtn->setAccessibleName(tr("Start CTR2 proxy"));
    grid->addWidget(m_startBtn, 3, 3);

    m_autoStart = new QCheckBox(tr("Start automatically when AetherSDR connects to a radio"), this);
    m_autoStart->setObjectName(QStringLiteral("ctr2ProxyAutoStart"));
    m_autoStart->setToolTip(tr("Starts the relay with the setup it last started with, whenever "
                               "AetherSDR connects to a radio, and keeps trying until the CTR2 "
                               "is plugged in. In USB mode it starts every controller it has "
                               "relayed before. Stop holds one off until the next connection."));
    grid->addWidget(m_autoStart, 4, 1, 1, 3);

    grid->setColumnStretch(1, 1);
    vbox->addLayout(grid);

    m_problemLabel = makeLabel(QString(), this, "warning", true);
    m_problemLabel->setAccessibleName(tr("CTR2 proxy configuration"));
    vbox->addWidget(m_problemLabel);

    auto* statusPane = new QWidget(this);
    auto* statusBox = new QVBoxLayout(statusPane);
    statusBox->setContentsMargins(0, 0, 0, 0);
    statusBox->setSpacing(4);

    m_stateLabel = makeLabel(QString(), statusPane);
    m_stateLabel->setObjectName(QStringLiteral("ctr2ProxyState"));
    statusBox->addWidget(m_stateLabel);
    // Endpoints and traffic side by side to save vertical space.
    auto* statusRow = new QHBoxLayout;
    statusRow->setSpacing(8);
    m_endpointsLabel = makeLabel(QString(), statusPane, "secondary");
    m_endpointsLabel->setObjectName(QStringLiteral("ctr2ProxyEndpoints"));
    // Carries a device's own product string; never render it as rich text.
    m_endpointsLabel->setTextFormat(Qt::PlainText);
    m_endpointsLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    // Let long endpoints clip rather than widen the window.
    m_endpointsLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    statusRow->addWidget(m_endpointsLabel, 1);
    m_traffic = new QWidget(statusPane);
    m_traffic->setObjectName(QStringLiteral("ctr2ProxyTraffic"));
    auto* table = new QGridLayout(m_traffic);
    table->setContentsMargins(0, 0, 0, 0);
    table->setHorizontalSpacing(12);
    table->setVerticalSpacing(2);
    // Values right-aligned in columns wide enough for 10 digits, in fixed-
    // width digits: a count gaining a digit grows leftward inside its column.
    const auto value = [this] {
        QLabel* l = makeLabel(QStringLiteral("0"), m_traffic, "readout");
        l->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        QFont f = l->font();
        f.setFeature(QFont::Tag("tnum"), 1);
        l->setFont(f);
        return l;
    };
    const auto name = [this](const QString& text) {
        QLabel* l = makeLabel(text, m_traffic, "secondary");
        l->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        return l;
    };
    const auto header = [this](const QString& text) {
        QLabel* l = makeLabel(text, m_traffic, "secondary");
        l->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        return l;
    };
    table->addWidget(header(tr("\u2191 Radio")), 0, 1);
    table->addWidget(header(tr("\u2193 CTR2")), 0, 2);
    table->addWidget(name(tr("Bytes")), 1, 0);
    table->addWidget(m_bytesUp = value(), 1, 1);
    table->addWidget(m_bytesDown = value(), 1, 2);
    table->addWidget(name(tr("Queued")), 2, 0);
    table->addWidget(m_queuedUp = value(), 2, 1);
    table->addWidget(m_queuedDown = value(), 2, 2);
    table->addWidget(m_udpName = name(tr("UDP")), 3, 0);
    table->addWidget(m_udpUp = value(), 3, 1);
    table->addWidget(m_udpDown = value(), 3, 2);
    table->addWidget(m_extraName = name(QString()), 4, 0);
    table->addWidget(m_extraValue = value(), 4, 2);
    const int column = m_bytesUp->fontMetrics().horizontalAdvance(QStringLiteral("0,000,000,000"));
    table->setColumnMinimumWidth(1, column);
    table->setColumnMinimumWidth(2, column);
    statusRow->addWidget(m_traffic, 0, Qt::AlignTop);
    statusBox->addLayout(statusRow);
    m_errorLabel = makeLabel(QString(), statusPane, "danger", true);
    m_errorLabel->setObjectName(QStringLiteral("ctr2ProxyError"));
    // The error can carry a device's own product string; never render it as rich text.
    m_errorLabel->setTextFormat(Qt::PlainText);
    statusBox->addWidget(m_errorLabel);
    vbox->addWidget(statusPane);

    connect(m_autoStart, &QCheckBox::toggled, this, [this](bool on) {
        if (m_model)
            m_model->setAutoStart(on);
    });
    connect(m_modeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (m_model) {
            m_model->setTransport(idx == 1 ? Ctr2ProxyModel::Transport::Usb
                                           : Ctr2ProxyModel::Transport::Wifi);
        }
    });
    connect(m_listenCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (m_model) {
            m_model->setListenAddress(idx > 0 ? m_listenCombo->itemText(idx) : QString());
        }
    });
    connect(m_usbList, &QListWidget::currentItemChanged, this, [this](QListWidgetItem* item) {
        // A controller not plugged in has no path, and never becomes the focus.
        if (m_model && item && !item->data(Qt::UserRole).toString().isEmpty()) {
            m_model->setUsbDevicePath(item->data(Qt::UserRole).toString());
        }
    });
    connect(m_listenPortEdit, &QLineEdit::textChanged, this, [this](const QString& text) {
        if (m_model) {
            m_model->setListenPortText(text);
        }
    });
    connect(m_refreshBtn, &QPushButton::clicked, this, [this] {
        if (m_model) {
            m_model->refreshDevices();
        }
    });
    connect(m_startBtn, &QPushButton::clicked, this, &Ctr2ProxyPanel::onStartClicked);
}

void Ctr2ProxyPanel::onStartClicked()
{
    if (!m_model || m_installingRule) {
        return;
    }
    if (m_model->isRunning()) {
        m_model->stopByOperator();
        return;
    }
#ifdef Q_OS_LINUX
    if (m_model->usbDeviceNeedsAccessRule()) {
        offerUsbAccessRule();
        return;
    }
#endif
    m_model->start();
}

void Ctr2ProxyPanel::onUsbRowClicked(const QString& path)
{
    if (!m_model || m_installingRule) {
        return;
    }
    if (m_model->isRunning(path)) {
        m_model->stopByOperator(path);
        return;
    }
    // The row pressed becomes the focus: the access rule's offer, and the
    // Start that follows it, act on the focus.
    m_model->setUsbDevicePath(path);
#ifdef Q_OS_LINUX
    if (m_model->usbDeviceNeedsAccessRule(path)) {
        offerUsbAccessRule();
        return;
    }
#endif
    m_model->start(path);
}

#ifdef Q_OS_LINUX
namespace {

const QString kRuleResource = QStringLiteral(":/udev/70-aethersdr-ctr2.rules");
const QString kRuleTarget = QStringLiteral("/etc/udev/rules.d/70-aethersdr-ctr2.rules");

QString loadRule()
{
    QFile file(kRuleResource);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

// True when this build's rule is the one udev uses, locally or as packaged.
// Then a password prompt cannot help: the ACL is missing for another reason.
// An older copy in /etc masks a current packaged one, and is not installed.
bool ruleAlreadyInstalled(const QString& rule)
{
    return udevRuleInEffect(udevRuleDirs(), QStringLiteral("70-aethersdr-ctr2.rules"), rule);
}

} // namespace

// Linux opens USB devices like the CTR2 to root only until a udev rule grants
// the logged-in user access. Offer to install it rather than leave the
// operator with a permissions error.
bool Ctr2ProxyPanel::accessRuleInstalled()
{
    return ruleAlreadyInstalled(loadRule());
}

bool Ctr2ProxyPanel::offerAccessRule(RuleUse use, std::function<void()> afterInstalled)
{
    if (m_installingRule) {
        return false;
    }
    m_afterRule = std::move(afterInstalled);
    return offerUsbAccessRule(use);
}

bool Ctr2ProxyPanel::offerUsbAccessRule(RuleUse use)
{
    const bool firmware = use == RuleUse::DownloadMode;
    const bool relay = use == RuleUse::Relay;
    if (ruleAlreadyInstalled(loadRule())) {
        m_afterRule = nullptr;
        ScopedChildWidget<CanonMessageBox> box(
            tr("CTR2 USB access"),
            firmware ? tr("The CTR2 access rule is already installed, but this login still "
                          "cannot open the CTR2-Max in download mode.")
                     : tr("The CTR2 access rule is already installed, but this login still "
                          "cannot open the CTR2."), this);
        box.get()->setInformativeText(
            firmware ? tr("Press Install again in a moment, or unplug the CTR2-Max and put it "
                          "back in download mode. The rule only opens it to whoever is logged "
                          "in at this computer's own screen, so a remote or background "
                          "session cannot use it.")
                     : (relay ? tr("Unplug the CTR2, plug it back in, then press Start. ")
                              : tr("Unplug the CTR2, plug it back in, then try again. "))
                           + tr("The rule only opens the CTR2 to whoever is logged in at this "
                                "computer's own screen, so a remote or background session "
                                "cannot use it."));
        box.get()->setDefaultButton(box.get()->addButton(tr("OK"), CanonMessageBox::Role::Accept));
        box.get()->exec();
        return false;
    }
    if (QStandardPaths::findExecutable(QStringLiteral("pkexec")).isEmpty()) {
        m_afterRule = nullptr;
        showManualRuleInstructions(tr("pkexec is not installed"));
        return false;
    }

    ScopedChildWidget<CanonMessageBox> box(
        firmware ? tr("Allow AetherSDR to install firmware on the CTR2-Max?")
                 : tr("Allow AetherSDR to use the CTR2?"),
        firmware ? tr("Linux only lets the administrator open the CTR2-Max's port in "
                      "download mode, so AetherSDR cannot install firmware on it yet.")
                 : tr("Linux only lets the administrator open USB devices such as the CTR2, "
                      "so AetherSDR cannot talk to it yet."),
        this);
    box.get()->setInformativeText(
        tr("AetherSDR can install a small system rule that lets whoever is logged in "
           "at this computer open CTR2 controllers, and the USB serial port of ESP32-S3 "
           "boards, which the CTR2-Max uses in download mode for firmware installs. You "
           "will be asked for your administrator password once; after that it works "
           "every time.\n\nThe rule is written to %1.")
            .arg(kRuleTarget));
    box.get()->addButton(tr("Not now"), CanonMessageBox::Role::Reject);
    QPushButton* install = box.get()->addButton(tr("Install rule"), CanonMessageBox::Role::Accept);
    box.get()->setDefaultButton(install);
    box.get()->exec();
    if (box && box.get()->clickedButton() == install) {
        installUsbAccessRule(use);
        return true;
    }
    m_afterRule = nullptr;
    return false;
}

// No usable polkit: save the rule where the operator can copy it by hand.
void Ctr2ProxyPanel::showManualRuleInstructions(const QString& why)
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    const QString saved = dir + QStringLiteral("/70-aethersdr-ctr2.rules");
    const QByteArray rule = loadRule().toUtf8();
    QFile out(saved);
    const bool wrote = !rule.isEmpty() && QDir().mkpath(dir)
        && out.open(QIODevice::WriteOnly) && out.write(rule) == rule.size();
    out.close();
    if (!wrote) {
        qCWarning(lcDevices) << "CTR2: could not save the udev rule to" << saved;
        ScopedChildWidget<CanonMessageBox> box(
            tr("CTR2 USB access"),
            tr("Linux only lets the administrator open USB devices such as the CTR2. "
               "AetherSDR could not ask for permission (%1), and could not save the "
               "access rule to %2 for you to install by hand.").arg(why, saved), this);
        box.get()->setDefaultButton(box.get()->addButton(tr("OK"), CanonMessageBox::Role::Accept));
        box.get()->exec();
        return;
    }
    ScopedChildWidget<CanonMessageBox> box(
        tr("CTR2 USB access"),
        tr("Linux only lets the administrator open USB devices such as the CTR2, "
           "and AetherSDR could not ask for permission: %1.\n\n"
           "To allow it, run these commands in a terminal, then unplug and "
           "replug the CTR2:").arg(why), this);
    box.get()->setInformativeText(
        QStringLiteral("sudo cp '%1' '%2'\n"
                       "sudo udevadm control --reload-rules\n"
                       "sudo udevadm trigger --subsystem-match=hidraw\n"
                       "sudo udevadm trigger --subsystem-match=tty "
                       "--property-match=ID_VENDOR_ID=303a --property-match=ID_VENDOR_ID=2886")
            .arg(saved, kRuleTarget));
    box.get()->setTextSelectable(true);
    box.get()->setDefaultButton(box.get()->addButton(tr("OK"), CanonMessageBox::Role::Accept));
    box.get()->exec();
}

void Ctr2ProxyPanel::installUsbAccessRule(RuleUse use)
{
    m_installingRule = true;
    syncConfiguration();

    auto fail = [this](const QString& detail) {
        m_installingRule = false;
        m_afterRule = nullptr;
        syncConfiguration();
        ScopedChildWidget<CanonMessageBox> box(
            tr("CTR2 USB access"),
            tr("The CTR2 access rule could not be installed."), this);
        if (!detail.isEmpty()) {
            box.get()->setInformativeText(detail);
        }
        box.get()->setDefaultButton(box.get()->addButton(tr("OK"), CanonMessageBox::Role::Accept));
        box.get()->exec();
    };

    const QString rule = loadRule();
    if (rule.isEmpty()) {
        qCWarning(lcDevices) << "CTR2: udev rule resource missing" << kRuleResource;
        fail(tr("This build is missing its copy of the rule."));
        return;
    }

    // Runs as root via polkit. The rule is passed as an argv element, never
    // interpolated into the script. settle waits for the ACL to be applied.
    static const QString kScript = QStringLiteral(
        "set -e; "
        "printf '%s' \"$1\" > \"$2\"; "
        "udevadm control --reload-rules; "
        // hidraw nodes carry no ID_VENDOR_ID before systemd 256, so they are
        // all retriggered; ttys only for Espressif and Seeed devices.
        "udevadm trigger --subsystem-match=hidraw; "
        "udevadm trigger --subsystem-match=tty "
        "--property-match=ID_VENDOR_ID=303a --property-match=ID_VENDOR_ID=2886; "
        "udevadm settle --timeout=5 || true");

    auto* proc = new QProcess(this);
    // If pkexec cannot start, finished never fires. A crash emits both
    // signals, so drop the other handler before showing the one dialog.
    connect(proc, &QProcess::errorOccurred, this, [proc, fail](QProcess::ProcessError) {
        if (proc->state() != QProcess::NotRunning) {
            return;
        }
        QObject::disconnect(proc, nullptr, nullptr, nullptr);
        const QString why = proc->errorString();
        proc->deleteLater();
        fail(why);
    });
    connect(proc, &QProcess::finished, this, [this, proc, fail, use](int code, QProcess::ExitStatus) {
        const QString err = QString::fromLocal8Bit(proc->readAllStandardError()).trimmed();
        proc->deleteLater();
        if (code == 0 && use != RuleUse::Relay) {
            // Carry on with the CTR2 window's action. On the hardware run the
            // ACL was in place by then; if a port is still denied, the window
            // retries once more before saying anything.
            m_installingRule = false;
            syncConfiguration();
            if (auto next = std::exchange(m_afterRule, nullptr))
                next();
            return;
        }
        if (code == 0) {
            startAfterRuleInstalled(12);
            return;
        }
        qCWarning(lcDevices) << "CTR2: udev rule install failed, code" << code << err;
        m_afterRule = nullptr;
        if (code == 126) {  // the operator dismissed the polkit dialog
            m_installingRule = false;
            syncConfiguration();
            return;
        }
        if (code == 127) {  // not authorized, or no polkit agent to ask with
            m_installingRule = false;
            syncConfiguration();
            showManualRuleInstructions(err.isEmpty() ? tr("authorization failed") : err);
            return;
        }
        fail(err);
    });
    proc->start(QStandardPaths::findExecutable(QStringLiteral("pkexec")),
                {QStringLiteral("/bin/sh"), QStringLiteral("-c"), kScript,
                 QStringLiteral("aethersdr"), rule, kRuleTarget});
}

// The ACL lands asynchronously after the trigger; wait briefly for it, then
// carry on with the Start the operator asked for.
void Ctr2ProxyPanel::startAfterRuleInstalled(int attemptsLeft)
{
    if (!m_model) {
        m_installingRule = false;
        return;
    }
    if (m_model->usbDeviceNeedsAccessRule() && attemptsLeft > 0) {
        QTimer::singleShot(250, this, [this, attemptsLeft] {
            startAfterRuleInstalled(attemptsLeft - 1);
        });
        return;
    }
    m_installingRule = false;
    syncConfiguration();
    if (m_model->transport() != Ctr2ProxyModel::Transport::Usb) {
        return;  // the Start was for USB; never start another transport from here
    }
    if (m_model->usbDeviceNeedsAccessRule()) {
        ScopedChildWidget<CanonMessageBox> box(
            tr("CTR2 USB access"),
            tr("The access rule is installed. Unplug the CTR2, plug it back in, "
               "then press Start."), this);
        box.get()->setDefaultButton(box.get()->addButton(tr("OK"), CanonMessageBox::Role::Accept));
        box.get()->exec();
        return;
    }
    m_model->start();
}
#endif

void Ctr2ProxyPanel::setModel(Ctr2ProxyModel* model)
{
    if (m_model) {
        disconnect(m_model, nullptr, this, nullptr);
    }
    m_model = model;
    if (m_model) {
        connect(m_model, &Ctr2ProxyModel::listenAddressesChanged, this, &Ctr2ProxyPanel::syncAddresses);
        connect(m_model, &Ctr2ProxyModel::configurationChanged, this, &Ctr2ProxyPanel::syncConfiguration);
        connect(m_model, &Ctr2ProxyModel::stateChanged, this, &Ctr2ProxyPanel::syncConfiguration);
        connect(m_model, &Ctr2ProxyModel::stateChanged, this, &Ctr2ProxyPanel::syncStatus);
        connect(m_model, &Ctr2ProxyModel::endpointsChanged, this, &Ctr2ProxyPanel::syncStatus);
        connect(m_model, &Ctr2ProxyModel::lastErrorChanged, this, &Ctr2ProxyPanel::syncStatus);
        connect(m_model, &Ctr2ProxyModel::statsChanged, this, &Ctr2ProxyPanel::syncStats);
        connect(m_model, &Ctr2ProxyModel::firmwareVersionChanged, this, &Ctr2ProxyPanel::syncUsbRows);
        connect(m_model, &Ctr2ProxyModel::extensionsChanged, this, &Ctr2ProxyPanel::syncUsbRows);
        connect(m_model, &Ctr2ProxyModel::autoStartChanged, this, [this] {
            const QSignalBlocker block(m_autoStart);
            m_autoStart->setChecked(m_model->autoStart());
        });
    }
    {
        const QSignalBlocker block(m_autoStart);
        m_autoStart->setChecked(m_model && m_model->autoStart());
        m_autoStart->setEnabled(m_model != nullptr);
    }
    syncAddresses();
    syncConfiguration();
    syncStatus();
    syncStats();
}

void Ctr2ProxyPanel::syncAddresses()
{
    {
        const QSignalBlocker block(m_listenCombo);
        m_listenCombo->clear();
        // Placeholder first: the listen address is always an explicit choice.
        m_listenCombo->addItem(tr("Select address"));
        if (m_model) {
            m_listenCombo->addItems(m_model->availableListenAddresses());
            const int idx = m_listenCombo->findText(m_model->listenAddress());
            m_listenCombo->setCurrentIndex(idx > 0 ? idx : 0);
            if (idx <= 0 && !m_model->listenAddress().isEmpty() && !m_model->isRunning()) {
                m_model->setListenAddress(QString());
            }
        }
    }
    {
        const QSignalBlocker block(m_usbList);
        syncUsbRowSet();
        // Tab walks the rows' buttons in list order, from the list to what
        // sits below it, rather than after everything else as created.
        QWidget* previous = m_usbList;
        for (int i = 0; i < m_usbList->count(); ++i) {
            const auto it = m_usbRows.constFind(m_usbList->item(i)->data(kRowKeyRole).toString());
            if (it == m_usbRows.constEnd())
                continue;
            setTabOrder(previous, it->forget);
            setTabOrder(it->forget, it->button);
            previous = it->button;
        }
        setTabOrder(previous, m_startBtn);
        setTabOrder(m_startBtn, m_autoStart);
        if (m_model) {
            const auto it = m_usbRows.constFind(m_model->usbDevicePath());
            if (it != m_usbRows.constEnd())
                m_usbList->setCurrentItem(it->item);
        }
    }
    syncUsbRows();
}

namespace {
// The device as listed: a row is kept only while its device is listed the
// same way, as a CTR2-Max that switches firmware comes back at the same path
// as another product.
QString usbIdentity(const Ctr2HidPort::DeviceInfo& d)
{
    return QStringList{d.path, QString::number(d.vendorId), QString::number(d.productId),
                       d.manufacturer, d.product, d.serial}
        .join(QChar(0x1F));
}

// A remembered device not plugged in: keyed by its identity, which no HID
// path starts with.
QString absentKey(const QString& serial, quint16 vendorId, quint16 productId)
{
    return QStringList{QStringLiteral("\x1F" "remembered"), QString::number(vendorId),
                       QString::number(productId), serial}
        .join(QChar(0x1F));
}

// "303a:1001 #B81F3FC45888", as the device list's labels show it.
QString rememberedIds(const Ctr2RelaySettings::UsbDevice& d)
{
    return QStringLiteral("%1:%2 #%3")
        .arg(d.vendorId, 4, 16, QLatin1Char('0'))
        .arg(d.productId, 4, 16, QLatin1Char('0'))
        .arg(d.serial);
}

} // namespace

void Ctr2ProxyPanel::syncUsbRowSet()
{
    const QList<Ctr2HidPort::DeviceInfo> devices =
        m_model ? m_model->availableUsbDevices() : QList<Ctr2HidPort::DeviceInfo>();
    const QList<Ctr2RelaySettings::UsbDevice> absent =
        m_model ? m_model->absentUsbDevices() : QList<Ctr2RelaySettings::UsbDevice>();
    const auto setKey = [this](UsbRow& row, const QString& key) {
        row.item->setData(kRowKeyRole, key);
        m_usbList->itemWidget(row.item)->setProperty(kRowKeyProperty, key);
    };
    // A remembered device plugged back in takes over its unplugged row: the
    // same widgets, now the device's live row.
    for (const Ctr2HidPort::DeviceInfo& d : devices) {
        if (d.serial.isEmpty() || m_usbRows.contains(d.path))
            continue;
        const QString key = absentKey(d.serial, d.vendorId, d.productId);
        if (!m_usbRows.contains(key))
            continue;
        UsbRow row = m_usbRows.take(key);
        row.absent = false;
        row.path = d.path;
        row.identity = usbIdentity(d);
        row.item->setFlags(QListWidgetItem().flags());
        row.item->setData(Qt::UserRole, d.path);
        row.item->setToolTip(d.label());
        row.name->setText(d.shortName());
        setKey(row, d.path);
        m_usbRows.insert(d.path, row);
    }
    // The rows to show, in order: the device list's, then the unplugged ones.
    QStringList keys;
    QSet<QString> listed;
    for (const Ctr2HidPort::DeviceInfo& d : devices) {
        keys.append(d.path);
        listed.insert(usbIdentity(d));
    }
    for (const Ctr2RelaySettings::UsbDevice& r : absent) {
        const QString key = absentKey(r.serial, r.vendorId, r.productId);
        keys.append(key);
        listed.insert(key);
    }
    // Rows whose device went, or is listed differently now, go.
    for (auto it = m_usbRows.begin(); it != m_usbRows.end();) {
        if (!listed.contains(it->identity)) {
            delete it->item;   // its row widget goes with it
            it = m_usbRows.erase(it);
        } else {
            ++it;
        }
    }
    // Each row at its place: kept rows move there, new ones are made there.
    for (int i = 0; i < keys.size(); ++i) {
        const auto it = m_usbRows.find(keys[i]);
        if (it == m_usbRows.end()) {
            addUsbRow(i, keys[i]);
            UsbRow& row = m_usbRows[keys[i]];
            if (i < devices.size()) {
                const Ctr2HidPort::DeviceInfo& d = devices[i];
                row.path = d.path;
                row.identity = usbIdentity(d);
                row.item->setData(Qt::UserRole, d.path);
                row.item->setToolTip(d.label());
                row.name->setText(d.shortName());   // from the device: never rich text
            } else {
                const Ctr2RelaySettings::UsbDevice& r = absent[i - devices.size()];
                row.absent = true;
                row.identity = keys[i];
                row.serial = r.serial;
                row.vendorId = r.vendorId;
                row.productId = r.productId;
                // Not plugged in: shown, and Forget, but never the focus.
                row.item->setFlags(Qt::ItemIsEnabled);
                row.item->setData(Qt::UserRole, QString());
                const QString name = Ctr2ProxyModel::rememberedName(r);
                row.item->setToolTip(tr("%1 (%2), not connected").arg(name, rememberedIds(r)));
                row.name->setText(name);
                row.version->setText(rememberedIds(r));
            }
            continue;
        }
        const int from = m_usbList->row(it->item);
        if (from != i)
            m_usbList->model()->moveRow(QModelIndex(), from, QModelIndex(), i);
    }
}

void Ctr2ProxyPanel::addUsbRow(int position, const QString& key)
{
    UsbRow row;
    row.item = new QListWidgetItem;
    m_usbList->insertItem(position, row.item);
    row.item->setData(kRowKeyRole, key);
    auto* w = new QWidget(m_usbList);
    w->setProperty(kRowKeyProperty, key);
    auto* h = new QHBoxLayout(w);
    h->setContentsMargins(4, 2, 4, 2);
    h->setSpacing(8);
    // Device strings come from the device: never rich text.
    row.name = makeLabel(QString(), w);
    row.name->setTextFormat(Qt::PlainText);
    row.version = makeLabel(QString(), w, "secondary");
    row.version->setTextFormat(Qt::PlainText);
    row.state = makeLabel(QString(), w, "secondary");
    row.button = new QPushButton(tr("Start"), w);
    row.button->setObjectName(QStringLiteral("ctr2ProxyUsbStart"));
    // Beside Start, as the row's other control: the automatic start
    // stops starting this controller.
    row.forget = new QPushButton(tr("Forget"), w);
    row.forget->setObjectName(QStringLiteral("ctr2ProxyUsbForget"));
    row.forget->setToolTip(tr("Stop starting this controller automatically"));
    row.forget->setVisible(false);
    h->addWidget(row.name);
    h->addWidget(row.version);
    h->addStretch(1);
    h->addWidget(row.state);
    h->addWidget(row.forget);
    h->addWidget(row.button);
    // By the row's key when pressed: a row taken over by a device plugged
    // back in is under that device's path by then.
    connect(row.button, &QPushButton::clicked, this, [this, w] {
        const auto it = m_usbRows.constFind(w->property(kRowKeyProperty).toString());
        if (it != m_usbRows.constEnd() && !it->absent)
            onUsbRowClicked(it->path);
    });
    connect(row.forget, &QPushButton::clicked, this, [this, w] {
        const auto it = m_usbRows.constFind(w->property(kRowKeyProperty).toString());
        if (!m_model || m_installingRule || it == m_usbRows.constEnd())
            return;
        if (it->absent)
            m_model->forgetUsbDevice(Ctr2RelaySettings::UsbDevice{it->serial, it->vendorId, it->productId});
        else
            m_model->forgetUsbDevice(it->path);
    });
    row.item->setSizeHint(w->sizeHint());
    m_usbList->setItemWidget(row.item, w);
    m_usbRows.insert(key, row);
}

// Each row as tall as its widgets under the window's sheet, which is applied
// only once the panel is in the window, and the list tall enough for every row
// without scrolling, up to four.
void Ctr2ProxyPanel::fitUsbList()
{
    int all = 0, shown = 0;
    for (int i = 0; i < m_usbList->count(); ++i) {
        QListWidgetItem* item = m_usbList->item(i);
        if (QWidget* w = m_usbList->itemWidget(item)) {
            w->ensurePolished();
            // A little over the widgets' own height: the item's rectangle is
            // inset from its size hint, which clipped the buttons' edges.
            const QSize hint = w->sizeHint() + QSize(0, 6);
            if (item->sizeHint() != hint)
                item->setSizeHint(hint);
        }
        all += item->sizeHint().height();
        if (i < 4)
            shown += item->sizeHint().height();
    }
    m_usbList->doItemsLayout();
    // The frame and the sheet's padding around the rows.
    const int around = qMax(0, m_usbList->sizeHint().height() - all);
    const int height = qMax(shown, m_usbList->fontMetrics().height() + 12) + around;
    if (m_usbList->height() != height)
        m_usbList->setFixedHeight(height);
}

void Ctr2ProxyPanel::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::StyleChange)
        fitUsbList();
}

void Ctr2ProxyPanel::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    fitUsbList();
}

void Ctr2ProxyPanel::syncUsbRows()
{
    const auto setTone = [](QLabel* label, const QString& tone) {
        if (label->property("tone").toString() == tone)
            return;
        label->setProperty("tone", tone);
        label->style()->unpolish(label);
        label->style()->polish(label);
    };
    for (auto it = m_usbRows.constBegin(); it != m_usbRows.constEnd(); ++it) {
        const UsbRow& row = it.value();
        const QString name = row.name->text();
        // Dimmed while not plugged in: its name, identity and state, and
        // only Forget.
        setTone(row.name, row.absent ? QStringLiteral("secondary") : QString());
        row.button->setVisible(!row.absent);
        if (row.absent) {
            const QString state = tr("Not connected");
            row.state->setText(state);
            setTone(row.state, QStringLiteral("secondary"));
            const Ctr2RelaySettings::UsbDevice id{row.serial, row.vendorId, row.productId};
            row.forget->setVisible(m_model && !m_installingRule && m_model->canForgetUsbDevice(id));
            row.forget->setAccessibleName(tr("Forget %1").arg(name));
            row.forget->setAccessibleDescription(tr("%1 is no longer started automatically").arg(name));
            row.item->setData(Qt::AccessibleTextRole,
                              QStringList{name, row.version->text(), state}.join(QStringLiteral(", ")));
            continue;
        }
        const QString& path = row.path;
        const bool running = m_model && m_model->isRunning(path);
        const QString version = m_model ? m_model->usbFirmwareVersion(path) : QString();
        row.version->setText(version);
        const QString error = m_model ? m_model->lastError(path) : QString();
        const QString state = !m_model ? QString()
            : running              ? m_model->stateText(path)
            : !error.isEmpty()     ? tr("Stopped")
                                   : tr("Idle");
        row.state->setText(state);
        // Relaying reads in the normal ink; idle dims, a stop with an error is red.
        setTone(row.state, running ? QString() : (error.isEmpty() ? QStringLiteral("secondary")
                                                                  : QStringLiteral("danger")));
        const QString problem = m_model && !running ? m_model->configurationProblem(path) : QString();
        row.button->setText(running ? tr("Stop") : tr("Start"));
        row.button->setEnabled(m_model && !m_installingRule && (running || problem.isEmpty()));
        row.button->setAccessibleName(running ? tr("Stop relaying %1").arg(name)
                                              : tr("Start relaying %1").arg(name));
        row.button->setAccessibleDescription(m_installingRule ? tr("Waiting for administrator approval")
                                                              : problem);
        row.forget->setVisible(m_model && !m_installingRule && m_model->canForgetUsbDevice(path));
        row.forget->setAccessibleName(tr("Forget %1").arg(name));
        row.forget->setAccessibleDescription(tr("%1 is no longer started automatically").arg(name));
        QStringList spoken{name};
        if (!version.isEmpty())
            spoken << tr("firmware %1").arg(version);
        spoken << state;
        row.item->setData(Qt::AccessibleTextRole, spoken.join(QStringLiteral(", ")));
    }
    fitUsbList();
}

void Ctr2ProxyPanel::syncConfiguration()
{
    const bool haveModel = m_model != nullptr;
    const bool running = haveModel && m_model->isRunning();
    const bool editable = haveModel && !running && !m_installingRule;
    const bool usb = haveModel && m_model->transport() == Ctr2ProxyModel::Transport::Usb;
    const QString frozen = !haveModel     ? tr("Proxy unavailable")
        : m_installingRule ? tr("Waiting for administrator approval")
                           : tr("Stop the proxy to change its settings");

    if (haveModel) {
        const QSignalBlocker block(m_modeCombo);
        m_modeCombo->setCurrentIndex(usb ? 1 : 0);
    }
    setAvailability(m_modeCombo, editable, frozen);
    // In USB mode a controller can be plugged in while others relay.
    setAvailability(m_refreshBtn, editable || (haveModel && usb && !m_installingRule), frozen);
    const QString wifiOnly = tr("Used in Wi-Fi mode only");
    setAvailability(m_listenCombo, editable && !usb, editable ? wifiOnly : frozen);
    setAvailability(m_listenPortEdit, editable && !usb, editable ? wifiOnly : frozen);
    const bool usbAvailable = haveModel && m_model->usbAvailable();
    const QString usbReason = !usbAvailable
        ? tr("This build has no USB HID support (hidapi)")
        : tr("Used in USB mode only");
    setAvailability(m_usbList, usb && usbAvailable && !m_installingRule,
                    m_installingRule ? frozen : usbReason);
    // Only the row the mode uses is shown; the grid collapses the hidden one.
    m_listenRowLabel->setVisible(!usb);
    m_listenCombo->setVisible(!usb);
    m_listenPortEdit->setVisible(!usb);
    m_usbRowLabel->setVisible(usb);
    m_usbList->setVisible(usb);

    if (haveModel) {
        if (m_listenPortEdit->text() != m_model->listenPortText()) {
            m_listenPortEdit->setText(m_model->listenPortText());
        }
    }

    if (haveModel) {
        const QString radio = m_model->aetherRadioLabel();
        m_radioLabel->setText(radio.isEmpty() ? tr("Not connected") : radio);
        m_radioLabel->setAccessibleName(tr("Relay radio: %1").arg(m_radioLabel->text()));
    }

    // USB: the selected controller's; its own row button starts it.
    const bool focusRunning = haveModel
        && (usb ? m_model->isRunning(m_model->usbDevicePath()) : running);
    const QString problem = haveModel && !focusRunning && !m_installingRule
        ? m_model->configurationProblem() : QString();
    // While running, the hint that the CTR2 has not answered the link.
    const QString hint = problem.isEmpty() && focusRunning ? m_model->noAnswerHint() : problem;
    m_problemLabel->setText(hint);
    m_problemLabel->setAccessibleName(problem.isEmpty() && focusRunning
                                          ? tr("CTR2 link status")
                                          : tr("CTR2 proxy configuration"));
    m_problemLabel->setVisible(!hint.isEmpty());
    // Wi-Fi's Start; USB rows carry their own.
    m_startBtn->setVisible(!usb);
    m_startBtn->setText(m_installingRule ? tr("Authorizing\u2026")
                                          : (running ? tr("Stop") : tr("Start")));
    m_startBtn->setAccessibleName(m_installingRule ? tr("Authorizing CTR2 USB access")
                                  : (running ? tr("Stop CTR2 proxy") : tr("Start CTR2 proxy")));
    m_startBtn->setEnabled(haveModel && !m_installingRule && (running || problem.isEmpty()));
    m_startBtn->setAccessibleDescription(
        !haveModel ? tr("Proxy unavailable")
        : m_installingRule ? frozen
        : (running ? QString() : problem));
    if (haveModel && usb) {
        const auto it = m_usbRows.constFind(m_model->usbDevicePath());
        if (it != m_usbRows.constEnd() && m_usbList->currentItem() != it->item) {
            const QSignalBlocker block(m_usbList);
            m_usbList->setCurrentItem(it->item);
        }
    }
    syncUsbRows();
}

void Ctr2ProxyPanel::syncStatus()
{
    if (!m_model) {
        m_stateLabel->setText(tr("State: Stopped"));
        m_endpointsLabel->clear();
        m_errorLabel->clear();
        m_errorLabel->hide();
        return;
    }
    const bool usbMode = m_model->transport() == Ctr2ProxyModel::Transport::Usb;
    const auto focus = m_usbRows.constFind(m_model->usbDevicePath());
    // USB: the selected controller's, named, as several may relay.
    m_stateLabel->setText(usbMode && focus != m_usbRows.constEnd()
                              ? tr("%1: %2").arg(focus->name->text(), m_model->stateText())
                              : tr("State: %1").arg(m_model->stateText()));
    m_stateLabel->setAccessibleName(m_stateLabel->text());

    const bool usb = m_model->transport() == Ctr2ProxyModel::Transport::Usb;
    QStringList parts;
    if (!m_model->listenerEndpoint().isEmpty()) {
        parts << tr("Listen %1").arg(m_model->listenerEndpoint());
    }
    if (!m_model->peerEndpoint().isEmpty()) {
        parts << (usb ? tr("USB %1") : tr("CTR2 %1")).arg(m_model->peerEndpoint());
    }
    if (usb && m_model->usbCarriesTci(m_model->usbDevicePath())) {
        parts << tr("To AetherSDR's TCI server");
    } else if (!m_model->radioEndpoint().isEmpty()
        && (usb ? m_model->isRunning(m_model->usbDevicePath()) : m_model->isRunning())) {
        parts << tr("Radio %1").arg(m_model->radioEndpoint());
    }
    m_endpointsLabel->setText(parts.join(QStringLiteral("\n")));
    m_endpointsLabel->setAccessibleName(parts.join(QStringLiteral(", ")));

    const QString err = m_model->lastError();
    m_errorLabel->setText(err.isEmpty() ? QString() : tr("Last error: %1").arg(err));
    m_errorLabel->setVisible(!err.isEmpty());
    m_errorLabel->setAccessibleName(m_errorLabel->text());
    syncUsbRows();
}

void Ctr2ProxyPanel::syncStats()
{
    const TcpByteProxy::Stats s = m_model ? m_model->stats() : TcpByteProxy::Stats{};
    const bool usb = m_model && m_model->transport() == Ctr2ProxyModel::Transport::Usb;
    const QLocale locale;
    const auto n = [&locale](quint64 v) { return locale.toString(v); };
    m_bytesUp->setText(n(s.toUpstream));
    m_bytesDown->setText(n(s.toDownstream));
    m_queuedUp->setText(n(static_cast<quint64>(qMax<qint64>(0, s.queuedToUpstream))));
    m_queuedDown->setText(n(static_cast<quint64>(qMax<qint64>(0, s.queuedToDownstream))));
    // The rows depend only on the mode, never on the counts.
    m_udpName->setVisible(usb);
    m_udpUp->setVisible(usb);
    m_udpDown->setVisible(usb);
    m_udpUp->setText(n(s.datagramsToRadio));
    m_udpDown->setText(n(s.datagramsToDevice));
    m_extraName->setText(usb ? tr("Dropped") : tr("Rejected"));
    m_extraValue->setText(n(usb ? s.datagramsDropped : s.rejectedClients));

    QStringList spoken{
        tr("To radio %1 bytes, %2 queued").arg(n(s.toUpstream),
                                               n(static_cast<quint64>(qMax<qint64>(0, s.queuedToUpstream)))),
        tr("To CTR2 %1 bytes, %2 queued").arg(n(s.toDownstream),
                                              n(static_cast<quint64>(qMax<qint64>(0, s.queuedToDownstream))))};
    if (usb) {
        spoken << tr("UDP: %1 to radio, %2 to CTR2, %3 dropped")
                      .arg(n(s.datagramsToRadio), n(s.datagramsToDevice), n(s.datagramsDropped));
    } else {
        spoken << tr("Rejected extra clients: %1").arg(n(s.rejectedClients));
    }
    m_traffic->setAccessibleName(spoken.join(QStringLiteral(", ")));
}

} // namespace AetherSDR
