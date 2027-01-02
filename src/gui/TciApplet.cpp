#include "TciApplet.h"
#include "SliceLabel.h"
#include "core/ThemeManager.h"

#ifdef HAVE_WEBSOCKETS
#include "MeterSlider.h"
#include "ControlAvailabilityRegistry.h"
#include "CanonIndicators.h"
#include "core/AppSettings.h"
#include "core/TciServer.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QCheckBox>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QLineEdit>
#include <QMenu>
#include <QActionGroup>
#include <algorithm>
#include <cmath>
#endif

namespace AetherSDR {

#ifdef HAVE_WEBSOCKETS

namespace {

constexpr const char* kSectionStyle =
    "QWidget { background: transparent; }"
    "QLabel { color: {{color.tile.muted|#8090a0}}; font-size: 11px; }"
    "QPushButton { background: {{color.tile.key|#1a2a3a}}; border: 1px solid {{color.tile.keyEdge|#205070}};"
    "  border-radius: {{sizing.key.radius|3}}px; padding: 2px 8px; font-size: 11px; font-weight: bold; color: {{color.tile.keyInk|#c8d8e8}}; }"
    "QPushButton:hover { background: {{color.tile.keyHover|#204060}}; }";

const QString kGreenToggle =
    "QPushButton { background: {{color.tile.key|#1a2a3a}}; border: 1px solid {{color.tile.keyEdge|#205070}}; border-radius: {{sizing.key.radius|3}}px;"
    " color: {{color.tile.keyInk|#c8d8e8}}; font-size: 11px; font-weight: bold; padding: 2px 8px; }"
    "QPushButton:hover { background: {{color.tile.keyHover|#204060}}; }"
    "QPushButton:checked { background: {{color.tile.good|#006040}}; color: {{color.tile.goodInk|#00ff88}}; border: 1px solid {{color.tile.goodEdge|#00a060}}; }";

constexpr const char* kDimLabel =
    "QLabel { color: {{color.tile.muted|#8090a0}}; font-size: 11px; }";

constexpr const char* kInsetStyle =
    "QLineEdit { font-size: 10px; background: {{color.tile.well|#0a0a18}}; border: 1px solid {{color.tile.line|#1e2e3e}};"
    " border-radius: 3px; padding: 0px 2px; color: {{color.tile.ink|#c8d8e8}}; }";

const QString kStatusLabel = "QLabel { color: {{color.tile.off|#506070}}; font-size: 11px; }";

} // namespace

#endif // HAVE_WEBSOCKETS

TciApplet::TciApplet(QWidget* parent) : QWidget(parent)
{
    theme::setContainer(this, QStringLiteral("applet/tci"));
#ifdef HAVE_WEBSOCKETS
    buildUI();
    hide();  // hidden by default
#else
    (void)parent;
#endif
}

#ifdef HAVE_WEBSOCKETS

void TciApplet::buildUI()
{
    ThemeManager::instance().applyStyleSheet(this, kSectionStyle);

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto& settings = AppSettings::instance();

    // RX channel meter/sliders (TCI RX1-RX4)
    for (int i = 0; i < kChannels; ++i) {
        auto* row = new QHBoxLayout;
        row->setContentsMargins(4, 1, 4, 1);
        row->setSpacing(4);
        auto* chLabel = new QLabel(QString("RX%1:").arg(i + 1));
        ThemeManager::instance().applyStyleSheet(chLabel, kDimLabel);
        chLabel->setFixedWidth(40);
        row->addWidget(chLabel);

        m_rxStatus[i] = new QLabel(QStringLiteral("\u2014"));
        ThemeManager::instance().applyStyleSheet(m_rxStatus[i], kStatusLabel);
        m_rxStatus[i]->setFixedWidth(40);
        m_rxStatus[i]->setTextFormat(Qt::RichText);  // slice letter may be HTML (#2606)
        row->addWidget(m_rxStatus[i]);

        m_rxMeter[i] = new MeterSlider;
        m_rxMeter[i]->setAccessibleName(tr("TCI RX %1 gain").arg(i + 1));
        m_rxMeter[i]->setAccessibleDescription(tr("Receive attenuation from 0 to 100 percent; meter shows output from -60 to 0 dBFS RMS"));
        m_rxMeter[i]->setToolTip(tr("RX gain: 0-100% (100% is unity)\nMeter: -60 to 0 dBFS RMS"));
        m_rxMeter[i]->setLogarithmicLevelEnabled(true);
        {
            auto key = QStringLiteral("TciRxGain%1").arg(i + 1);
            float saved = settings.value(key, "0.5").toString().toFloat();
            m_rxMeter[i]->setGain(std::isfinite(saved) ? std::clamp(saved, 0.0f, 1.0f) : 0.5f);
        }
        connect(m_rxMeter[i], &MeterSlider::gainChanged, this, [this, i](float g) {
            auto& ss = AppSettings::instance();
            ss.setValue(QStringLiteral("TciRxGain%1").arg(i + 1), QString::number(g, 'f', 2));
            ss.save();
            emit tciRxGainChanged(i + 1, g);
        });
        row->addWidget(m_rxMeter[i], 1);

        // Wrap each row in a container widget so setMaxDaxChannels() can hide
        // whole rows on radios with fewer than kChannels slices (#4854 review).
        m_rxRow[i] = new QWidget;
        m_rxRow[i]->setLayout(row);
        outer->addWidget(m_rxRow[i]);
    }

    // TX meter/slider
    {
        auto* row = new QHBoxLayout;
        row->setContentsMargins(4, 1, 4, 1);
        row->setSpacing(4);
        auto* txLabel = new QLabel("TX:");
        ThemeManager::instance().applyStyleSheet(txLabel, kDimLabel);
        txLabel->setFixedWidth(40);
        row->addWidget(txLabel);

        m_txStatus = new QLabel(QStringLiteral("\u2014"));
        ThemeManager::instance().applyStyleSheet(m_txStatus, kStatusLabel);
        m_txStatus->setFixedWidth(40);
        m_txStatus->setTextFormat(Qt::RichText);  // slice letter may be HTML (#2606)
        row->addWidget(m_txStatus);

        m_txMeter = new MeterSlider;
        m_txMeter->setAccessibleName(tr("TCI TX gain"));
        {
            // TciServer owns TciTxGain persistence (with DaxTxGain migration
            // on first read).  Mirror that stored value here for the slider
            // display so UI reflects server state without racing the migration.
            float saved = settings.value("TciTxGain", "0.5").toString().toFloat();
            m_txMeter->setGain(std::clamp(saved, 0.0f, 1.0f));
        }
        connect(m_txMeter, &MeterSlider::gainChanged, this, [this](float g) {
            // TciServer::setTxGain() persists TciTxGain internally.
            emit tciTxGainChanged(g);
        });

        // Right-click on the TX slider → overflow-mode picker.  Lets users
        // choose how out-of-range (>1.0) samples from TCI clients are
        // handled before the radio sees them.  Default Clip preserves the
        // legacy defensive limiter; NaNGuard / Measure are progressively
        // less destructive for digital-mode tone fidelity.
        m_txMeter->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(m_txMeter, &QWidget::customContextMenuRequested,
                this, [this](const QPoint& pos) {
            int saved = AppSettings::instance()
                          .value("TciTxOverflowMode", "0").toString().toInt();
            saved = std::clamp(saved, 0, 2);

            QMenu menu(this);
            menu.setTitle("TX overflow handling");
            // Every entry below carries the explanation of what its overflow
            // mode does to the samples; without the opt-in Qt renders none of
            // them (#5546).
            menu.setToolTipsVisible(true);
            auto* group = new QActionGroup(&menu);
            group->setExclusive(true);

            struct Item { int mode; const char* label; const char* tip; };
            const Item items[] = {
                { 0, "Clip (saturating ±1.0)",
                  "Hard-clamp overshoots to ±1.0.  Defensive default; "
                  "introduces harmonics on overshoot but protects downstream "
                  "int16 conversion." },
                { 1, "NaN guard (zero NaN/Inf only)",
                  "Pass samples through bit-exact; only zero pathological "
                  "NaN/Inf values.  Preserves digital-mode tone fidelity; "
                  "out-of-range floats reach the radio." },
                { 2, "Measure only (true bypass)",
                  "Never mutate samples.  Count overshoots for telemetry; "
                  "the downstream int16 conversion still clamps in the "
                  "radio-native DAX route." },
            };

            for (const auto& it : items) {
                auto* act = menu.addAction(QString::fromUtf8(it.label));
                act->setToolTip(QString::fromUtf8(it.tip));
                act->setCheckable(true);
                act->setChecked(it.mode == saved);
                act->setData(it.mode);
                group->addAction(act);
            }

            connect(&menu, &QMenu::triggered, this, [this](QAction* act) {
                if (!act) return;
                emit tciTxOverflowModeChanged(act->data().toInt());
            });

            menu.exec(m_txMeter->mapToGlobal(pos));
        });

        row->addWidget(m_txMeter, 1);

        outer->addLayout(row);
    }

    auto* lineOutRow = new QHBoxLayout;
    lineOutRow->setContentsMargins(4, 2, 4, 2);
    m_lineOutIncludeTx = new QCheckBox(tr("Include TX (Line Out)"), this);
    m_lineOutIncludeTx->setObjectName(QStringLiteral("tciLineOutIncludeTx"));
    m_lineOutIncludeTx->setAccessibleName(tr("TCI Include TX (Line Out)"));
    m_lineOutIncludeTx->setAccessibleDescription(tr(
        "Include TX monitor audio present in the radio speaker mix in Line Out. "
        "Does not enable MON or add a separate transmit feed. When off, Line Out is silent "
        "during radio transmit, including simultaneous receive audio."));
    m_lineOutIncludeTx->setToolTip(m_lineOutIncludeTx->accessibleDescription());
    m_lineOutIncludeTx->setEnabled(false);
    applyCanonSheet(m_lineOutIncludeTx, [] {
        return QStringLiteral("QCheckBox { color: {{color.canon.inkSoft}}; font-size: 11px; }")
            + canonIndicatorRules();
    });
    lineOutRow->addWidget(m_lineOutIncludeTx);
    lineOutRow->addStretch();
    outer->addLayout(lineOutRow);
    connect(m_lineOutIncludeTx, &QCheckBox::toggled, this, [this](bool enabled) {
        if (m_tciServer) { m_tciServer->setLineOutIncludeTx(enabled); }
    });
    auto* lineOutConsentRow = new QHBoxLayout;
    lineOutConsentRow->setContentsMargins(4, 1, 4, 2);
    m_lineOutPcAudioOffConsent = new QCheckBox(
        tr("Line Out (PC Audio off)\n(mutes radio outputs)"), this);
    m_lineOutPcAudioOffConsent->setObjectName(QStringLiteral("tciLineOutPcAudioOffConsent"));
    m_lineOutPcAudioOffConsent->setAccessibleName(
        tr("Allow Line Out with PC Audio off; mutes radio outputs"));
    m_lineOutPcAudioOffConsent->setAccessibleDescription(tr(
        "When PC Audio is off, Line Out is silent by default. When enabled, Line Out keeps "
        "the radio audio stream open and mutes the radio speaker, headphone and line-out "
        "outputs while a TCI client is recording. Does not enable MON or include TX audio. "
        "Off by default."));
    m_lineOutPcAudioOffConsent->setToolTip(m_lineOutPcAudioOffConsent->accessibleDescription());
    m_lineOutPcAudioOffConsent->setEnabled(false);
    applyCanonSheet(m_lineOutPcAudioOffConsent, [] {
        return QStringLiteral("QCheckBox { color: {{color.canon.inkSoft}}; font-size: 11px; }")
            + canonIndicatorRules();
    });
    lineOutConsentRow->addWidget(m_lineOutPcAudioOffConsent);
    lineOutConsentRow->addStretch();
    outer->addLayout(lineOutConsentRow);
    connect(m_lineOutPcAudioOffConsent, &QCheckBox::toggled, this, [this](bool enabled) {
        if (m_tciServer) { m_tciServer->setLineOutPcAudioOffConsent(enabled); }
    });
    auto* hl2Row = new QHBoxLayout;
    hl2Row->setContentsMargins(4, 1, 4, 2);
    m_allowHl2HardwareChanges = new QCheckBox(
        tr("Allow TCI clients to change\nHL2 hardware"), this);
    m_allowHl2HardwareChanges->setObjectName(QStringLiteral("tciAllowHl2HardwareChanges"));
    m_allowHl2HardwareChanges->setAccessibleName(tr("Allow TCI clients to change HL2 hardware"));
    m_allowHl2HardwareChanges->setAccessibleDescription(tr(
        "When on, a TCI client that enabled the AetherSDR extension set can change the "
        "Hermes-Lite 2 filter board setting. When off, such a change is refused; clients "
        "can still read it. Off by default."));
    m_allowHl2HardwareChanges->setToolTip(m_allowHl2HardwareChanges->accessibleDescription());
    m_allowHl2HardwareChanges->setVisible(false);
    applyCanonSheet(m_allowHl2HardwareChanges, [] {
        return QStringLiteral("QCheckBox { color: {{color.canon.inkSoft}}; font-size: 11px; }")
            + canonIndicatorRules();
    });
    hl2Row->addWidget(m_allowHl2HardwareChanges);
    hl2Row->addStretch();
    outer->addLayout(hl2Row);
    connect(m_allowHl2HardwareChanges, &QCheckBox::toggled, this, [this](bool allowed) {
        if (m_tciServer) { m_tciServer->setHl2HardwareChangesAllowed(allowed); }
    });
    // Port + Enable row (bottom)
    auto* enableRow = new QHBoxLayout;
    enableRow->setContentsMargins(4, 2, 4, 2);
    enableRow->setSpacing(4);

    auto* portLabel = new QLabel("Port:");
    ThemeManager::instance().applyStyleSheet(portLabel, kDimLabel);
    enableRow->addWidget(portLabel);

    m_tciPort = new QLineEdit(settings.value("TciPort", "50001").toString());
    ThemeManager::instance().applyStyleSheet(m_tciPort, kInsetStyle);
    m_tciPort->setFixedWidth(46);
    m_tciPort->setAlignment(Qt::AlignCenter);
    m_tciPort->setObjectName(QStringLiteral("tciPort"));
    m_tciPort->setAccessibleName(tr("TCI port"));
    m_tciPort->setAccessibleDescription(tr("TCP port the TCI server listens on"));
    enableRow->addWidget(m_tciPort);

    m_tciStatus = new QLabel("(stopped)");
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_tciStatus, "QLabel { color: {{color.background.3}}; font-size: 10px; }");
    enableRow->addWidget(m_tciStatus, 1);

    const bool tciAutoStart = settings.value("AutoStartTCI", "False").toString() == "True";
    m_tciEnable = new QPushButton(tciAutoStart ? "Enabled" : "Disabled");
    m_tciEnable->setCheckable(true);
    m_tciEnable->setObjectName(QStringLiteral("tciEnable"));
    m_tciEnable->setAccessibleName(tr("TCI server enable"));
    m_tciEnable->setAccessibleDescription(tr("Start or stop the TCI server"));
    ThemeManager::instance().applyStyleSheet(m_tciEnable, kGreenToggle);
    m_tciEnable->setFixedSize(76, 22);
    {
        QSignalBlocker b(m_tciEnable);
        m_tciEnable->setChecked(tciAutoStart);
    }
    enableRow->addWidget(m_tciEnable);

    outer->addLayout(enableRow);

    connect(m_tciPort, &QLineEdit::editingFinished, this, [this]() {
        int port = m_tciPort->text().toInt();
        if (port < 1024 || port > 65535) {
            port = 50001;
            m_tciPort->setText("50001");
        }
        auto& ss = AppSettings::instance();
        ss.setValue("TciPort", QString::number(port));
        ss.save();
        // If running, restart with new port
        if (m_tciEnable->isChecked() && m_tciServer) {
            m_tciServer->stop();
            m_tciServer->start(static_cast<quint16>(port));
            updateTciStatus();
        }
    });

    connect(m_tciEnable, &QPushButton::toggled, this, [this](bool on) {
        m_tciEnable->setText(on ? "Enabled" : "Disabled");
        int port = m_tciPort->text().toInt();
        if (port < 1024 || port > 65535) {
            port = 50001;
        }
        auto& ss = AppSettings::instance();
        ss.setValue("TciPort", QString::number(port));
        ss.setValue("AutoStartTCI", on ? "True" : "False");
        ss.save();
        if (m_tciServer) {
            if (on) {
                m_tciServer->start(static_cast<quint16>(port));
                // If bind failed, snap the button back off so the UI doesn't
                // claim the server is enabled while isRunning() is false.
                if (!m_tciServer->isRunning() && m_tciEnable) {
                    QSignalBlocker b(m_tciEnable);
                    m_tciEnable->setChecked(false);
                    m_tciEnable->setText("Disabled");
                    m_tciStatus->setText("(port in use)");
                    ThemeManager::instance().applyStyleSheet(m_tciStatus,
                        "QLabel { color: #cc3333; font-size: 10px; }");
                    ss.setValue("AutoStartTCI", "False");
                    ss.save();
                    emit tciToggled(false);
                    return;
                }
            } else {
                m_tciServer->stop();
            }
            updateTciStatus();
        }
        emit tciToggled(on);
    });
}

// The HL2 hardware row is shown only while the radio offers that group, as
// the server does: a connected backend that declares the `hl2` namespace.
void TciApplet::updateHl2HardwareRow()
{
    const bool offered = m_model && m_tciServer && m_model->isConnected()
        && m_model->backendDeclaresExtension(QStringLiteral("hl2"));
    m_allowHl2HardwareChanges->setVisible(offered);
    const QSignalBlocker blocker(m_allowHl2HardwareChanges);
    m_allowHl2HardwareChanges->setChecked(m_tciServer
                                          && m_tciServer->hl2HardwareChangesAllowed());
}

void TciApplet::updateTciStatus()
{
    if (!m_tciStatus) {
        return;
    }
    if (!m_tciServer || !m_tciServer->isRunning()) {
        m_tciStatus->setText("(stopped)");
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_tciStatus, "QLabel { color: {{color.background.3}}; font-size: 10px; }");
    } else {
        int n = m_tciServer->clientCount();
        m_tciStatus->setText(
            QStringLiteral(":%1 (%2 client%3)")
                .arg(m_tciServer->port())
                .arg(n)
                .arg(n == 1 ? "" : "s"));
        ThemeManager::instance().applyStyleSheet(m_tciStatus,
            n > 0 ? "QLabel { color: {{color.tile.accent|#00b4d8}}; font-size: 10px; }"
                  : "QLabel { color: {{color.tile.muted|#8090a0}}; font-size: 10px; }");
    }
}

#endif // HAVE_WEBSOCKETS

void TciApplet::setRadioModel(RadioModel* model)
{
#ifdef HAVE_WEBSOCKETS
    m_model = model;
    delete m_lineOutAvailability;
    m_lineOutAvailability = nullptr;
    delete m_lineOutPcAudioOffAvailability;
    m_lineOutPcAudioOffAvailability = nullptr;
    if (!model) {
        m_lineOutIncludeTx->setEnabled(false);
        m_lineOutIncludeTx->setAccessibleDescription(
            tr("Line Out requires a connected radio and a TCI server, not PC Audio."));
        m_lineOutPcAudioOffConsent->setEnabled(false);
        m_lineOutPcAudioOffConsent->setAccessibleDescription(
            tr("Line Out consent requires a connected radio and a TCI server."));
        updateHl2HardwareRow();
        return;
    }
    m_lineOutAvailability = new ControlAvailabilityRegistry(*model, this);
    m_lineOutAvailability->registerWidget(m_lineOutIncludeTx,
        tr("Line Out requires a connected radio and a TCI server, not PC Audio."),
        [this](bool connected, const RadioCapabilities&) { return connected && m_tciServer; },
        [this] { return m_tciServer && m_tciServer->lineOutIncludeTx(); }, false);
    m_lineOutPcAudioOffAvailability = new ControlAvailabilityRegistry(*model, this);
    m_lineOutPcAudioOffAvailability->registerWidget(m_lineOutPcAudioOffConsent,
        tr("Line Out consent requires a connected radio and a TCI server."),
        [this](bool connected, const RadioCapabilities&) { return connected && m_tciServer; },
        [this] { return m_tciServer && m_tciServer->lineOutPcAudioOffConsent(); }, false);
    connect(model, &RadioModel::capabilitiesChanged, this,
        [this](bool, const RadioCapabilities&) {
            if (m_lineOutAvailability) { m_lineOutAvailability->refreshEngaged(); }
            updateHl2HardwareRow();
        });
    updateHl2HardwareRow();

    // Slice → DAX channel mapping drives both DAX and TCI RX indicators.
    // TCI RX1-8 carry the same DAX channels (DaxReceive
    // fans out to both DaxBridge and TciServer), so reuse the DAX channel
    // assignments for the slice letters here. The TCI receiver (trx) index is
    // NOT capped at 4: trx is a positional slice index bounded by
    // slices.size() (up to 8 on a 6700), and TciServer::onDaxPcmReady /
    // setRxChannelGain already span channels 1-8 — so DAX 5-8 do have TCI
    // representation. (The old "RX1-4" was stale from the 4-DAX era.)
    auto updateRxLabels = [this]() {
        for (int i = 0; i < kChannels; ++i) {
            m_rxStatus[i]->setText(QStringLiteral("\u2014"));
        }
        if (!m_model) {
            return;
        }
        for (auto* sl : m_model->slices()) {
            int ch = sl->daxChannel();
            if (ch >= 1 && ch <= kChannels) {
                m_rxStatus[ch - 1]->setText(
                    QString("Slice %1").arg(
                        SliceLabel::richText(sl->sliceId(), sl->letter())));
            }
        }
    };
    connect(model, &RadioModel::sliceAdded, this, [this, updateRxLabels](SliceModel* s) {
        connect(s, &SliceModel::daxChannelChanged, this, updateRxLabels);
        updateRxLabels();
    });
    for (auto* s : model->slices()) {
        connect(s, &SliceModel::daxChannelChanged, this, updateRxLabels);
    }
    updateRxLabels();

    auto updateTxLabel = [this]() {
        if (!m_model) {
            m_txStatus->setText(QStringLiteral("\u2014"));
            return;
        }
        for (auto* s : m_model->slices()) {
            if (s->isTxSlice()) {
                m_txStatus->setText(
                    QString("Slice %1").arg(
                        SliceLabel::richText(s->sliceId(), s->letter())));
                return;
            }
        }
        m_txStatus->setText(QStringLiteral("\u2014"));
    };
    connect(model, &RadioModel::sliceAdded, this, [this, updateTxLabel](SliceModel* s) {
        connect(s, &SliceModel::txSliceChanged, this, updateTxLabel);
        updateTxLabel();
    });
    for (auto* s : model->slices()) {
        connect(s, &SliceModel::txSliceChanged, this, updateTxLabel);
    }
    updateTxLabel();
#else
    (void)model;
#endif
}

void TciApplet::setTciServer(TciServer* tci)
{
#ifdef HAVE_WEBSOCKETS
    if (m_tciServer) {
        disconnect(m_tciServer, &TciServer::lineOutIncludeTxChanged, this, nullptr);
        disconnect(m_tciServer, &TciServer::lineOutPcAudioOffConsentChanged, this, nullptr);
        disconnect(m_tciServer, &TciServer::hl2HardwareChangesAllowedChanged, this, nullptr);
        disconnect(m_tciServer, &TciServer::clientCountChanged, this, nullptr);
    }
    m_tciServer = tci;
    {
        const QSignalBlocker blocker(m_lineOutIncludeTx);
        m_lineOutIncludeTx->setChecked(tci && tci->lineOutIncludeTx());
    }
    {
        const QSignalBlocker blocker(m_lineOutPcAudioOffConsent);
        m_lineOutPcAudioOffConsent->setChecked(tci && tci->lineOutPcAudioOffConsent());
    }
    if (m_lineOutAvailability) { m_lineOutAvailability->refreshEngaged(); }
    if (m_lineOutPcAudioOffAvailability) { m_lineOutPcAudioOffAvailability->refreshEngaged(); }
    if (tci) {
        connect(tci, &TciServer::lineOutIncludeTxChanged, this, [this](bool enabled) {
            const QSignalBlocker blocker(m_lineOutIncludeTx);
            m_lineOutIncludeTx->setChecked(enabled);
            if (m_lineOutAvailability) { m_lineOutAvailability->refreshEngaged(); }
        });
        connect(tci, &TciServer::lineOutPcAudioOffConsentChanged, this, [this](bool enabled) {
            const QSignalBlocker blocker(m_lineOutPcAudioOffConsent);
            m_lineOutPcAudioOffConsent->setChecked(enabled);
            if (m_lineOutPcAudioOffAvailability) {
                m_lineOutPcAudioOffAvailability->refreshEngaged();
            }
        });
        connect(tci, &TciServer::hl2HardwareChangesAllowedChanged, this,
                [this](bool) { updateHl2HardwareRow(); });
        connect(tci, &TciServer::clientCountChanged,
                this, [this]() { updateTciStatus(); });
    }
    updateHl2HardwareRow();
    updateTciStatus();
#else
    (void)tci;
#endif
}

// Hide RX rows above the radio's slice capacity (mirrors DaxApplet). kChannels
// stays the allocation; we only toggle visibility. Compiles to a no-op when
// WebSocket support is absent (the applet is an empty widget then). (#4854)
void TciApplet::setMaxDaxChannels(int n)
{
#ifdef HAVE_WEBSOCKETS
    n = qBound(1, n, kChannels);
    if (n == m_maxDaxChannels)
        return;
    m_maxDaxChannels = n;
    for (int i = 0; i < kChannels; ++i) {
        if (m_rxRow[i])
            m_rxRow[i]->setVisible(i < n);
    }
#else
    (void)n;
#endif
}

void TciApplet::setTciEnabled(bool on)
{
#ifdef HAVE_WEBSOCKETS
    if (m_tciEnable) {
        QSignalBlocker b(m_tciEnable);
        m_tciEnable->setChecked(on);
        m_tciEnable->setText(on ? "Enabled" : "Disabled");
    }
    updateTciStatus();
#else
    (void)on;
#endif
}

void TciApplet::setTciRxLevel(int channel, float rms)
{
#ifdef HAVE_WEBSOCKETS
    if (channel < 1 || channel > kChannels) {
        return;
    }
    if (m_rxMeter[channel - 1]) {
        m_rxMeter[channel - 1]->setLevel(rms);
    }
#else
    (void)channel;
    (void)rms;
#endif
}

void TciApplet::setTciTxLevel(float rms)
{
#ifdef HAVE_WEBSOCKETS
    if (m_txMeter) {
        m_txMeter->setLevel(std::clamp(rms * 2.0f, 0.0f, 1.0f));
    }
#else
    (void)rms;
#endif
}

} // namespace AetherSDR
