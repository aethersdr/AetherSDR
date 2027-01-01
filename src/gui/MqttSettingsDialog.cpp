#include "MqttSettingsDialog.h"
#include "GlassGround.h"
#include "CanonIndicators.h"
#include "FramelessResizer.h"
#include "ModemChrome.h"

#include "core/AppSettings.h"
#include "core/LogManager.h"
#include "core/MqttSettings.h"
#include "core/ThemeManager.h"

#include <QAccessible>
#include <QCheckBox>
#include <QAbstractButton>
#include <QDialogButtonBox>
#include <QIcon>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTabWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>

#ifdef HAVE_KEYCHAIN
#include <qt6keychain/keychain.h>
#endif

namespace AetherSDR {

namespace {

constexpr int kMaxPublishButtons = 12;

// Text-field padding, and the 1 px border the ModemChrome sheet draws round
// every field. The port field's editor takes their sum as its text inset.
constexpr int kFieldPadV = 5;
constexpr int kFieldPadH = 10;
constexpr int kFieldBorder = 1;

// What the shared canon dialog sheet (ModemChrome, as the AetherRX and AetherTX
// Settings dialogs wear it) leaves out: tabs and group boxes as SpotHub's;
// fields and buttons sized for a form of several rows; the port field's font,
// to match the text fields beside it; the table's cell editor, which would
// otherwise take the field padding and clip its own text; and the fields'
// right-click menus, children of the fields that the sheet's transparent
// rule would otherwise leave with no panel.
constexpr const char* kMqttCanonRules = R"(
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
QTabBar::tab:hover {
    color: {{color.canon.ink}};
}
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
QLineEdit,
QSpinBox {
    padding: %1px %2px;
}
QPushButton {
    padding: 6px 14px;
}
QSpinBox {
    font-family: "SF Mono", "Menlo", "Consolas", monospace;
    font-size: 13px;
}
QTableWidget QLineEdit {
    border-radius: 0px;
    padding: 0px 6px;
}
QMenu {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.raised}};
    border: 1px solid {{color.canon.lineHi}};
}
QMenu::item {
    padding: 4px 18px;
}
QMenu::item:selected {
    color: {{color.canon.keyOnInk|color.canon.onAccent}};
    background: {{color.canon.tabOn|color.canon.cyan}};
}
QMenu::item:disabled {
    color: {{color.control.unavailable}};
}
QMenu::separator {
    height: 1px;
    margin: 4px 8px;
    background: {{color.canon.line}};
}
)";

QTableWidgetItem* textItem(const QString& text = {})
{
    return new QTableWidgetItem(text);
}

QTableWidgetItem* checkItem(bool checked)
{
    auto* item = new QTableWidgetItem;
    item->setFlags((item->flags() | Qt::ItemIsUserCheckable) & ~Qt::ItemIsEditable);
    item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
    return item;
}

QList<int> selectedRowsDescending(QTableWidget* table)
{
    QList<int> rows;
    if (!table)
        return rows;

    const QModelIndexList selected = table->selectionModel()->selectedRows();
    rows.reserve(selected.size());
    for (const QModelIndex& index : selected) {
        rows.append(index.row());
    }
    std::sort(rows.begin(), rows.end(), std::greater<int>());
    return rows;
}

} // namespace

MqttSettingsDialog::MqttSettingsDialog(QWidget* parent)
    : CanonWindow(tr("MQTT Settings"), parent)
{
    setObjectName(QStringLiteral("mqttSettingsDialog"));
    theme::setContainer(this, QStringLiteral("canon/mqttSettings"));
    // The canon header adds about 40 px to the old 620x520.
    setMinimumSize(620, 560);
    FramelessResizer::install(this);
    applyCanonSheet(bodyWidget(), [this] {
        return ModemChrome::styleSheet(ModemChrome::Scale::Dialog, ModemChrome::Look::Canon)
             + QString::fromLatin1(kMqttCanonRules).arg(kFieldPadV).arg(kFieldPadH)
             + canonSpinArrowRules()
             + canonItemCheckRules(QStringLiteral("QTableWidget"))
             + (GlassGround::active(this)
                    ? QStringLiteral("QMenu::item:selected { border: 1px solid {{color.canon.cyan}}; padding: 3px 17px; }")
                    : QString());
    });
    buildUi();
    loadSettings();
    loadPasswordFromKeychain();
}

void MqttSettingsDialog::buildUi()
{
    auto* root = new QVBoxLayout(bodyWidget());
    root->setContentsMargins(14, 12, 14, 14);
    root->setSpacing(8);
    root->addWidget(makeCanonHeader(tr("MQTT Settings")));

    auto* tabs = new QTabWidget;
    root->addWidget(tabs, 1);

    auto* brokerTab = new QWidget;
    auto* brokerLayout = new QVBoxLayout(brokerTab);
    auto* form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);

    m_hostEdit = new QLineEdit;
    m_hostEdit->setObjectName(QStringLiteral("mqttHost"));
    m_hostEdit->setAccessibleName(tr("MQTT broker host"));
    form->addRow(tr("Host:"), m_hostEdit);

    m_portSpin = new QSpinBox;
    m_portSpin->setRange(1, 65535);
    m_portSpin->setObjectName(QStringLiteral("mqttPort"));
    m_portSpin->setAccessibleName(tr("MQTT broker port"));
    form->addRow(tr("Port:"), m_portSpin);

    m_userEdit = new QLineEdit;
    m_userEdit->setObjectName(QStringLiteral("mqttUsername"));
    m_userEdit->setAccessibleName(tr("MQTT broker username"));
    form->addRow(tr("User:"), m_userEdit);

    m_passEdit = new QLineEdit;
    m_passEdit->setEchoMode(QLineEdit::Password);
    m_passEdit->setObjectName(QStringLiteral("mqttPassword"));
    m_passEdit->setAccessibleName(tr("MQTT broker password"));
    connect(m_passEdit, &QLineEdit::textChanged, this, [this] { m_passwordEdited = true; });
    form->addRow(tr("Password:"), m_passEdit);

    m_tlsCheck = new QCheckBox(tr("Use TLS"));
    m_tlsCheck->setObjectName(QStringLiteral("mqttUseTls"));
    form->addRow(tr("TLS:"), m_tlsCheck);

    auto* caRow = new QWidget;
    auto* caLayout = new QHBoxLayout(caRow);
    caLayout->setContentsMargins(0, 0, 0, 0);
    m_caFileEdit = new QLineEdit;
    m_caFileEdit->setPlaceholderText(tr("optional, blank = system CA bundle"));
    auto* browseCa = new QPushButton(tr("Browse..."));
    caLayout->addWidget(m_caFileEdit, 1);
    caLayout->addWidget(browseCa);
    form->addRow(tr("CA cert:"), caRow);

    brokerLayout->addLayout(form);
    m_plaintextWarning = new QLabel(brokerTab);
    m_plaintextWarning->setObjectName(QStringLiteral("mqttSettingsPlaintextWarning"));
    m_plaintextWarning->setWordWrap(true);
    ThemeManager::instance().applyStyleSheet(m_plaintextWarning,
        QStringLiteral("color: {{color.accent.warning}};"));
    m_plaintextWarning->hide();
    brokerLayout->addWidget(m_plaintextWarning);
    ModemChrome::insetSpinText(brokerTab, kFieldPadH + kFieldBorder);
    brokerLayout->addStretch();
    tabs->addTab(brokerTab, tr("Broker"));

    connect(m_tlsCheck, &QCheckBox::toggled, this, [this](bool checked) {
        if (checked && m_portSpin->value() == 1883) {
            m_portSpin->setValue(8883);
        } else if (!checked && m_portSpin->value() == 8883) {
            m_portSpin->setValue(1883);
        }
    });
    connect(m_tlsCheck, &QCheckBox::toggled, this, &MqttSettingsDialog::updatePlaintextWarning);
    connect(m_hostEdit, &QLineEdit::textChanged, this, &MqttSettingsDialog::updatePlaintextWarning);
    connect(m_userEdit, &QLineEdit::textChanged, this, &MqttSettingsDialog::updatePlaintextWarning);
    connect(m_passEdit, &QLineEdit::textChanged, this, &MqttSettingsDialog::updatePlaintextWarning);
    connect(browseCa, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Select MQTT CA Certificate"), m_caFileEdit->text());
        if (!path.isEmpty()) {
            m_caFileEdit->setText(path);
        }
    });

    auto* topicsTab = new QWidget;
    auto* topicsLayout = new QVBoxLayout(topicsTab);
    m_topicsTable = new QTableWidget(0, 2);
    m_topicsTable->setHorizontalHeaderLabels({tr("Topic"), tr("Display")});
    m_topicsTable->horizontalHeader()->setStretchLastSection(false);
    m_topicsTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_topicsTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_topicsTable->verticalHeader()->setVisible(false);
    m_topicsTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_topicsTable->setSelectionMode(QAbstractItemView::ExtendedSelection);
    topicsLayout->addWidget(m_topicsTable, 1);

    auto* topicControls = new QHBoxLayout;
    auto* addTopic = new QPushButton(tr("Add"));
    auto* removeTopic = new QPushButton(tr("Remove"));
    topicControls->addWidget(addTopic);
    topicControls->addWidget(removeTopic);
    topicControls->addStretch();
    topicsLayout->addLayout(topicControls);

    auto* internalGroup = new QGroupBox(tr("Internal AetherSDR Topics"));
    auto* internalLayout = new QVBoxLayout(internalGroup);
    for (const auto& def : internalMqttSubscribeTopicDefs()) {
        auto* cb = new QCheckBox(
            QStringLiteral("%1  —  %2").arg(def.topic, def.description));
        cb->setToolTip(def.topic);
        cb->setProperty("topic", def.topic);
        if (!def.gateable) {
            cb->setChecked(true);
            cb->setEnabled(false);
        }
        m_internalSubBoxes.append(cb);
        internalLayout->addWidget(cb);
    }
    topicsLayout->addWidget(internalGroup);
    tabs->addTab(topicsTab, tr("Subscriptions"));

    connect(addTopic, &QPushButton::clicked, this, [this] { addTopicRow(); });
    connect(removeTopic, &QPushButton::clicked,
            this, &MqttSettingsDialog::removeSelectedTopicRows);

    auto* buttonsTab = new QWidget;
    auto* buttonsLayout = new QVBoxLayout(buttonsTab);
    m_buttonsTable = new QTableWidget(0, 3);
    m_buttonsTable->setHorizontalHeaderLabels({tr("Label"), tr("Topic"), tr("Payload")});
    m_buttonsTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_buttonsTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_buttonsTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_buttonsTable->verticalHeader()->setVisible(false);
    m_buttonsTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_buttonsTable->setSelectionMode(QAbstractItemView::ExtendedSelection);
    buttonsLayout->addWidget(m_buttonsTable, 1);

    auto* buttonControls = new QHBoxLayout;
    m_addButtonRowBtn = new QPushButton(tr("Add"));
    auto* removeButton = new QPushButton(tr("Remove"));
    buttonControls->addWidget(m_addButtonRowBtn);
    buttonControls->addWidget(removeButton);
    buttonControls->addStretch();
    buttonsLayout->addLayout(buttonControls);

    auto* pubInternalGroup = new QGroupBox(tr("Internal AetherSDR Topics"));
    auto* pubInternalLayout = new QVBoxLayout(pubInternalGroup);
    for (const auto& def : internalMqttPublishTopicDefs()) {
        auto* cb = new QCheckBox(
            QStringLiteral("%1  —  %2").arg(def.topic, def.description));
        cb->setToolTip(def.topic);
        cb->setProperty("topic", def.topic);
        if (!def.gateable) {
            cb->setChecked(true);
            cb->setEnabled(false);
        }
        m_internalPubBoxes.append(cb);
        pubInternalLayout->addWidget(cb);
    }
    buttonsLayout->addWidget(pubInternalGroup);

    tabs->addTab(buttonsTab, tr("Publish Buttons"));

    connect(m_addButtonRowBtn, &QPushButton::clicked, this, [this] { addButtonRow(); });
    connect(removeButton, &QPushButton::clicked,
            this, &MqttSettingsDialog::removeSelectedButtonRows);

    auto* dialogButtons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Apply | QDialogButtonBox::Cancel);
    root->addWidget(dialogButtons);
    for (QAbstractButton* button : dialogButtons->buttons()) {
        const auto refreshIcon = [this, button, icon = button->icon()] {
            button->setIcon(GlassGround::active(this) ? QIcon() : icon);
        };
        refreshIcon();
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged, button, refreshIcon);
    }

    connect(dialogButtons, &QDialogButtonBox::accepted, this, [this] {
        saveSettings();
        accept();
    });
    connect(dialogButtons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(dialogButtons->button(QDialogButtonBox::Apply), &QPushButton::clicked,
            this, &MqttSettingsDialog::saveSettings);
}

void MqttSettingsDialog::updatePlaintextWarning()
{
    const bool sendsPassword = !m_userEdit->text().trimmed().isEmpty() && !m_passEdit->text().isEmpty();
    QString warning = mqttPlaintextPasswordWarning(m_hostEdit->text(), m_tlsCheck->isChecked(), sendsPassword);
#ifndef HAVE_MQTT_TLS
    if (m_tlsCheck->isChecked()) {
        warning = tr("MQTT TLS is unavailable in this build");
    }
#endif
    if (m_plaintextWarning->text() == warning) {
        return;
    }
    m_plaintextWarning->setText(warning);
    m_plaintextWarning->setVisible(!warning.isEmpty());
    m_tlsCheck->setAccessibleDescription(warning);
    if (m_plaintextWarning->isVisible() && QAccessible::isActive()) {
        QAccessibleAnnouncementEvent event(m_plaintextWarning, warning);
        QAccessible::updateAccessibility(&event);
    }
}

void MqttSettingsDialog::loadSettings()
{
    const MqttConnectionConfig config = loadMqttConnectionConfig();
    m_hostEdit->setText(config.host);
    m_portSpin->setValue(config.port);
    m_userEdit->setText(config.username);
    m_tlsCheck->setChecked(config.useTls);
    m_caFileEdit->setText(config.caFile);

    for (auto* cb : m_internalSubBoxes) {
        if (!cb->isEnabled()) continue;
        const QString topic = cb->property("topic").toString();
        if (!topic.isEmpty())
            cb->setChecked(isMqttTopicEnabled(topic));
    }

    for (auto* cb : m_internalPubBoxes) {
        if (!cb->isEnabled()) continue;
        const QString topic = cb->property("topic").toString();
        if (!topic.isEmpty())
            cb->setChecked(isMqttTopicEnabled(topic));
    }

    m_topicsTable->setRowCount(0);
    for (const MqttTopicDef& def : loadMqttTopicConfig()) {
        addTopicRow(def);
    }

    m_buttonsTable->setRowCount(0);
    for (const MqttButtonDef& def : loadMqttButtonConfig()) {
        addButtonRow(def);
    }
    updateButtonControls();
}

void MqttSettingsDialog::saveSettings()
{
    const MqttConnectionConfig config{
        m_hostEdit->text().trimmed(),
        static_cast<quint16>(m_portSpin->value()),
        m_userEdit->text().trimmed(),
        m_tlsCheck->isChecked(),
        m_caFileEdit->text().trimmed(),
    };
    saveMqttConnectionConfig(config);

    for (auto* cb : m_internalSubBoxes) {
        if (!cb->isEnabled()) continue;
        const QString topic = cb->property("topic").toString();
        if (!topic.isEmpty())
            setMqttTopicEnabled(topic, cb->isChecked());
    }

    for (auto* cb : m_internalPubBoxes) {
        if (!cb->isEnabled()) continue;
        const QString topic = cb->property("topic").toString();
        if (!topic.isEmpty())
            setMqttTopicEnabled(topic, cb->isChecked());
    }

    saveMqttTopicConfig(topicRows());
    saveMqttButtonConfig(buttonRows());
    AppSettings::instance().save();
    // Until the keychain read has filled the field, or the operator has
    // edited it, an empty field says nothing about the stored password.
    if (m_passwordEdited || (m_passwordLoaded && !m_passEdit->text().isEmpty())) {
        savePasswordToKeychain(m_passEdit->text());
        emit passwordSaved(m_passEdit->text());
    }
    emit settingsSaved();
}

void MqttSettingsDialog::addTopicRow(const MqttTopicDef& def)
{
    const int row = m_topicsTable->rowCount();
    m_topicsTable->insertRow(row);
    m_topicsTable->setItem(row, 0, textItem(def.topic));
    m_topicsTable->setItem(row, 1, checkItem(def.displayOnPan));
}

void MqttSettingsDialog::removeSelectedTopicRows()
{
    for (const int row : selectedRowsDescending(m_topicsTable)) {
        m_topicsTable->removeRow(row);
    }
}

QVector<MqttTopicDef> MqttSettingsDialog::topicRows() const
{
    QVector<MqttTopicDef> topics;
    topics.reserve(m_topicsTable->rowCount());
    for (int row = 0; row < m_topicsTable->rowCount(); ++row) {
        QTableWidgetItem* topicItem = m_topicsTable->item(row, 0);
        QTableWidgetItem* displayItem = m_topicsTable->item(row, 1);
        const QString topic = topicItem ? topicItem->text().trimmed() : QString();
        if (!topic.isEmpty()) {
            topics.append({topic, displayItem && displayItem->checkState() == Qt::Checked});
        }
    }
    return topics;
}

void MqttSettingsDialog::addButtonRow(const MqttButtonDef& def)
{
    if (m_buttonsTable->rowCount() >= kMaxPublishButtons) {
        updateButtonControls();
        return;
    }

    const int row = m_buttonsTable->rowCount();
    m_buttonsTable->insertRow(row);
    m_buttonsTable->setItem(row, 0, textItem(def.label));
    m_buttonsTable->setItem(row, 1, textItem(def.topic));
    m_buttonsTable->setItem(row, 2, textItem(def.payload));
    updateButtonControls();
}

void MqttSettingsDialog::removeSelectedButtonRows()
{
    for (const int row : selectedRowsDescending(m_buttonsTable)) {
        m_buttonsTable->removeRow(row);
    }
    updateButtonControls();
}

QVector<MqttButtonDef> MqttSettingsDialog::buttonRows() const
{
    QVector<MqttButtonDef> buttons;
    buttons.reserve(m_buttonsTable->rowCount());
    for (int row = 0; row < m_buttonsTable->rowCount(); ++row) {
        QTableWidgetItem* labelItem = m_buttonsTable->item(row, 0);
        QTableWidgetItem* topicItem = m_buttonsTable->item(row, 1);
        QTableWidgetItem* payloadItem = m_buttonsTable->item(row, 2);
        MqttButtonDef def{
            labelItem ? labelItem->text().trimmed() : QString(),
            topicItem ? topicItem->text().trimmed() : QString(),
            payloadItem ? payloadItem->text() : QString(),
        };
        if (!def.label.isEmpty() || !def.topic.isEmpty() || !def.payload.isEmpty()) {
            buttons.append(def);
        }
    }
    return buttons;
}

void MqttSettingsDialog::updateButtonControls()
{
    if (m_addButtonRowBtn) {
        m_addButtonRowBtn->setEnabled(m_buttonsTable->rowCount() < kMaxPublishButtons);
    }
}

// ── Keychain-backed password persistence (GHSA-mmqp-cm4w-cvpp) ──────────────

void MqttSettingsDialog::loadPasswordFromKeychain()
{
#ifdef HAVE_KEYCHAIN
    auto& settings = AppSettings::instance();
    // A password diverted by the XML import (RFC #4603) normally reaches the
    // keychain during the import; the session vault covers a failed write.
    const QString legacy = settings.takeSessionCredential(mqttKeychainKey());
    if (!legacy.isEmpty()) {
        settings.setSessionCredential(mqttKeychainKey(), legacy);
        m_passEdit->setText(legacy);
        m_passwordLoaded = true;
        auto* job = new QKeychain::WritePasswordJob(mqttKeychainService());
        job->setAutoDelete(true);
        job->setInsecureFallback(false);
        job->setKey(mqttKeychainKey());
        job->setTextData(legacy);
        connect(job, &QKeychain::Job::finished, this, [](QKeychain::Job* j) {
            if (j->error() != QKeychain::NoError) {
                qCWarning(lcMqtt) << "MqttSettingsDialog: keychain migration write failed:"
                                  << j->errorString()
                                  << "— password retained for this session";
                return;
            }
            qCInfo(lcMqtt) << "MqttSettingsDialog: migrated MQTT password to keychain";
        });
        job->start();
        return;
    }

    auto* job = new QKeychain::ReadPasswordJob(mqttKeychainService());
    job->setAutoDelete(true);
    job->setKey(mqttKeychainKey());
    connect(job, &QKeychain::Job::finished, this, [this](QKeychain::Job* j) {
        if (!m_passEdit)
            return;
        if (j->error() == QKeychain::NoError) {
            // A password the operator already typed is never replaced.
            if (!m_passwordEdited) {
                auto* read = static_cast<QKeychain::ReadPasswordJob*>(j);
                m_passEdit->setText(read->textData());
                m_passwordEdited = false;
            }
            m_passwordLoaded = true;
        } else if (j->error() == QKeychain::EntryNotFound) {
            m_passwordLoaded = true;
        } else {
            // The field still says nothing about the stored password, so
            // Save leaves it alone unless the operator edits the field.
            qCWarning(lcMqtt) << "MqttSettingsDialog: keychain read failed:"
                              << j->errorString();
        }
    });
    job->start();
#else
    // No keychain: session-only (RFC #4603 — credentials never persist in the
    // settings store). take + set keeps it available for later dialog opens.
    auto& settings = AppSettings::instance();
    const QString legacy = settings.takeSessionCredential(mqttKeychainKey());
    if (!legacy.isEmpty()) {
        settings.setSessionCredential(mqttKeychainKey(), legacy);
        qCWarning(lcMqtt) << "MqttSettingsDialog: HAVE_KEYCHAIN not set - MQTT "
                             "password is session-only";
        m_passEdit->setText(legacy);
    }
    m_passwordLoaded = true;
#endif
}

void MqttSettingsDialog::savePasswordToKeychain(const QString& password)
{
    AppSettings::instance().setSessionCredential(mqttKeychainKey(), password);
#ifdef HAVE_KEYCHAIN
    if (password.isEmpty()) {
        auto* job = new QKeychain::DeletePasswordJob(mqttKeychainService());
        job->setAutoDelete(true);
        job->setKey(mqttKeychainKey());
        connect(job, &QKeychain::Job::finished, this, [](QKeychain::Job* j) {
            if (j->error() != QKeychain::NoError
                && j->error() != QKeychain::EntryNotFound) {
                qCWarning(lcMqtt) << "MqttSettingsDialog: keychain delete failed:"
                                  << j->errorString();
            }
        });
        job->start();
        return;
    }

    auto* job = new QKeychain::WritePasswordJob(mqttKeychainService());
    job->setAutoDelete(true);
    job->setInsecureFallback(false);
    job->setKey(mqttKeychainKey());
    job->setTextData(password);
    connect(job, &QKeychain::Job::finished, this, [](QKeychain::Job* j) {
        if (j->error() != QKeychain::NoError) {
            qCWarning(lcMqtt) << "MqttSettingsDialog: keychain save failed:"
                              << j->errorString();
        }
    });
    job->start();
#else
    qCWarning(lcMqtt) << "MqttSettingsDialog: HAVE_KEYCHAIN not set - MQTT "
                         "password is session-only and must be re-entered "
                         "next launch";
#endif
}

} // namespace AetherSDR
