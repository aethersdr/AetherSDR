#include "MqttApplet.h"

#include "core/AppSettings.h"
#include "core/LogManager.h"
#include "core/MqttAntennaAlias.h"
#include "core/MqttClient.h"

#include <QAccessible>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLayoutItem>
#include <QPushButton>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QVBoxLayout>
#include "core/ThemeManager.h"

#ifdef HAVE_KEYCHAIN
#include <qt6keychain/keychain.h>
#endif

namespace AetherSDR {

static const QString kBtnOff =
    "QPushButton { background: {{color.tile.key|#1a2a3a}}; color: {{color.tile.muted|#8090a0}}; "
    "border: 1px solid {{color.tile.keyEdge|#205070}}; padding: 2px 8px; border-radius: {{sizing.key.radius|3}}px; font-weight: {{style.keyWeight|400}}; font-size: 10px; }";
static const QString kBtnOn =
    "QPushButton { background: {{color.tile.on|#00b4d8}}; color: {{color.tile.onInk|#0f0f1a}}; font-weight: bold; "
    "border: 1px solid {{color.tile.onEdge|#008ba8}}; padding: 2px 8px; border-radius: {{sizing.key.radius|3}}px; font-size: 10px; }";
static const QString kPubBtn =
    "QPushButton { background: {{color.tile.key|#1a2a3a}}; color: {{color.tile.keyInk|#c8d8e8}}; "
    "border: 1px solid {{color.tile.keyEdge|#306080}}; padding: 4px 6px; border-radius: {{sizing.key.radius|3}}px; font-weight: {{style.keyWeight|400}}; font-size: 10px; }"
    "QPushButton:hover { background: {{color.tile.keyHover|#203850}}; }"
    "QPushButton:pressed { background: {{color.tile.on|#00b4d8}}; color: {{color.tile.onInk|#0f0f1a}}; }";

MqttApplet::MqttApplet(QWidget* parent)
    : QWidget(parent)
{
    theme::setContainer(this, QStringLiteral("applet/mqtt"));
    refreshSettings();
    buildUI();
    migrateLegacyPasswordIfPresent();
}

void MqttApplet::buildUI()
{
    auto* vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(4, 4, 4, 4);
    vbox->setSpacing(5);

    auto* headerRow = new QHBoxLayout;
    auto* header = new QLabel("MQTT");
    AetherSDR::ThemeManager::instance().applyStyleSheet(header, "QLabel { color: {{color.text.primary}}; font-size: 11px; font-weight: bold; }");
    headerRow->addWidget(header);
    headerRow->addStretch();

    auto* settingsBtn = new QPushButton("Settings...");
    settingsBtn->setFixedHeight(18);
    AetherSDR::ThemeManager::instance().applyStyleSheet(settingsBtn, "QPushButton { background: transparent; color: {{color.tile.keyInk|color.text.secondary}}; "
        "border: none; font-size: 9px; padding: 0 4px; }"
        "QPushButton:hover { color: {{color.tile.keyInk|color.text.primary}}; }");
    headerRow->addWidget(settingsBtn);
    vbox->addLayout(headerRow);

    connect(settingsBtn, &QPushButton::clicked, this, &MqttApplet::settingsRequested);

    auto* note = new QLabel("Antenna alias topics are subscribed automatically.");
    note->setWordWrap(true);
    AetherSDR::ThemeManager::instance().applyStyleSheet(note, "QLabel { color: {{color.text.secondary}}; font-size: 10px; background: transparent; }");
    vbox->addWidget(note);

    auto* ctrlRow = new QHBoxLayout;
    ctrlRow->setSpacing(4);
    m_enableBtn = new QPushButton("Off");
    m_enableBtn->setFixedWidth(36);
    ThemeManager::instance().applyStyleSheet(m_enableBtn, kBtnOff);
    ctrlRow->addWidget(m_enableBtn);

    m_statusLabel = new QLabel("Disconnected");
    m_statusLabel->setObjectName(QStringLiteral("mqttConnectionStatus"));
    // Broker error text is unbounded, and an unwrapped QLabel's minimum width
    // is its full single line — which would propagate out and become the whole
    // rail's minimum. Ignored lets the row shrink; wrapping grows the height.
    m_statusLabel->setWordWrap(true);
    m_statusLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_statusLabel, "QLabel { color: {{color.text.secondary}}; font-size: 10px; }");
    ctrlRow->addWidget(m_statusLabel, 1);
    vbox->addLayout(ctrlRow);
    m_plaintextWarning = new QLabel(this);
    m_plaintextWarning->setObjectName(QStringLiteral("mqttAppletPlaintextWarning"));
    m_plaintextWarning->setWordWrap(true);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_plaintextWarning,
        QStringLiteral("color: {{color.accent.warning}};"));
    m_plaintextWarning->hide();
    vbox->addWidget(m_plaintextWarning);

    auto* pubLbl = new QLabel("Publish");
    AetherSDR::ThemeManager::instance().applyStyleSheet(pubLbl, "QLabel { color: {{color.text.secondary}}; font-size: 10px; font-weight: bold; }");
    vbox->addWidget(pubLbl);

    auto* btnContainer = new QWidget;
    m_buttonGrid = new QGridLayout(btnContainer);
    m_buttonGrid->setContentsMargins(0, 0, 0, 0);
    m_buttonGrid->setSpacing(2);
    vbox->addWidget(btnContainer);
    rebuildButtons();

    m_messageLog = new QTextEdit;
    m_messageLog->setReadOnly(true);
    m_messageLog->setMaximumHeight(95);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_messageLog, "QTextEdit { background: {{color.background.0}}; color: {{color.text.primary}}; border: 1px solid {{color.background.1}}; "
        "font-size: 10px; font-family: monospace; }");
    vbox->addWidget(m_messageLog);

    connect(m_enableBtn, &QPushButton::clicked, this, [this] {
        const bool wasOn = m_enableBtn->text() == QLatin1String("On");
        if (wasOn) {
            saveMqttConnectionEnabled(false);
            m_restoreConnectPending = false;
            emit disconnectRequested();
            showEnabled(false);
            return;
        }

        saveMqttConnectionEnabled(true);
        if (!m_passwordLoaded) {
            m_restoreConnectPending = true;
            showEnabled(true);
            updateStatus("Waiting for keychain", false);
            loadPasswordFromKeychain();
            return;
        }
        requestConnectFromSettings();
    });
    connect(this, &MqttApplet::disconnectRequested, this, [this] {
        updatePlaintextWarning({});
    });
}

void MqttApplet::showEnabled(bool on)
{
    if (!m_enableBtn) {
        return;
    }
    m_enableBtn->setText(on ? QStringLiteral("On") : QStringLiteral("Off"));
    ThemeManager::instance().applyStyleSheet(m_enableBtn, on ? kBtnOn : kBtnOff);
}

void MqttApplet::setMqttClient(MqttClient* client)
{
    m_client = client;
    if (!client) return;

    connect(client, &MqttClient::connected, this, [this] {
        updateStatus("Connected", true);
    });
    connect(client, &MqttClient::disconnected, this, [this] {
        updateStatus("Disconnected", false);
        showEnabled(false);
        emit displayCleared();
    });
    // A synchronous connection refusal must replace the pending status.
    connect(client, &MqttClient::connectionError, this, [this](const QString& err) {
        updateStatus(err, false);
    }, Qt::QueuedConnection);
    connect(client, &MqttClient::messageReceived,  this, &MqttApplet::onMessageReceived);
    connect(client, &MqttClient::messagePublished, this, [this](const QString& topic, const QByteArray& payload) {
        QString shortTopic = topic.section('/', -1);
        if (shortTopic.isEmpty()) shortTopic = topic;
        appendMessageLog(QStringLiteral("TX %1: %2").arg(shortTopic, QString::fromUtf8(payload).left(80)));
    });
}

void MqttApplet::appendMessageLog(const QString& line)
{
    m_messageLog->append(line);
    QTextDocument* doc = m_messageLog->document();
    while (doc->blockCount() > 50) {
        QTextCursor cursor(doc->begin());
        cursor.select(QTextCursor::BlockUnderCursor);
        cursor.removeSelectedText();
        cursor.deleteChar();
    }
}

void MqttApplet::refreshSettings()
{
    m_topicDefs = loadMqttTopicConfig();
    m_buttonDefs = loadMqttButtonConfig();
    if (m_buttonGrid) {
        rebuildButtons();
    }
}

void MqttApplet::setCachedPassword(const QString& password)
{
    m_password = password;
    m_passwordLoaded = true;
    m_passwordLoadInFlight = false;
}

void MqttApplet::restoreConnectionState()
{
    if (!mqttConnectionEnabled()) {
        return;
    }

    if (!m_passwordLoaded) {
        m_restoreConnectPending = true;
        showEnabled(true);
        updateStatus("Waiting for keychain", false);
        loadPasswordFromKeychain();
        return;
    }

    requestConnectFromSettings();
}

void MqttApplet::updateStatus(const QString& text, bool ok)
{
    m_statusLabel->setText(text);
    // The label wraps into a narrow column, so keep the full broker message
    // reachable on hover.
    m_statusLabel->setToolTip(text);
    ThemeManager::instance().applyStyleSheet(m_statusLabel,
        ok ? "QLabel { color: #00c040; font-size: 10px; }"
           : "QLabel { color: {{color.tile.inkSoft|#8aa8c0}}; font-size: 10px; }");
}

void MqttApplet::updatePlaintextWarning(const QString& warning)
{
    if (m_plaintextWarning->text() == warning) {
        return;
    }
    m_plaintextWarning->setText(warning);
    m_plaintextWarning->setVisible(!warning.isEmpty());
    m_enableBtn->setAccessibleDescription(warning);
    if (m_plaintextWarning->isVisible() && QAccessible::isActive()) {
        QAccessibleAnnouncementEvent event(m_plaintextWarning, warning);
        QAccessible::updateAccessibility(&event);
    }
}

void MqttApplet::onMessageReceived(const QString& topic, const QByteArray& payload)
{
    QString shortTopic = topic.section('/', -1);
    if (shortTopic.isEmpty()) { shortTopic = topic; }
    const QString value = QString::fromUtf8(payload).left(80);

    appendMessageLog(QStringLiteral("%1: %2").arg(shortTopic, value));

    for (const auto& update : parseMqttAntennaAliasMessage(topic, payload)) {
        emit antennaAliasRequested(update.token, update.alias);
    }

    // Update panadapter overlay for display-enabled user topics only.
    for (const MqttTopicDef& td : m_topicDefs) {
        if (td.displayOnPan && td.topic == topic) {
            emit displayValueChanged(shortTopic, value);
            break;
        }
    }
}

void MqttApplet::rebuildButtons()
{
    QLayoutItem* item = nullptr;
    while ((item = m_buttonGrid->takeAt(0)) != nullptr) {
        delete item->widget();
        delete item;
    }
    m_buttons.clear();

    for (int i = 0; i < m_buttonDefs.size(); ++i) {
        auto* btn = new QPushButton(m_buttonDefs[i].label);
        ThemeManager::instance().applyStyleSheet(btn, kPubBtn);
        btn->setToolTip(QString("%1 -> %2")
                            .arg(m_buttonDefs[i].topic, m_buttonDefs[i].payload));
        connect(btn, &QPushButton::clicked, this, [this, i] {
            if (m_client && m_client->isConnected()) {
                m_client->publish(m_buttonDefs[i].topic,
                                  m_buttonDefs[i].payload.toUtf8());
            }
        });
        m_buttons.append(btn);
        m_buttonGrid->addWidget(btn, i / 3, i % 3);
    }
}

void MqttApplet::requestConnectFromSettings()
{
    refreshSettings();
    const MqttConnectionConfig config = loadMqttConnectionConfig();
    updatePlaintextWarning(mqttPlaintextPasswordWarning(
        config.host, config.useTls, !config.username.isEmpty() && !m_password.isEmpty()));

    emit connectRequested(config.host,
                          config.port,
                          config.username,
                          m_password,
                          mqttUserSubscriptionTopics(m_topicDefs),
                          config.useTls,
                          config.caFile);

    showEnabled(true);
    updateStatus("Connecting", false);
}

void MqttApplet::finishPasswordLoad(bool loaded)
{
    m_passwordLoadInFlight = false;
    m_passwordLoaded = loaded;
    if (!m_restoreConnectPending) {
        return;
    }

    m_restoreConnectPending = false;
    requestConnectFromSettings();
}

// ── Keychain-backed password persistence (GHSA-mmqp-cm4w-cvpp) ──────────────

bool MqttApplet::migrateLegacyPasswordIfPresent()
{
    auto& settings = AppSettings::instance();
    // A password diverted by the XML import (RFC #4603) normally reaches the
    // keychain during the import; the session vault covers a failed write.
    const QString legacy = settings.takeSessionCredential(mqttKeychainKey());
    if (legacy.isEmpty()) {
        return false;
    }

    settings.setSessionCredential(mqttKeychainKey(), legacy);
    m_password = legacy;
#ifdef HAVE_KEYCHAIN
    finishPasswordLoad();
    auto* job = new QKeychain::WritePasswordJob(mqttKeychainService());
    job->setAutoDelete(true);
    job->setInsecureFallback(false);
    job->setKey(mqttKeychainKey());
    job->setTextData(legacy);
    connect(job, &QKeychain::Job::finished, this, [](QKeychain::Job* j) {
        if (j->error() != QKeychain::NoError) {
            qCWarning(lcMqtt) << "MqttApplet: keychain migration write failed:"
                              << j->errorString()
                              << "— password retained for this session";
            return;
        }
        qCInfo(lcMqtt) << "MqttApplet: migrated MQTT password to keychain";
    });
    job->start();
#else
    qCWarning(lcMqtt) << "MqttApplet: HAVE_KEYCHAIN not set - MQTT password "
                         "is session-only";
    finishPasswordLoad();
#endif
    return true;
}

void MqttApplet::loadPasswordFromKeychain()
{
    if (m_passwordLoaded || m_passwordLoadInFlight) {
        return;
    }
    if (migrateLegacyPasswordIfPresent()) {
        return;
    }
#ifdef HAVE_KEYCHAIN
    m_passwordLoadInFlight = true;
    auto* job = new QKeychain::ReadPasswordJob(mqttKeychainService());
    job->setAutoDelete(true);
    job->setKey(mqttKeychainKey());
    connect(job, &QKeychain::Job::finished, this, [this](QKeychain::Job* j) {
        // setCachedPassword() clears the in-flight flag: a password the
        // operator just saved wins over this older read, whatever its result.
        if (!m_passwordLoadInFlight) {
            finishPasswordLoad();
            return;
        }
        if (j->error() == QKeychain::NoError) {
            auto* read = static_cast<QKeychain::ReadPasswordJob*>(j);
            m_password = read->textData();
        } else if (j->error() != QKeychain::EntryNotFound) {
            qCWarning(lcMqtt) << "MqttApplet: keychain read failed:" << j->errorString();
            // Without a User the password is never sent (MqttClient), so an
            // unauthenticated broker still connects.
            if (loadMqttConnectionConfig().username.isEmpty()) {
                // Retry the read on the next enable if a User is added.
                finishPasswordLoad(false);
                return;
            }
            // With a User, the keychain could not be read, which is not "no
            // password stored": never connect with an empty password. MQTT
            // stays enabled in settings, so the next launch retries, and the
            // password stays unloaded, so Enable reads again.
            m_passwordLoadInFlight = false;
            m_restoreConnectPending = false;
            showEnabled(false);
            updateStatus("Keychain unavailable: password not loaded", false);
            return;
        }
        finishPasswordLoad();
    });
    job->start();
#else
    finishPasswordLoad();
#endif
}

} // namespace AetherSDR
