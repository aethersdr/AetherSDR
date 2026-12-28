#include "TunerApplet.h"
#include "PeripheralConnectionSource.h"
#include "HGauge.h"
#include "MeterSmoother.h"
#include "AccessoryPanelWidgets.h"
#include "models/TunerModel.h"
#include "models/MeterModel.h"
#include "models/BandSettings.h"
#include "core/AppSettings.h"
#include "core/LogManager.h"
#include <QDateTime>
#include <QElapsedTimer>

#include <QAccessible>
#include <QActionGroup>
#include <QApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QPushButton>
#include <QLabel>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QEvent>
#include <QLayout>
#include <QSignalBlocker>
#include <QSpacerItem>
#include <QTimer>

#include <cmath>
#include <utility>
#include "core/ThemeManager.h"
namespace AetherSDR {

namespace {

constexpr const char* kTunerAppletSettingsKey = "TunerApplet";
constexpr int kModeAnnouncementDelayMs = 100;
constexpr int kRepeatedFaultIntervalMs = 1000;
constexpr qint64 kCancelLowRfSuppressMs = 2500;
constexpr int kCancelNoticeDwellMs = 1500;
constexpr int kLocalNoticeDwellMs = 3000;

QJsonObject readTunerAppletSettings()
{
    const QString json = AppSettings::instance().value(kTunerAppletSettingsKey, QString()).toString();
    if (json.isEmpty()) {
        return {};
    }
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(json.toUtf8(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        qWarning() << "TunerApplet: invalid settings document" << error.errorString();
        return {};
    }
    return document.object();
}

// Expanded panel design size: metrics are their literal values at scale 1.0
// and scale uniformly by the limiting dimension (like CrossNeedleMeterWidget,
// but per metric since this is a widget tree). kDesignWidth is the widest row
// at scale 1.0 (three 46 dials, three 16:9 keys, spacing, margins). It must be a
// constant kept in step with the metrics: a measured width feeds back through
// the scale and runs away.
constexpr qreal kDesignWidth  = 420.0;
// Only a first guess at the contents' height: applyDensity replaces it with
// the measured value as soon as there is a laid-out column to measure.
constexpr qreal kDesignHeight = 250.0;

// Scale bounds, the bottom gap and the key aspect are shared with the
// amplifier's panel — see AccessoryPanelWidgets.h.
constexpr int kBottomGap = kPanelBottomGap;

// The keys stand as tall as the dials beside them, just short of matching,
// and keep their 16:9 shape — so the height is what is chosen and the width
// follows from it. That makes a key considerably wider than its caption
// needs, and three of them beside the dials set what the control row costs;
// kDesignWidth is measured from that rather than guessed, or the keys are
// clipped on a narrow panel instead of merely cramped.
constexpr qreal kKeyHeightOfDial = 0.95;
constexpr int kKeyFontDesignPx = 13;

// Relay dial diameter in design pixels. The dials were the largest thing on
// the panel by some way and dominated it; this is 60% of the size they were
// drawn at, which puts them nearer the keys beside them. It scales with
// everything else, so the reduction holds at every panel size.
constexpr int kDialDesignDiameter = 46;

// The rail's captions are the tuner's own state words, and the rail's width
// belongs to the applet panel rather than to this applet. Rather than pick a
// size that happens to fit the rail widths we test at, the caption is shrunk
// until it fits the button it actually has — which also covers a display
// scale that makes the rail narrower in logical pixels than it looks, and a
// translation whose words run longer than English's.
constexpr int kRailCaptionMaxPx = 10;
constexpr int kRailCaptionMinPx = 7;
// Frame, border radius and a little air.
constexpr int kRailCaptionPadding = 8;
// Breathing room around the widest caption, in design pixels.
constexpr int kKeyPaddingDesignPx = 18;

// The three states TUNE cycles through visually. Kept as named templates
// because both presentations' TUNE buttons wear them and the tuning handler
// swaps between them in two places.
constexpr const char* kTuneIdleStyle =
    "QPushButton { background: {{color.background.2}}; border: 1px solid {{color.background.2}}; "
    "border-radius: 3px; color: {{color.text.primary}}; font-weight: bold; }"
    "QPushButton:hover { background: {{color.background.1}}; }";
constexpr const char* kTuneBusyStyle =
    "QPushButton { background: #cc2222; border: 1px solid {{color.accent.danger}}; "
    "border-radius: 3px; color: {{color.text.primary}}; font-weight: bold; }";

// The expanded presentation's STBY / BYP keys: resting, and lit while the
// tuner is in the state that key selects.
constexpr const char* kPanelKeyIdleStyle =
    "QPushButton { background: {{color.background.2}}; border: 1px solid {{color.background.2}}; "
    "border-radius: 3px; color: {{color.text.primary}}; font-weight: bold; }"
    "QPushButton:hover { background: {{color.background.1}}; }";
constexpr const char* kStandbyActiveStyle =
    "QPushButton { background: {{color.accessory.key.standby.background}}; "
    "border: 1px solid {{color.accessory.key.standby.foreground}}; border-radius: 3px; "
    "color: {{color.accessory.key.standby.foreground}}; font-weight: bold; }";
constexpr const char* kBypassActiveStyle =
    "QPushButton { background: {{color.accessory.key.bypass.background}}; "
    "border: 1px solid {{color.accessory.key.bypass.foreground}}; border-radius: 3px; "
    "color: {{color.accessory.key.bypass.foreground}}; font-weight: bold; }";

}  // namespace

// ── TunerApplet ─────────────────────────────────────────────────────────────

TunerApplet::TunerApplet(QWidget* parent)
    : QWidget(parent)
{
    theme::setContainer(this, QStringLiteral("applet/tuner"));
    hide();   // hidden by default until toggled on
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    const auto settingsDoc = readTunerAppletSettings();
    const auto range = settingsDoc.value(QStringLiteral("powerRange"));
    if (!range.isUndefined() && range != QJsonValue(QStringLiteral("auto"))
            && range != QJsonValue(QStringLiteral("fixed600"))) {
        qWarning() << "TunerApplet: invalid powerRange setting" << range;
    }
    m_fixedPowerRange = range == QJsonValue(QStringLiteral("fixed600"));
    const auto supplyCarrier = settingsDoc.value(QStringLiteral("supplyTuneCarrier"));
    if (!supplyCarrier.isUndefined() && !supplyCarrier.isBool()) {
        qCWarning(lcTuner) << "TunerApplet: invalid supplyTuneCarrier setting" << supplyCarrier;
    }
    m_supplyTuneCarrier = supplyCarrier.toBool(false);

    // Silence between syllables or CW elements is not the end of a transmission.
    m_powerRangeTimer = new QTimer(this);
    m_powerRangeTimer->setSingleShot(true);
    m_powerRangeTimer->setTimerType(Qt::PreciseTimer);
    m_powerRangeTimer->setInterval(800);
    connect(m_powerRangeTimer, &QTimer::timeout, this, [this]() {
        setPowerHighRange(false);
        updateMeterAccessibility(true);
    });

    // Label clear timer: once power drops below threshold, wait 800 ms before
    // blanking the PWR/SWR text so inter-packet noise doesn't cause blinking.
    m_labelClearTimer = new QTimer(this);
    m_labelClearTimer->setSingleShot(true);
    m_labelClearTimer->setInterval(800);
    connect(m_labelClearTimer, &QTimer::timeout, this, [this]() {
        m_labelShowing = false;
        m_pwrLabel->setText("PWR");
        m_swrLabel->setText("SWR");
        if (m_antTxActive) {
            m_antTxActive = false;
            if (m_ant1Btn) updateAntennaButtons(m_model ? m_model->antennaA() : -1);
        }
    });

    m_modeAnnouncementTimer = new QTimer(this);
    m_modeAnnouncementTimer->setSingleShot(true);
    m_modeAnnouncementTimer->setInterval(kModeAnnouncementDelayMs);
    connect(m_modeAnnouncementTimer, &QTimer::timeout, this, &TunerApplet::announceMode);

    // Relay-only completion notice. The first timer waits for the settled SWR
    // to arrive after the tune ends — the meters lag the tuning edge — and the
    // second takes the banner down again, because on this path there is no
    // device clear to follow. Its dwell is chosen to sit near the tuner's own
    // (~1.9 s after a tune), so the two paths feel alike.
    m_relayResultTimer = new QTimer(this);
    m_relayResultTimer->setSingleShot(true);
    m_relayResultTimer->setInterval(500);
    connect(m_relayResultTimer, &QTimer::timeout, this, [this]() {
        if (!m_model || !m_model->isPresent() || m_model->hasDirectConnection()) {
            return;
        }
        const qint64 age = QDateTime::currentMSecsSinceEpoch() - m_readingAtMs;
        if (!m_readingAtMs || age < 0 || age >= kRelayMeterFreshnessMs) {
            return;
        }
        showAlert(tr("Measured SWR: %1:1").arg(m_relaySwr, 0, 'f', 2), Notice::Reading);
        m_relayDwellTimer->start();
    });
    m_relayDwellTimer = new QTimer(this);
    m_relayDwellTimer->setSingleShot(true);
    m_relayDwellTimer->setInterval(2000);
    connect(m_relayDwellTimer, &QTimer::timeout, this, [this]() {
        setAlertText(QString());
    });

    m_localNoticeTimer = new QTimer(this);
    m_localNoticeTimer->setSingleShot(true);
    m_localNoticeTimer->setInterval(3000);
    connect(m_localNoticeTimer, &QTimer::timeout, this, [this]() {
        setAlertText(QString());
    });

    buildUI();
    applyDensity();
}

void TunerApplet::applyTuneButtonText(const QString& text)
{
    m_tuneBtn->setText(text);
    m_panelTuneBtn->setText(text);
}

void TunerApplet::applyTuneButtonStyle(const char* styleTemplate)
{
    // The rail's key carries its font size in its sheet (applyRailStyle); the
    // panel's is sized by the scale, through its widget font.
    applyRailStyle(m_tuneBtn, QString::fromLatin1(styleTemplate));
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_panelTuneBtn, styleTemplate);
}

void TunerApplet::buildUI()
{
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    // Same reason as the column inside it — see m_vbox below. Both have to
    // stand down, or the body's own minimum reaches the applet through this
    // one and the floor ratchets anyway.
    outer->setSizeConstraint(QLayout::SetNoConstraint);

    // Body with margins
    auto* body = new QWidget;
    m_vbox = new QVBoxLayout(body);
    // The column must not dictate how small the panel can be. Its minimum is
    // the sum of children the scale has just sized, so letting it constrain
    // the widget makes the floor rise with the contents: enlarge the panel
    // once and it can never be made small again. minimumSizeHint() answers
    // that question instead, from the minimum scale rather than the current
    // one. The contents may overflow for the single pass between a resize and
    // the scale that resize triggers.
    m_vbox->setSizeConstraint(QLayout::SetNoConstraint);
    auto* vbox = m_vbox;
    vbox->setContentsMargins(4, 2, 4, 2);
    vbox->setSpacing(2);

    static const char* kRowLabelStyle =
        "QLabel { color: #c8d8e8; font-size: 11px; font-weight: bold; }";

    // Forward power begins on the low range and follows the measured power.
    // External row label carries the live value; internal gauge label is empty.
    m_pwrLabel = new QLabel("PWR", this);
    m_pwrLabel->setFixedWidth(72);
    m_pwrLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_pwrLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_pwrLabel->setStyleSheet(kRowLabelStyle);
    m_fwdGauge = new HGauge(0.0f, 200.0f, 125.0f, "", tr("watts"),
        {{0, "0"}, {50, "50"}, {100, "100"}, {150, "150"}, {200, "200"}},
        this, 80.0f);
    setPowerHighRange(false);
    static_cast<HGauge*>(m_fwdGauge)->setWindowPeakEnabled(true);
    static_cast<HGauge*>(m_fwdGauge)->setPeakAtEdgesEnabled(true);
    m_fwdGauge->setAccessibleName(tr("Forward power"));
    auto* pwrRow = new QHBoxLayout;
    pwrRow->setContentsMargins(0, 0, 0, 0);   // see AmpApplet's note
    pwrRow->setSpacing(4);
    pwrRow->addWidget(m_pwrLabel);
    pwrRow->addWidget(m_fwdGauge, 1);
    vbox->addLayout(pwrRow);

    // SWR gauge
    m_swrLabel = new QLabel("SWR", this);
    m_swrLabel->setFixedWidth(72);
    m_swrLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_swrLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_swrLabel->setStyleSheet(kRowLabelStyle);
    m_swrGauge = new HGauge(1.0f, 3.0f, 2.5f, "", "",
        {{1.0f, "1.0"}, {1.5f, "1.5"}, {2.0f, "2.0"}, {2.5f, "2.5"}, {3.0f, "3.0"}},
        this, 1.5f);
    auto applyMeterColors = [this]() {
        auto& theme = ThemeManager::instance();
        static_cast<HGauge*>(m_swrGauge)->setCautionColor(
            theme.color(m_swrGauge, QStringLiteral("color.meter.swr.yellow")));
        static_cast<HGauge*>(m_swrGauge)->setExtraZone(
            2.0f, theme.color(m_swrGauge, QStringLiteral("color.accent.warning")));
    };
    applyMeterColors();
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, applyMeterColors);
    m_swrGauge->setAccessibleName(tr("SWR"));
    updateMeterAccessibility(true);
    auto* swrRow = new QHBoxLayout;
    swrRow->setContentsMargins(0, 0, 0, 0);   // see AmpApplet's note
    swrRow->setSpacing(4);
    swrRow->addWidget(m_swrLabel);
    swrRow->addWidget(m_swrGauge, 1);
    vbox->addLayout(swrRow);

    // Port status strips — between the meters and the relay controls, where
    // the tuner's own panel puts them. Expanded presentation only.
    {
        m_portRowsBox = new QWidget;
        auto* area = new QVBoxLayout(m_portRowsBox);
        area->setContentsMargins(0, 0, 0, 0);
        area->setSpacing(0);

        // Live: the two strips, with the tuner-wide bypass indicator beside
        // them spanning both.
        m_portLiveBox = new QWidget(m_portRowsBox);
        auto* live = new QHBoxLayout(m_portLiveBox);
        live->setContentsMargins(0, 0, 0, 0);
        live->setSpacing(4);

        auto* rows = new QVBoxLayout;
        rows->setContentsMargins(0, 0, 0, 0);
        rows->setSpacing(2);
        m_portA = new AccessoryPortRow(QStringLiteral("A"), m_portLiveBox);
        m_portB = new AccessoryPortRow(QStringLiteral("B"), m_portLiveBox);
        rows->addWidget(m_portA);
        rows->addWidget(m_portB);
        live->addLayout(rows, 1);

        m_bypassSpan = new QLabel(tr("BYP"), m_portLiveBox);
        m_bypassSpan->setAlignment(Qt::AlignCenter);
        // Fills the height of the two strips beside it, which a box layout
        // does for free — Expanding here would instead make the strip block
        // compete with the bottom pad for slack and stretch both rows.
        m_bypassSpan->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        m_bypassSpan->setVisible(false);
        m_bypassSpan->setAccessibleName(tr("Tuner bypassed"));
        live->addWidget(m_bypassSpan);

        area->addWidget(m_portLiveBox);

        // Standby: one banner over the whole area.
        m_standbyBanner = new QLabel(tr("STANDBY"), m_portRowsBox);
        m_standbyBanner->setAlignment(Qt::AlignCenter);
        m_standbyBanner->setVisible(false);
        m_standbyBanner->setAccessibleName(tr("Tuner in standby"));
        area->addWidget(m_standbyBanner);

        // Fixed, not Maximum: Maximum still lets the layout shrink it, and
        // then a panel being dragged shorter squeezes the strips while the
        // pad below them is still metres deep. See applyDensity's note.
        m_portRowsBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        vbox->addWidget(m_portRowsBox);
    }

    // Bottom section: relay bars (75% left) + buttons (25% right)
    m_dockedControls = new QWidget;
    auto* bottomRow = new QHBoxLayout(m_dockedControls);
    bottomRow->setContentsMargins(0, 0, 0, 0);
    bottomRow->setSpacing(4);

    // Left column: relay bars
    auto* relayCol = new QVBoxLayout;
    relayCol->setSpacing(2);
    m_c1Bar = new RelayBar("C1");
    m_c1Bar->setAccessibleName(tr("Tuner capacitor C1"));
    m_lBar  = new RelayBar("L");
    m_lBar->setAccessibleName(tr("Tuner inductor L"));
    m_c2Bar = new RelayBar("C2");
    m_c2Bar->setAccessibleName(tr("Tuner capacitor C2"));
    relayCol->addWidget(m_c1Bar);
    relayCol->addWidget(m_lBar);
    relayCol->addWidget(m_c2Bar);
    bottomRow->addLayout(relayCol, 7);  // stretch 7 (70%)

    // Right column: buttons
    auto* btnCol = new QVBoxLayout;
    btnCol->setSpacing(2);

    m_tuneBtn = new QPushButton("TUNE");
    m_tuneBtn->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    applyRailStyle(m_tuneBtn, QString::fromLatin1(kTuneIdleStyle));
    btnCol->addWidget(m_tuneBtn);

    m_operateBtn = new QPushButton(tr("OPERATE"));
    m_operateBtn->setAccessibleName(tr("Tuner mode"));
    m_operateBtn->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    // No font-size here: applyRailStyle owns it. One left behind in a sheet
    // is invisible until a caption grows long enough to need shrinking, and
    // then silently wins.
    applyRailStyle(m_operateBtn, QStringLiteral(
        "QPushButton { background: {{color.background.2}}; border: 1px solid {{color.background.2}}; "
        "border-radius: 3px; color: {{color.text.primary}}; font-weight: bold; }"
        "QPushButton:hover { background: {{color.background.1}}; }"));
    btnCol->addWidget(m_operateBtn);

    bottomRow->addLayout(btnCol, 3);  // stretch 3 (30%)

    vbox->addWidget(m_dockedControls);

    // Expanded controls (dials + discrete keys), hidden while docked.
    buildExpandedUI(vbox);

    // Antenna switch row (TGXL 3x1) — hidden until direct connection active
    {
        m_antContainer = new QWidget;
        m_antContainer->setVisible(false);
        m_antContainer->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        auto* antRow = new QHBoxLayout(m_antContainer);
        antRow->setContentsMargins(0, 0, 0, 0);
        antRow->setSpacing(2);

        auto makeAntBtn = [](const QString& text) {
            auto* btn = new QPushButton(text);
            btn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            btn->setFixedHeight(22);
            AetherSDR::ThemeManager::instance().applyStyleSheet(btn, "QPushButton { background: {{color.background.1}}; border: 1px solid {{color.background.2}}; "
                "border-radius: 3px; color: {{color.text.primary}}; font-size: 10px; font-weight: bold; }"
                "QPushButton:hover { background: {{color.background.1}}; }");
            return btn;
        };

        m_ant1Btn = makeAntBtn("ANT 1");
        m_ant2Btn = makeAntBtn("ANT 2");
        m_ant3Btn = makeAntBtn("ANT 3");
        antRow->addWidget(m_ant1Btn);
        antRow->addWidget(m_ant2Btn);
        antRow->addWidget(m_ant3Btn);

        connect(m_ant1Btn, &QPushButton::clicked, this, [this]() {
            if (m_model) m_model->setAntennaA(1);
        });
        connect(m_ant2Btn, &QPushButton::clicked, this, [this]() {
            if (m_model) m_model->setAntennaA(2);
        });
        connect(m_ant3Btn, &QPushButton::clicked, this, [this]() {
            if (m_model) m_model->setAntennaA(3);
        });

        vbox->addWidget(m_antContainer);
    }

    // One pad under the controls, absorbing whatever the scaling did not use.
    // kBottomGap is its floor rather than a margin on the layout so there is a
    // single thing deciding the space below the controls.
    m_bottomStretch = new QSpacerItem(0, kBottomGap,
                                      QSizePolicy::Minimum, QSizePolicy::Fixed);
    vbox->addSpacerItem(m_bottomStretch);

    m_sourceLabel = new QLabel(QStringLiteral("● OFFLINE"), this);
    m_sourceLabel->setObjectName(QStringLiteral("tunerConnectionSource"));
    m_sourceLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    m_sourceLabel->setAccessibleName(tr("TGXL OFFLINE"));
    m_sourceLabel->setAccessibleDescription(tr("No TGXL connection is available."));
    auto* footer = new QHBoxLayout;
    m_settingsButton = new QPushButton(tr("Settings"), this);
    m_settingsButton->setObjectName(QStringLiteral("tunerSettingsButton"));
    m_settingsButton->setAccessibleName(tr("TGXL meter settings"));
    m_settingsButton->setAccessibleDescription(tr("Choose automatic power ranging or a fixed 600 W scale."));
    m_settingsButton->setFocusPolicy(Qt::StrongFocus);
    auto* menu = new QMenu(m_settingsButton);
    auto* ranges = new QActionGroup(menu);
    ranges->setExclusive(true);
    m_powerAutoAction = menu->addAction(tr("Power range: Auto (200 / 2,000 W)"));
    m_powerAutoAction->setObjectName(QStringLiteral("tunerPowerAuto"));
    m_power600Action = menu->addAction(tr("Power range: Fixed 600 W"));
    m_power600Action->setObjectName(QStringLiteral("tunerPower600"));
    m_powerAutoAction->setData(false);
    m_power600Action->setData(true);
    for (auto* action : {m_powerAutoAction, m_power600Action}) {
        action->setCheckable(true);
        ranges->addAction(action);
    }
    m_powerAutoAction->setChecked(!m_fixedPowerRange);
    m_power600Action->setChecked(m_fixedPowerRange);
    connect(ranges, &QActionGroup::triggered, this, [this](QAction* action) {
        setFixedPowerRange(action->data().toBool());
    });
    menu->addSeparator();
    m_supplyCarrierAction = menu->addAction(tr("Supply radio tune carrier"));
    m_supplyCarrierAction->setObjectName(QStringLiteral("tunerSupplyTuneCarrier"));
    m_supplyCarrierAction->setCheckable(true);
    m_supplyCarrierAction->setChecked(m_supplyTuneCarrier);
    connect(m_supplyCarrierAction, &QAction::triggered, this, [this](bool checked) {
        setSupplyTuneCarrier(checked);
    });
    updateSupplyCarrierActionState();
    m_settingsButton->setMenu(menu);
    footer->addWidget(m_settingsButton);
    footer->addStretch();
    footer->addWidget(m_sourceLabel);
    vbox->addLayout(footer);

    updatePortRows();

    outer->addWidget(body);

    // The alert overlay is a child of the applet rather than a row in its
    // layout, so it can cover the whole thing. Created last so it sits on top
    // of everything already added.
    m_alertOverlay = new QLabel(this);
    // The body of an M| frame, verbatim from the tuner. QLabel's AutoText
    // would render anything markup-shaped as rich text — including a remote
    // <img>, which it would then fetch. Device input is not ours to trust
    // (Principle VII), and PlainText is the house answer.
    m_alertOverlay->setTextFormat(Qt::PlainText);
    m_alertOverlay->setAlignment(Qt::AlignCenter);
    m_alertOverlay->setWordWrap(true);
    m_alertOverlay->setVisible(false);
    m_alertOverlay->setAccessibleName(tr("Tuner alert"));
    // Deliberately NOT transparent to mouse events. While it is up the
    // controls beneath it cannot be seen, and a click that lands on something
    // invisible is worse than one that lands on nothing. Nothing is lost:
    // every alert the tuner sends arrives after the tune has already stopped.

    // TUNE key: starts a tune, or stops the one already running. Which it
    // does follows m_tuning, the same flag that decides the caption, so the
    // key can never say STOP and start a tune.
    for (QPushButton* tune : {static_cast<QPushButton*>(m_tuneBtn),
                              static_cast<QPushButton*>(m_panelTuneBtn)}) {
        tune->setAccessibleName(tr("Tuner auto-tune"));
        tune->setAccessibleDescription(tr("Start an auto-tune cycle"));
        connect(tune, &QPushButton::clicked, this, &TunerApplet::activateTuneControl);
    }

    // Manual relay adjustment via mousewheel scroll (#469) — the bar and the
    // dial are two views of one relay bank, so both drive the same step.
    connect(static_cast<RelayBar*>(m_c1Bar), &RelayBar::relayAdjusted, this,
            [this](int dir) { if (m_model) m_model->adjustRelay(0, dir); });
    connect(static_cast<RelayBar*>(m_lBar), &RelayBar::relayAdjusted, this,
            [this](int dir) { if (m_model) m_model->adjustRelay(1, dir); });
    connect(static_cast<RelayBar*>(m_c2Bar), &RelayBar::relayAdjusted, this,
            [this](int dir) { if (m_model) m_model->adjustRelay(2, dir); });
    connect(m_c1Dial, &RelayDial::relayAdjusted, this,
            [this](int dir) { if (m_model) m_model->adjustRelay(0, dir); });
    connect(m_lDial, &RelayDial::relayAdjusted, this,
            [this](int dir) { if (m_model) m_model->adjustRelay(1, dir); });
    connect(m_c2Dial, &RelayDial::relayAdjusted, this,
            [this](int dir) { if (m_model) m_model->adjustRelay(2, dir); });

    // OPERATE button: cycle through OPERATE → BYPASS → STANDBY → OPERATE
    connect(m_operateBtn, &QPushButton::clicked, this,
            &TunerApplet::cycleOperateState);
}

// ── Expanded (floating / canvas) presentation ───────────────────────────────

void TunerApplet::buildExpandedUI(QVBoxLayout* vbox)
{
    auto& theme = AetherSDR::ThemeManager::instance();

    m_panelControls = new QWidget;
    auto* row = new QHBoxLayout(m_panelControls);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(6);

    // Three relay dials on the left.
    auto* dials = new QHBoxLayout;
    dials->setSpacing(6);
    m_c1Dial = new RelayDial(QStringLiteral("C1"), m_panelControls);
    m_c1Dial->setAccessibleName(tr("Tuner capacitor C1"));
    m_lDial = new RelayDial(QStringLiteral("L"), m_panelControls);
    m_lDial->setAccessibleName(tr("Tuner inductor L"));
    m_c2Dial = new RelayDial(QStringLiteral("C2"), m_panelControls);
    m_c2Dial->setAccessibleName(tr("Tuner capacitor C2"));
    dials->addWidget(m_c1Dial);
    dials->addWidget(m_lDial);
    dials->addWidget(m_c2Dial);
    row->addLayout(dials);

    // Discrete keys on the right. STBY and BYP each toggle their own state
    // against OPERATE, so the state the panel is in is always one press from
    // the state it came from — the rail's single cycling button cannot do
    // that, which is why it stays the rail's button and not this one.
    m_keysLayout = new QHBoxLayout;
    auto* keys = m_keysLayout;
    keys->setSpacing(4);
    auto makeKey = [this](const QString& text, const QString& tip) {
        auto* btn = new PanelKey(text, m_panelControls);
        btn->setToolTip(tip);
        btn->setAccessibleName(text);
        btn->setAccessibleDescription(tip);
        return btn;
    };
    m_stbyBtn = makeKey(tr("STBY"), tr("Toggle standby — the tuner stops following the radio"));
    m_bypBtn  = makeKey(tr("BYP"),  tr("Toggle bypass — RF passes straight through the tuner"));
    m_panelTuneBtn = makeKey(tr("TUNE"), tr("Start an auto-tune cycle"));
    for (auto* key : {m_stbyBtn, m_bypBtn}) {
        theme.applyStyleSheet(key, kPanelKeyIdleStyle);
    }
    theme.applyStyleSheet(m_panelTuneBtn, kTuneIdleStyle);
    // Centred in both axes: the layout then takes the key's own size hint —
    // which the scale sets — instead of stretching it to fill the cell, and a
    // key shorter than the row sits level with the dials rather than against
    // the row's top edge.
    keys->addWidget(m_stbyBtn, 0, Qt::AlignCenter);
    keys->addWidget(m_bypBtn, 0, Qt::AlignCenter);
    keys->addWidget(m_panelTuneBtn, 0, Qt::AlignCenter);
    // Dials left, keys right, the slack between them. Every widget in this
    // row is sized from the scale rather than by stretching, so the row needs
    // somewhere to put spare width that is not inside either group.
    row->addStretch(1);
    row->addLayout(keys);

    // Seed size: the widest caption at the design font, measured now, while
    // the keys still have their natural size hints. "STOP" is included
    // because TUNE becomes it mid-tune and the keys must not resize when it
    // does.
    {
        QFont seedFont = m_stbyBtn->font();
        seedFont.setPixelSize(kKeyFontDesignPx);
        const QFontMetrics fm(seedFont);
        int textWidth = 0;
        for (const QString& caption : {m_stbyBtn->text(), m_bypBtn->text(),
                                       m_panelTuneBtn->text(), tr("STOP")}) {
            textWidth = qMax(textWidth, fm.horizontalAdvance(caption));
        }
        m_keySeedWidth = textWidth + kKeyPaddingDesignPx;
    }

    m_panelControls->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    vbox->addWidget(m_panelControls);

    connect(m_stbyBtn, &QPushButton::clicked, this, [this]() {
        if (!m_model) return;
        if (!m_model->isOperate()) {
            // Already in standby — return to operate. Same order as
            // cycleOperateState's standby leg so both paths command the
            // tuner identically.
            m_model->setOperateAndBypass(true, false, /*operateFirst=*/false);
        } else {
            // Operate first: a status arriving between the two commands then
            // already reads STANDBY (operate=0), where bypass first would
            // report operate=1 bypass=0 and flash OPERATE on the way down.
            m_model->setOperateAndBypass(false, false, /*operateFirst=*/true);
        }
    });
    connect(m_bypBtn, &QPushButton::clicked, this, [this]() {
        if (!m_model) return;
        if (m_model->isOperate() && m_model->isBypass()) {
            m_model->setBypass(false);   // back to operate, still out of standby
        } else {
            m_model->setOperateAndBypass(true, true, /*operateFirst=*/true);
        }
    });
}

void TunerApplet::setFloating(bool floating)
{
    if (floating == m_floating) return;
    m_floating = floating;
    // Calibrate before the first scaled layout, so the divisor comes from a
    // panel at scale 1.0 rather than from one the scale has already sized.
    if (m_floating) {
        calibrateNaturalHeight();
    }
    applyDensity();
}

qreal TunerApplet::contentScale() const
{
    // Docked, the rail gives every tile the same width and a fixed height;
    // scaling there would make one tile disagree with its neighbours.
    if (!m_floating) return 1.0;
    const qreal naturalH = m_naturalContentHeight > 1.0 ? m_naturalContentHeight
                                                        : kDesignHeight;
    return panelContentScale(size(), kDesignWidth, naturalH);
}

void TunerApplet::applyDensity()
{
    // The write lives here, not in resizeEvent. m_appliedScale answers "what
    // scale are the children at", and resizeEvent is not the only caller that
    // changes it — setFloating and setDirectConnected apply a density too. Set
    // from the one place that does the applying, it cannot go stale.
    m_appliedScale = contentScale();
    applyDensityAtScale(m_appliedScale);
}

void TunerApplet::applyDensityAtScale(qreal scale)
{
    auto& theme = AetherSDR::ThemeManager::instance();
    const bool f = m_floating;
    const qreal s = scale;
    // A design-pixel metric at the current scale.
    auto px = [s](int base) { return qMax(1, qRound(base * s)); };
    applySourceIndicatorStyle(scale);
    m_settingsButton->setFixedHeight(f ? px(18) : 18);
    theme.applyStyleSheet(m_settingsButton, QStringLiteral(
        "QPushButton { background: transparent; color: {{color.text.secondary}}; "
        "border: none; font-size: %1px; }"
        "QPushButton:hover { color: {{color.text.primary}}; }").arg(f ? px(11) : 10));

    // The stretch owns the gap below controls; leave a small frame inset
    // below the indicator in the expanded panel.
    m_vbox->setContentsMargins(f ? px(12) : 4, f ? px(10) : 2,
                               f ? px(12) : 4, f ? px(8) : 2);
    m_vbox->setSpacing(f ? px(8) : 2);

    // Expanded fills the window it was given; docked stays the fixed-height
    // tile the rail stacks.
    setSizePolicy(QSizePolicy::Preferred,
                  f ? QSizePolicy::Preferred : QSizePolicy::Fixed);

    for (auto* lbl : {m_pwrLabel, m_swrLabel}) {
        lbl->setFixedWidth(f ? px(96) : 72);
        theme.applyStyleSheet(lbl, QStringLiteral(
            "QLabel { color: {{color.text.primary}}; font-size: %1px; font-weight: bold; }")
            .arg(f ? px(14) : 11));
    }
    for (auto* gauge : {m_fwdGauge, m_swrGauge}) {
        gauge->setFixedHeight(f ? px(34) : 24);
        // The bar grows with the panel; without this its tick lettering would
        // not, which is most of what "it just stretches" looks like.
        static_cast<HGauge*>(gauge)->setMetricScale(f ? s : 1.0);
    }

    m_portA->setScale(f ? s : 1.0);
    m_portB->setScale(f ? s : 1.0);
    for (auto* dial : {m_c1Dial, m_lDial, m_c2Dial}) {
        dial->setPreferredDiameter(px(kDialDesignDiameter));
    }

    applyAlertStyle();
    theme.applyStyleSheet(m_bypassSpan, QStringLiteral(
        "QLabel { border: 2px solid {{color.accent.warning}}; border-radius: 3px; "
        "background: {{color.background.1}}; color: {{color.accent.warning}}; "
        "padding: 0 %1px; font-size: %2px; font-weight: bold; }")
        .arg(px(6)).arg(px(12)));
    theme.applyStyleSheet(m_standbyBanner, QStringLiteral(
        "QLabel { border: 2px solid {{color.accessory.key.standby.foreground}}; "
        "border-radius: 3px; background: {{color.accessory.key.standby.background}}; "
        "color: {{color.accessory.key.standby.foreground}}; "
        "letter-spacing: 2px; font-size: %1px; font-weight: bold; }")
        .arg(px(20)));
    // The banner stands in for both strips, so it claims their combined height
    // — otherwise the panel jumps every time the tuner enters standby.
    m_standbyBanner->setMinimumHeight(m_portA->sizeHint().height() * 2 + 2);

    // Expanding only when popped out: docked, the rail already fixes the
    // tile's height and there is no slack for a pad to take.
    //
    // This is the ONLY item in the column that may change height. Everything
    // above it is vertically Fixed, so the layout has exactly one place to
    // put spare height and exactly one place to take it from: dragging the
    // panel shorter drains the pad to kBottomGap before anything else moves,
    // instead of compressing the strips and dials on the way down. Sizing the
    // contents is the scale's job, not the layout's.
    m_bottomStretch->changeSize(0, kBottomGap, QSizePolicy::Minimum,
                                f ? QSizePolicy::Expanding : QSizePolicy::Fixed);

    m_portRowsBox->setVisible(f);
    m_panelControls->setVisible(f);
    m_dockedControls->setVisible(!f);

    for (auto* btn : {m_stbyBtn, m_bypBtn, m_panelTuneBtn}) {
        QFont keyFont = btn->font();
        keyFont.setPixelSize(px(kKeyFontDesignPx));
        btn->setFont(keyFont);
    }
    applyKeySize(f ? s : 1.0);
    fitRailCaptions();
    theme.applyStyleSheet(m_panelControls, QString());
    if (auto* row = qobject_cast<QHBoxLayout*>(m_panelControls->layout())) {
        row->setSpacing(px(6));
    }

    m_vbox->invalidate();
    // The expanded control groups were just shown or hidden, and the state
    // colouring on STBY/BYP lives in syncFromModel.
    syncFromModel();
}

void TunerApplet::applySourceIndicatorStyle(qreal scale)
{
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_sourceLabel,
        QStringLiteral("QLabel { color: {{%1}}; font-size: %2px; }")
            .arg(PeripheralConnectionSource::colorToken(
                m_directConnected ? PeripheralConnectionSource::Source::Direct
                : hasRadioRelay() ? PeripheralConnectionSource::Source::Radio
                                  : PeripheralConnectionSource::Source::Offline))
            .arg(m_floating ? qMax(1, qRound(11 * scale)) : 9));
}

bool TunerApplet::hasRadioRelay() const
{
    return m_radioConnected && m_model && !m_model->handle().isEmpty();
}

void TunerApplet::updateSourceIndicator(bool direct)
{
    m_lossAnnouncement.observe(this, direct, hasRadioRelay(), direct
        ? tr("Tuner Genius XL direct connection restored.")
        : tr("Tuner Genius XL control restored through the radio."));
    if (direct) {
        m_directFailureReason.clear();
    }
    using PeripheralConnectionSource::Source;
    const auto text = PeripheralConnectionSource::describe(
        direct ? Source::Direct : hasRadioRelay() ? Source::Radio : Source::Offline,
        QStringLiteral("TGXL"));
    const QString source = text.indicator;
    if (m_directConnected == direct && m_sourceLabel->text() == source
        && m_sourceLabel->toolTip() == m_directFailureReason
        && !m_sourceLabel->styleSheet().isEmpty()) {
        return;
    }
    m_directConnected = direct;
    m_sourceLabel->setText(source);
    m_sourceLabel->setAccessibleName(text.accessibleName);
    QString description = text.description;
    if (!m_directFailureReason.isEmpty()) {
        description += QStringLiteral(" ") + m_directFailureReason;
    }
    m_sourceLabel->setAccessibleDescription(description);
    m_sourceLabel->setToolTip(m_directFailureReason);
    applySourceIndicatorStyle(contentScale());
}

void TunerApplet::setDirectFailureReason(const QString& reason)
{
    if (m_directFailureReason == reason) {
        return;
    }
    m_directFailureReason = reason;
    updateSourceIndicator(m_directConnected);
}

void TunerApplet::setRadioModelName(const QString& model)
{
    if (m_radioModelName == model) return;
    m_radioModelName = model;
    updatePortRows();
}

void TunerApplet::setPortAFrequencyMhz(double mhz)
{
    if (qFuzzyCompare(m_portAFreqMhz + 1.0, mhz + 1.0)) return;
    m_portAFreqMhz = mhz;
    updatePortRows();
}

void TunerApplet::setRadioConnected(bool connected)
{
    if (m_radioConnected == connected) return;
    m_radioConnected = connected;
    updateSourceIndicator(m_directConnected);
    if (!connected) {
        auto* gauge = static_cast<HGauge*>(m_fwdGauge);
        gauge->setWindowPeakEnabled(true);
        gauge->setValueImmediate(0.0f);
        gauge->clearPeak();
    }
    updatePortRows();
}

void TunerApplet::layOutAlertOverlay()
{
    if (!m_alertOverlay) return;
    m_alertOverlay->setGeometry(rect());
}

void TunerApplet::calibrateNaturalHeight()
{
    // What the column costs at scale 1.0 — the figure every later scale is a
    // multiple of.
    //
    // Measured ONCE, and never revised. Re-deriving it from a scaled layout
    // feeds the scale back into its own input: rounding and the widgets' own
    // minimums stop the contents being exactly proportional to the scale, the
    // leftover lands in the divisor, and the next scale reads larger. It does
    // not settle — dragging a panel out and back and out again grew its
    // contents every round trip before this became a one-shot.
    if (m_naturalContentHeight > 1.0 || !m_vbox) return;
    applyDensityAtScale(1.0);
    m_vbox->activate();
    const qreal content = m_vbox->sizeHint().height() - kBottomGap;
    if (content > 1.0) {
        m_naturalContentHeight = content;
    }
}

int TunerApplet::fittedRailFontPx(QPushButton* btn) const
{
    if (!btn || btn->text().isEmpty()) return kRailCaptionMaxPx;
    // Before the rail has laid the button out there is no width to fit to;
    // take the full size and let the resize that follows correct it.
    if (btn->width() <= 0) return kRailCaptionMaxPx;
    const int available = btn->width() - kRailCaptionPadding;

    // Measured bold, because bold is what the sheet draws these in. The
    // widget's own font is not bold, and measuring that reports a caption
    // several pixels narrower than the one actually on screen.
    QFont probe = btn->font();
    probe.setBold(true);
    for (int px = kRailCaptionMaxPx; px > kRailCaptionMinPx; --px) {
        probe.setPixelSize(px);
        if (QFontMetrics(probe).horizontalAdvance(btn->text()) <= available) {
            return px;
        }
    }
    return kRailCaptionMinPx;
}

void TunerApplet::applyRailStyle(QPushButton* btn, const QString& base)
{
    if (!btn) return;
    m_railStyles.insert(btn, base);
    // The size goes INTO the sheet rather than onto the widget's font. A
    // style sheet's font-size beats setFont, so a caption sized by setFont
    // and then handed a sheet is silently back at the sheet's size — which is
    // how the rail's captions kept clipping after they were taught to shrink.
    // Two rules: the size first, the caller's sheet second. The second sets
    // no font-size, so it cannot undo the first.
    AetherSDR::ThemeManager::instance().applyStyleSheet(
        btn, QStringLiteral("QPushButton { font-size: %1px; } ")
                 .arg(fittedRailFontPx(btn)) + base);
}

void TunerApplet::fitRailCaptions()
{
    for (auto* btn : {m_tuneBtn, m_operateBtn}) {
        if (!btn) continue;
        const auto it = m_railStyles.constFind(btn);
        if (it == m_railStyles.constEnd()) continue;
        applyRailStyle(btn, it.value());
    }
}

void TunerApplet::applyKeySize(qreal scale)
{
    if (!m_stbyBtn || m_keySeedWidth <= 0) return;

    // All three keys are one size. The width grows from one seed — the widest
    // caption's natural width — so the narrowest caption gets the same box as
    // the widest rather than the box its own text happened to need.
    // The height is tied to the dials, so the two control groups read as one
    // row of peers at any panel size, and the width follows it at kKeyAspect.
    const int dial = qMax(1, qRound(kDialDesignDiameter * scale));
    const QSize box = panelKeySize(qRound(dial * kKeyHeightOfDial),
                                   m_keySeedWidth, scale);
    for (auto* btn : {m_stbyBtn, m_bypBtn, m_panelTuneBtn}) {
        btn->setTargetSize(box);
    }
}

QSize TunerApplet::minimumSizeHint() const
{
    if (!m_floating) return QWidget::minimumSizeHint();

    // See panelMinimumSize. Measured before it existed — an 802px panel
    // reported a 576px floor, and asking it for 392px got 576px back.
    //
    // The layout's own minimum may briefly exceed this and the contents
    // overflow for that one pass; the resize that caused it then lowers the
    // scale and they fit again.
    const qreal natural = m_naturalContentHeight > 1.0 ? m_naturalContentHeight
                                                       : kDesignHeight;
    return panelMinimumSize(kDesignWidth, natural);
}

void TunerApplet::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    layOutAlertOverlay();
    fitRailCaptions();

    // Re-derive the metrics for the new size, but only when the scale has
    // actually moved: a resize arrives for every pixel of a window drag and
    // applyDensity re-applies a dozen style sheets.
    const qreal s = contentScale();
    if (!qFuzzyCompare(s, m_appliedScale)) {
        applyDensity();
    }
}

void TunerApplet::applyAlertStyle()
{
    // The protocol carries no severity field, so it is inferred from the one
    // thing available -- the text. "Tuned ..." is the completion notice and is
    // the tuner reporting success; anything else is something the operator has
    // to act on ("LOW RF POWER" is the other one seen). Unknown text therefore
    // lands on the attention colour, which is the safe way round: a warning
    // shown as good news is worse than the reverse.
    if (!m_alertOverlay) return;
    auto& theme = AetherSDR::ThemeManager::instance();
    const QString tone = m_notice == Notice::Reading ? QStringLiteral("{{color.text.primary}}")
        : m_notice == Notice::Success ? QStringLiteral("{{color.accent.success}}")
                                      : QStringLiteral("{{color.accent.danger}}");
    // Opaque ground: the overlay has to obscure the readings under it, not
    // tint them. The applet's own darkest ground rather than a literal black,
    // so it still reads correctly under a light theme.
    const QString style = QStringLiteral(
        "QLabel { background: {{color.background.0}}; color: %1; "
        "border: none; padding: 8px; font-size: %2px; font-weight: bold; }")
        .arg(tone)
        .arg(m_floating ? 26 : 15);
    theme.applyStyleSheet(m_alertOverlay, style);
}

void TunerApplet::setAlertText(const QString& text)
{
    const QString shown = text.trimmed();
    if (m_cancelSuppressLowRf.isValid()) {
        if (m_cancelSuppressLowRf.elapsed() < kCancelLowRfSuppressMs
            && shown.compare(QLatin1String("LOW RF POWER"), Qt::CaseInsensitive) == 0) {
            // Expected consequence of dropping the radio carrier on operator
            // STOP: keep the neutral "Tune stopped" notice instead of flashing
            // a fault banner across the post-cancel window.
            return;
        }
        if (!shown.isEmpty()) {
            m_cancelSuppressLowRf.invalidate();
        }
    }
    if (m_localNoticeTimer) {
        if (shown.isEmpty() && m_localNoticeTimer->isActive()) {
            return;
        }
        m_localNoticeTimer->stop();
    }
    showAlert(shown, shown.startsWith(QLatin1String("Tuned"), Qt::CaseInsensitive)
        ? Notice::Success : Notice::Warning);
}

bool TunerApplet::usesCarrierTune() const
{
    return m_supplyTuneCarrier && m_model
        && m_model->hasDirectConnection()
        && m_model->handle().isEmpty();
}

QList<QPushButton*> TunerApplet::tuneButtons() const
{
    return {m_tuneBtn, m_panelTuneBtn};
}

void TunerApplet::activateTuneControl()
{
    if (!m_model) {
        return;
    }
    if (m_carrierTuneActive) {
        emit carrierTuneCancelRequested();
        return;
    }
    if (m_tuning) {
        m_composeTuneResult = false;
        m_model->abortTune();
        return;
    }
    if (usesCarrierTune()) {
        emit carrierTuneRequested();
        return;
    }
    m_model->autoTune();
}

void TunerApplet::updateTuneButtonState()
{
    const bool busy = m_tuning || m_carrierTuneActive;
    applyTuneButtonStyle(busy ? kTuneBusyStyle : kTuneIdleStyle);
    applyTuneButtonText(busy ? tr("STOP") : tr("TUNE"));
    const QString action = busy ? tr("Stop the auto-tune cycle") : tr("Start an auto-tune cycle");
    m_panelTuneBtn->setAccessibleDescription(action);
    m_tuneBtn->setAccessibleDescription(action);
}

void TunerApplet::setCarrierTuneActive(bool active)
{
    if (m_carrierTuneActive == active) {
        return;
    }
    m_carrierTuneActive = active;
    if (active) {
        m_cancelSuppressLowRf.invalidate();
        m_relayResultTimer->stop();
        m_relayDwellTimer->stop();
        if (m_localNoticeTimer) {
            m_localNoticeTimer->stop();
        }
        showAlert(QString(), Notice::Warning);
    }
    updateTuneButtonState();
}

void TunerApplet::notifyCarrierTuneCanceled()
{
    m_cancelSuppressLowRf.restart();
    m_relayResultTimer->stop();
    m_relayDwellTimer->stop();
    showAlert(tr("Tune stopped"), Notice::Reading);
    if (m_localNoticeTimer) {
        m_localNoticeTimer->start(kCancelNoticeDwellMs);
    }
}

void TunerApplet::showCarrierTuneNotice(const QString& message)
{
    const QString shown = message.trimmed();
    if (shown.isEmpty()) {
        return;
    }
    m_cancelSuppressLowRf.invalidate();
    m_relayResultTimer->stop();
    m_relayDwellTimer->stop();
    showAlert(shown, Notice::Warning);
    if (m_localNoticeTimer) {
        m_localNoticeTimer->start(kLocalNoticeDwellMs);
    }
}

void TunerApplet::updateSupplyCarrierActionState()
{
    if (!m_supplyCarrierAction) {
        return;
    }
    const bool radioRelayed = m_model && !m_model->handle().isEmpty();
    m_supplyCarrierAction->setEnabled(!radioRelayed);
    const QString tip = radioRelayed
        ? tr("Unavailable while the radio relays TGXL tuning directly.")
        : tr("Start the radio's tune carrier before sending TGXL autotune (for non-Flex direct connections).");
    m_supplyCarrierAction->setStatusTip(tip);
    m_supplyCarrierAction->setToolTip(tip);
}

void TunerApplet::setSupplyTuneCarrier(bool on)
{
    if (on == m_supplyTuneCarrier) {
        return;
    }
    auto& settings = AppSettings::instance();
    if (!settings.storeWritable()) {
        qCWarning(lcTuner) << "TunerApplet: cannot save supplyTuneCarrier; settings store is not writable";
        if (m_supplyCarrierAction) {
            m_supplyCarrierAction->setChecked(m_supplyTuneCarrier);
        }
        return;
    }
    auto document = readTunerAppletSettings();
    document.insert(QStringLiteral("supplyTuneCarrier"), on);
    const QString json = QString::fromUtf8(QJsonDocument(document).toJson(QJsonDocument::Compact));
    settings.setValue(kTunerAppletSettingsKey, json);
    settings.save();
    m_supplyTuneCarrier = on;
    if (m_supplyCarrierAction) {
        m_supplyCarrierAction->setChecked(m_supplyTuneCarrier);
    }
    emit supplyTuneCarrierChanged(m_supplyTuneCarrier);
}

void TunerApplet::showAlert(const QString& shown, Notice kind)
{
    if (m_alertOverlay->text() == shown && m_notice == kind) {
        return;
    }
    m_alertOverlay->setText(shown);
    m_alertOverlay->setAccessibleDescription(shown);
    m_notice = kind;
    applyAlertStyle();

    // The tuner raises the alert and later clears it with an empty frame; the
    // overlay simply follows those two, so its dwell time is whatever the
    // device chose.
    if (shown.isEmpty()) {
        m_alertOverlay->hide();
        return;
    }
    layOutAlertOverlay();
    m_alertOverlay->raise();
    m_alertOverlay->show();

    if (QAccessible::isActive()) {
        if (kind == Notice::Warning) {
            if (shown == m_lastAnnouncedFault
                && !m_faultAnnouncementElapsed.hasExpired(kRepeatedFaultIntervalMs)) {
                return;
            }
            m_lastAnnouncedFault = shown;
            m_faultAnnouncementElapsed.start();
        }
        announce(shown, kind == Notice::Warning);
    }
}

void TunerApplet::announce(const QString& message, bool assertive)
{
    QWidget* target = window();
    while (!target->isVisible() && target->parentWidget()) {
        target = target->parentWidget()->window();
    }
    if (!target->isVisible() && QApplication::activeWindow()) {
        target = QApplication::activeWindow();
    }
    QAccessibleAnnouncementEvent event(target, message);
    using Politeness = QAccessible::AnnouncementPoliteness;
    event.setPoliteness(assertive ? Politeness::Assertive : Politeness::Polite);
    QAccessible::updateAccessibility(&event);
}

void TunerApplet::announceMode()
{
    if (!m_model || !m_model->isPresent() || !m_model->hasReportedMode()) {
        m_lastMode.clear();
        return;
    }
    const QString mode = !m_model->isOperate() ? tr("Tuner standby")
        : m_model->isBypass() ? tr("Tuner bypass") : tr("Tuner operating");
    if (!m_lastMode.isEmpty() && m_lastMode != mode && QAccessible::isActive()) {
        announce(mode, false);
    }
    m_lastMode = mode;
}

void TunerApplet::updatePortRows()
{
    if (!m_portA || !m_portB) return;

    // Preferred: the tuner's own per-port readings, which arrive on the
    // direct port-9010 status. It reports what each port is actually hearing,
    // where the client can only report the one radio it happens to be
    // connected to.
    if (m_model && m_model->hasDirectConnection() && m_model->hasPortInfo()) {
        applyPortInfo(m_portA, m_model->portA());
        applyPortInfo(m_portB, m_model->portB());
        updateActivePort();
        return;
    }

    // Fallback: the Flex-relayed "amplifier" status carries no per-port block
    // at all, so without the direct connection this is the client's view of
    // its own radio rather than the tuner's report. Port A is assumed to be
    // the networked radio's, and shows its name while one is connected. What
    // is on port B — a second radio, RF sense, nothing — is not knowable on
    // this path, and neither is either port's trigger mode, so its source
    // cell is left out rather than guessed at.
    const QString modelName = m_radioModelName.trimmed();
    const bool haveRadio = m_radioConnected && !modelName.isEmpty();
    if (haveRadio) m_portA->setSourceText(modelName);
    m_portA->setSourceVisible(haveRadio);
    m_portB->setSourceVisible(false);

    const bool haveFreq = m_radioConnected && m_portAFreqMhz > 0.0;
    m_portA->setFrequencyMhz(haveFreq ? m_portAFreqMhz : 0.0);
    m_portA->setBandText(haveFreq ? BandSettings::bandForFrequency(m_portAFreqMhz)
                                  : QString());
    m_portB->setFrequencyMhz(0.0);
    m_portB->setBandText(QString());

    // Per-port bypass is only reported on the direct link. Without it a BYP
    // set by applyPortInfo() would outlive the data it came from.
    if (m_model && m_model->isOperate() && !m_model->isBypass()) {
        for (auto* row : {m_portA, m_portB}) {
            row->setStateText(QStringLiteral("OPR"));
            row->setBypassed(false);
        }
    }

    if (m_model) {
        m_portA->setPtt(m_model->pttA());
        m_portB->setPtt(m_model->pttB());
    }
    updateActivePort();
}

void TunerApplet::applyPortInfo(AccessoryPortRow* row, const TunerPortInfo& info)
{
    // flexX is only authoritative when the port uses Flex LAN tracking
    // (mode == 1). Mode 2 is CAT/CI-V; inactive ports (mode == 0) leave the
    // source cell hidden so a stale Flex nickname never labels an unused port.
    QString source;
    if (info.live && info.mode == 1) {
        source = info.source.trimmed();
    } else if (info.live && info.mode == 2) {
        source = QStringLiteral("CAT");
    }
    const bool showSource = !source.isEmpty();
    if (showSource) row->setSourceText(source);
    row->setSourceVisible(showSource);

    // freqX is kHz on the wire. The band comes from that frequency through
    // the project's own band table so both Flex LAN and CAT/CI-V sources show
    // accurate band and frequency readings.
    const double mhz = (info.live && info.freqKhz > 0.0) ? info.freqKhz / 1000.0 : 0.0;
    row->setFrequencyMhz(mhz);
    row->setBandText(mhz > 0.0 ? BandSettings::bandForFrequency(mhz) : QString());

    row->setPtt(info.ptt);

    // Reflect per-port / band-specific bypass when the tuner is operating and
    // not already in global bypass (which shows the spanning BYP indicator).
    if (m_model && m_model->isOperate() && !m_model->isBypass()) {
        row->setStateText(info.bypassed ? QStringLiteral("BYP") : QStringLiteral("OPR"));
        row->setBypassed(info.bypassed);
    }
}

void TunerApplet::updateActivePort()
{
    if (!m_portA || !m_portB) return;

    // Which port transmits is settled by matching the TX slice's antenna
    // against each port's configured one — the comparison FlexLib itself
    // makes before it will autotune (Tuner.AutoTune checks TXAnt against
    // PortAAnt/PortBAnt). The tuner's own status cannot answer it: with one
    // radio cabled to both ports, modeA and modeB both read 1 and `active`
    // never moves, so an outline driven from those lights up both rows.
    const QString tx = m_txAntenna.trimmed();
    const QString aAnt = m_model ? m_model->portAAnt().trimmed() : QString();
    const QString bAnt = m_model ? m_model->portBAnt().trimmed() : QString();

    const bool aIsTx = !tx.isEmpty() && !aAnt.isEmpty()
                       && aAnt.compare(tx, Qt::CaseInsensitive) == 0;
    const bool bIsTx = !tx.isEmpty() && !bAnt.isEmpty()
                       && bAnt.compare(tx, Qt::CaseInsensitive) == 0;

    // Neither matching means the radio is transmitting on an antenna that
    // does not run through the tuner at all — FlexLib declines to autotune in
    // exactly that case. Outlining nothing is the honest answer; outlining a
    // port would claim RF is passing through it.
    m_portA->setActive(aIsTx);
    m_portB->setActive(bIsTx);
}

void TunerApplet::setTxAntenna(const QString& antenna)
{
    if (m_txAntenna == antenna) return;
    m_txAntenna = antenna;
    updateActivePort();
}

void TunerApplet::setTunerModel(TunerModel* model)
{
    if (m_model == model) return;
    if (m_model) {
        disconnect(m_model, nullptr, this, nullptr);
    }
    m_relayResultTimer->stop();
    if (m_localNoticeTimer) {
        m_localNoticeTimer->stop();
    }
    m_cancelSuppressLowRf.invalidate();
    m_composeTuneResult = false;
    m_carrierTuneActive = false;
    m_modeAnnouncementTimer->stop();
    m_lastMode.clear();
    m_lastAnnouncedFault.clear();
    m_model = model;
    m_lossAnnouncement.reset();
    updateSupplyCarrierActionState();
    updateTuneButtonState();
    if (!m_model) return;

    connect(m_model, &TunerModel::relayConnectionLost, this, [this]() {
        if (m_radioConnected) {
            m_lossAnnouncement.report(this, false, tr("Tuner Genius XL connection lost."));
        }
    });
    connect(m_model, &TunerModel::directConnectionLost, this, [this]() {
        const bool relay = hasRadioRelay();
        m_lossAnnouncement.report(this, relay, relay
            ? tr("Tuner Genius XL direct connection lost. Control is available through the radio.")
            : tr("Tuner Genius XL connection lost."));
    });

    // State changes → refresh UI
    connect(m_model, &TunerModel::stateChanged, this, &TunerApplet::syncFromModel);
    connect(m_model, &TunerModel::presenceChanged, this, [this](bool present) {
        if (!present) {
            m_composeTuneResult = false;
            m_relayResultTimer->stop();
        }
        announceMode();
    });
    connect(m_model, &TunerModel::stateChanged, this, [this]() {
        updateSourceIndicator(m_directConnected);
    });

    // Forward power and SWR from direct TGXL connection (#625). Routed through
    // the stamped entry point so it yields to the radio-relayed AMP meters
    // while those are arriving — see setDeviceMeters.
    connect(m_model, &TunerModel::metersChanged,
            this, &TunerApplet::setDeviceMeters);

    // Enable relay bar scrolling when direct TGXL connection is active (#469)
    auto updateScrollEnabled = [this]() {
        bool on = m_model && m_model->hasDirectConnection();
        static_cast<RelayBar*>(m_c1Bar)->setScrollEnabled(on);
        static_cast<RelayBar*>(m_lBar)->setScrollEnabled(on);
        static_cast<RelayBar*>(m_c2Bar)->setScrollEnabled(on);
        m_c1Dial->setScrollEnabled(on);
        m_lDial->setScrollEnabled(on);
        m_c2Dial->setScrollEnabled(on);
    };
    connect(m_model, &TunerModel::directConnectionChanged, this, updateScrollEnabled);
    updateScrollEnabled();

    connect(m_model, &TunerModel::directConnectionChanged,
            this, &TunerApplet::updateSourceIndicator);
    updateSourceIndicator(m_model->hasDirectConnection());

    // The direct info response identifies the 3-way antenna switch.
    auto updateAntVisible = [this]() {
        const bool visible = m_model->hasDirectConnection() && m_model->hasAntennaSwitch();
        m_antContainer->setVisible(visible);
    };
    connect(m_model, &TunerModel::portsChanged, this, &TunerApplet::updatePortRows);
    // stateChanged carries the port->antenna map, which arrives after the
    // applet is first built and decides which row is outlined.
    connect(m_model, &TunerModel::stateChanged, this, &TunerApplet::updateActivePort);
    connect(m_model, &TunerModel::directConnectionChanged, this,
            [this](bool connected) {
                if (!connected) {
                    auto* gauge = static_cast<HGauge*>(m_fwdGauge);
                    gauge->setWindowPeakEnabled(true);
                    gauge->clearPeak();
                    m_powerRangeTimer->stop();
                    setPowerHighRange(false);
                    setSwrHighRange(false);
                    m_deviceMeters.invalidate();
                    updateMeterAccessibility(true);
                    // Reset antenna buttons to defaults on disconnect
                    if (m_ant1Btn) m_ant1Btn->setText(tr("ANT 1"));
                    if (m_ant2Btn) m_ant2Btn->setText(tr("ANT 2"));
                    if (m_ant3Btn) m_ant3Btn->setText(tr("ANT 3"));
                }
                updatePortRows();
            });

    // Custom antenna names from the TGXL 3-way model (v1.2.41+)
    connect(m_model, &TunerModel::antennaNamesChanged, this,
            [this](const QString& n1, const QString& n2, const QString& n3) {
                // QPushButton renders '&' as a mnemonic (Alt-accelerator). A device-
                // supplied label like "A&B Dipole" would bind Alt+B to setAntennaA,
                // collide with menu shortcuts, or both. Double the ampersand so it
                // draws as a literal '&' with no accelerator side-effect.
                auto label = [](const QString& n, const QString& fallback) {
                    return n.isEmpty() ? fallback
                                       : QString(n).replace(QLatin1Char('&'),
                                                            QStringLiteral("&&"));
                };
                if (m_ant1Btn) m_ant1Btn->setText(label(n1, tr("ANT 1")));
                if (m_ant2Btn) m_ant2Btn->setText(label(n2, tr("ANT 2")));
                if (m_ant3Btn) m_ant3Btn->setText(label(n3, tr("ANT 3")));
            });

    connect(m_model, &TunerModel::alertChanged, this, &TunerApplet::setAlertText);
    connect(m_model, &TunerModel::alertReceived, this, &TunerApplet::setAlertText);
    setAlertText(m_model->alert());

    connect(m_model, &TunerModel::pttChanged, this, [this](bool a, bool b) {
        m_portA->setPtt(a);
        m_portB->setPtt(b);
        updateAntennaButtons(m_model->antennaA());
    });

    connect(m_model, &TunerModel::directConnectionChanged, this, updateAntVisible);
    connect(m_model, &TunerModel::stateChanged, this, updateAntVisible);
    connect(m_model, &TunerModel::antennaAChanged, this, [this, updateAntVisible](int antA) {
        updateAntVisible();
        updateAntennaButtons(antA);
    });
    updateAntVisible();
    updateAntennaButtons(m_model->antennaA());

    // Tuning state changes → the key's two states. The result of a tune is
    // the overlay's to report, not the key's: the tuner sends it as text with
    // its own dwell, and a key that also flashed a number would be a second
    // place for the same reading to disagree.
    connect(m_model, &TunerModel::tuningChanged, this, [this](bool tuning) {
        m_tuning = tuning;
        // A tune starting cancels any notice still pending or standing from
        // the last one.
        m_relayResultTimer->stop();
        m_relayDwellTimer->stop();
        if (tuning) {
            m_cancelSuppressLowRf.invalidate();
            m_composeTuneResult = !m_model->hasDirectConnection();
            m_tuneStartedMs = QDateTime::currentMSecsSinceEpoch();
            m_readingAtMs = 0;
            setAlertText(QString());
            updateTuneButtonState();
        } else {
            updateTuneButtonState();
            // Only where the tuner cannot tell us itself. With the direct
            // connection up its own M| notice is on its way, and composing a
            // second one would put two results on screen for one tune.
            if (std::exchange(m_composeTuneResult, false) && m_model->isPresent()
                && !m_model->hasDirectConnection()) {
                m_relayResultTimer->start();
            }
        }
    });

    syncFromModel();
    announceMode();
}

void TunerApplet::syncFromModel()
{
    if (!m_model) return;

    // Relay bars
    m_relayC1 = m_model->relayC1();
    m_relayL  = m_model->relayL();
    m_relayC2 = m_model->relayC2();
    static_cast<RelayBar*>(m_c1Bar)->setValue(m_relayC1);
    static_cast<RelayBar*>(m_lBar)->setValue(m_relayL);
    static_cast<RelayBar*>(m_c2Bar)->setValue(m_relayC2);
    m_c1Dial->setValue(m_relayC1);
    m_lDial->setValue(m_relayL);
    m_c2Dial->setValue(m_relayC2);

    // Operate/Bypass/Standby button — 3-state display, captioned with the
    // full word. Spelled out they overflow the rail's button at the default
    // size and were once clipped mid-word ("OPERATI"); fittedRailFontPx()
    // shrinks the caption to fit instead of abbreviating it, so the operator
    // reads the same word here as on the expanded panel and the button's
    // accessible name is that word too.
    // operate=1, bypass=0 → OPERATE  (green)
    // operate=1, bypass=1 → BYPASS   (orange)
    // operate=0           → STANDBY  (amber, kStandbyActiveStyle)
    auto& theme = AetherSDR::ThemeManager::instance();
    const bool operate = m_model->isOperate();
    const bool bypass = m_model->isBypass();
    // Seeded here, not only from the tuningChanged edge: the edge is all that
    // writes it today because the applet is built before any tuner status
    // arrives, which makes this a no-op — and a latent bug the day the applet
    // is rebuilt against a model already mid-tune.
    m_tuning = m_model->isTuning();
    updateTuneButtonState();
    updateSupplyCarrierActionState();

    if (operate && !bypass) {
        m_operateBtn->setAccessibleDescription(tr("Operating. Activate for bypass."));
        m_operateBtn->setText(tr("OPERATE"));
        applyRailStyle(m_operateBtn, QStringLiteral(
            "QPushButton { background: #006030; border: 1px solid #008040; "
            "border-radius: 3px; color: {{color.text.primary}}; font-weight: bold; }"
            "QPushButton:hover { background: #007040; }"));
    } else if (operate && bypass) {
        m_operateBtn->setAccessibleDescription(tr("Bypass. Activate for standby."));
        m_operateBtn->setText(tr("BYPASS"));
        applyRailStyle(m_operateBtn, QStringLiteral(
            "QPushButton { background: #8a6000; border: 1px solid #a07000; "
            "border-radius: 3px; color: {{color.text.primary}}; font-weight: bold; }"
            "QPushButton:hover { background: #9a7000; }"));
    } else {
        m_operateBtn->setAccessibleDescription(tr("Standby. Activate to operate."));
        m_operateBtn->setText(tr("STANDBY"));
        applyRailStyle(m_operateBtn, kStandbyActiveStyle);
    }

    // Expanded presentation: the same three states, but shown as the lit key
    // plus the port area's own presentation rather than one button's caption.
    fitRailCaptions();

    theme.applyStyleSheet(m_stbyBtn, !operate ? kStandbyActiveStyle : kPanelKeyIdleStyle);
    theme.applyStyleSheet(m_bypBtn, (operate && bypass) ? kBypassActiveStyle : kPanelKeyIdleStyle);
    applyTunerStateToPorts(operate, bypass);

    updatePortRows();

    // The displayed mode has two fields that can change during one transition.
    if (!m_modeAnnouncementTimer->isActive()) {
        m_modeAnnouncementTimer->start();
    }
}

void TunerApplet::applyTunerStateToPorts(bool operate, bool bypass)
{
    // Standby takes the whole area — with the tuner out of circuit, the
    // strips have nothing live left to report.
    const bool standby = !operate;
    m_standbyBanner->setVisible(standby);
    m_portLiveBox->setVisible(!standby);
    if (standby) return;

    // Bypass is tuner-wide, so it shows once beside both strips and the
    // per-port state cell goes empty rather than repeating it. The frequency
    // is still correct but is no longer being matched, so it reads in the
    // bypass colour.
    m_bypassSpan->setVisible(bypass);
    for (auto* row : {m_portA, m_portB}) {
        row->setStateText(bypass ? QString() : QStringLiteral("OPR"));
        row->setBypassed(bypass);
    }
}

bool TunerApplet::cycleOperateFromShortcut()
{
    if (!m_model || !m_model->isPresent()) {
        return false;
    }
    cycleOperateState();
    return true;
}

void TunerApplet::cycleOperateState()
{
    if (!m_model) return;

    // Cycle: OPERATE → BYPASS → STANDBY → OPERATE
    if (m_model->isOperate() && !m_model->isBypass()) {
        // Currently OPERATE → go to BYPASS
        m_model->setBypass(true);
    } else if (m_model->isOperate() && m_model->isBypass()) {
        // Currently BYPASS → go to STANDBY. Operate first, for the same
        // reason as the STBY key's.
        m_model->setOperateAndBypass(false, false, /*operateFirst=*/true);
    } else {
        // Currently STANDBY → go to OPERATE
        m_model->setOperateAndBypass(true, false, /*operateFirst=*/false);
    }
}

void TunerApplet::setRadioMeters(float fwdPower, float swr)
{
    // The relay yields while the tuner's own status is fresh: the direct path runs
    // at 60 Hz keyed and carries the device peak field, which the relay lacks.
    if (m_deviceMeters.isValid()
            && m_deviceMeters.elapsed() < kRelayMeterFreshnessMs) {
        return;
    }
    // Either meter can emit the pair with the other value cached. Require
    // both timestamps from this cycle and retain the last powered sample.
    if (m_meter && (m_composeTuneResult || m_relayResultTimer->isActive())
        && std::isfinite(fwdPower) && fwdPower >= 5.0f && std::isfinite(swr) && swr >= 1.0f) {
        const qint64 stamp = qMin(m_meter->tgxlSwrUpdatedAtMs(), m_meter->tgxlFwdPowerUpdatedAtMs());
        if (stamp > m_tuneStartedMs) {
            m_readingAtMs = stamp;
            m_relaySwr = swr;
        }
    }
    updateMeters(fwdPower, swr);
}

void TunerApplet::setDeviceMeters(float fwdPower, float swr, float fwdPeak, float maxPower)
{
    // The authority whenever it is connected. The relay above takes over
    // within kRelayMeterFreshnessMs of this going quiet, so a station with no
    // direct connection, or one that drops, still gets a meter.
    m_deviceMeters.restart();
    updateMeters(fwdPower, swr, fwdPeak, maxPower);
}

void TunerApplet::updateMeters(float fwdPower, float swr, float fwdPeak, float /*maxPower*/)
{
    m_fwdPower = fwdPower;
    m_swr = swr;
    // Active antenna button turns red while transmitting. Threshold matches
    // the meter label floor so both react to the same power level. Only
    // update the button on the edge — setStyleSheet at 60 Hz while keyed
    // is unnecessary churn. m_antTxActive is read in updateAntennaButtons.
    if (fwdPower >= 5.0f && !m_antTxActive) {
        m_antTxActive = true;
        if (m_ant1Btn) updateAntennaButtons(m_model ? m_model->antennaA() : -1);
    }
    auto* powerGauge = static_cast<HGauge*>(m_fwdGauge);
    if (m_fixedPowerRange) {
        m_powerRangeTimer->stop();
    } else if (fwdPower >= 0.5f) {
        m_powerRangeTimer->stop();
        if (!m_powerHighRange && fwdPower > 200.0f) {
            setPowerHighRange(true);
        }
    } else if (m_powerHighRange && !m_powerRangeTimer->isActive()) {
        m_powerRangeTimer->start();
    }
    if (fwdPeak < 0.0f) {
        powerGauge->setWindowPeakEnabled(true);
    }
    powerGauge->setValue(fwdPower);
    auto* swrGauge = static_cast<HGauge*>(m_swrGauge);
    if (swr == 1.0f) {
        if (m_swrHighRange) {
            setSwrHighRange(false);
        }
    } else if (fwdPower >= 5.0f && !m_swrHighRange && swr > 3.0f) {
        setSwrHighRange(true);
    }
    // At idle, 0 dB return loss means no usable SWR measurement, not a full red bar.
    if (fwdPower >= 5.0f) {
        swrGauge->setValue(swr);
    } else {
        swrGauge->setValueImmediate(1.0f);
    }
    // MAX stays parsed in the model, but is not displayed until hardware settles its meaning.
    // Use the device's own peak when present: `fwd` is a sparse instant sample
    // (on voice it mostly reads near zero while `peak` reads the envelope). The
    // device peak owns the external-peak mode while direct telemetry is present;
    // the relay path has no peak and windows over fwdPower.
    if (fwdPeak >= 0.5f) {
        powerGauge->setExternalPeak(fwdPeak);
    } else if (fwdPeak >= 0.0f) {
        powerGauge->clearPeak();
    }
    updateValueLabels();
    updateMeterAccessibility();
}

void TunerApplet::setPowerHighRange(bool high)
{
    m_powerHighRange = !m_fixedPowerRange && high;
    auto* gauge = static_cast<HGauge*>(m_fwdGauge);
    gauge->setTickLabelCollisionAvoidanceEnabled(m_fixedPowerRange);
    if (m_fixedPowerRange) {
        gauge->setRange(0.0f, 600.0f, 500.0f,
            {{0, "0"}, {200, "200"}, {400, "400"}, {600, "600"}}, 400.0f);
    } else if (high) {
        gauge->setRange(0.0f, 2000.0f, 1500.0f,
            {{0, "0"}, {500, "500"}, {1000, "1K"}, {1500, "1K5"}, {2000, "2K"}}, 1000.0f);
    } else {
        gauge->setRange(0.0f, 200.0f, 125.0f,
            {{0, "0"}, {50, "50"}, {100, "100"}, {150, "150"}, {200, "200"}}, 80.0f);
    }
}

void TunerApplet::setFixedPowerRange(bool fixed)
{
    if (fixed == m_fixedPowerRange) {
        return;
    }
    auto& settings = AppSettings::instance();
    if (!settings.storeWritable()) {
        qWarning() << "TunerApplet: cannot save power range; settings store is not writable";
        m_powerAutoAction->setChecked(!m_fixedPowerRange);
        m_power600Action->setChecked(m_fixedPowerRange);
        return;
    }
    auto document = readTunerAppletSettings();
    document.insert(QStringLiteral("powerRange"), fixed ? QStringLiteral("fixed600") : QStringLiteral("auto"));
    const QString json = QString::fromUtf8(QJsonDocument(document).toJson(QJsonDocument::Compact));
    settings.setValue(kTunerAppletSettingsKey, json);
    settings.save();
    m_fixedPowerRange = fixed;
    m_powerRangeTimer->stop();
    setPowerHighRange(!fixed && m_fwdPower > 200.0f);
    updateMeterAccessibility(true);
}

void TunerApplet::setSwrHighRange(bool high)
{
    m_swrHighRange = high;
    auto* gauge = static_cast<HGauge*>(m_swrGauge);
    if (high) {
        gauge->setRange(1.0f, 10.0f, 2.5f,
            {{1.0f, "1.0"}, {3.0f, "3.0"}, {5.0f, "5.0"}, {7.0f, "7.0"}, {10.0f, "10.0"}}, 1.5f);
    } else {
        gauge->setRange(1.0f, 3.0f, 2.5f,
            {{1.0f, "1.0"}, {1.5f, "1.5"}, {2.0f, "2.0"}, {2.5f, "2.5"}, {3.0f, "3.0"}}, 1.5f);
    }
}

void TunerApplet::updateMeterAccessibility(bool force)
{
    if (!force && m_accessibleReadoutClock.isValid()
            && m_accessibleReadoutClock.elapsed() < kMeterReadoutUpdateMs) {
        return;
    }
    m_accessibleReadoutClock.restart();
    const QString power = tr("Forward power %1 W; full scale %2 W.")
        .arg(m_fwdPower, 0, 'f', 0).arg(m_fixedPowerRange ? 600 : m_powerHighRange ? 2000 : 200);
    const QString swr = m_fwdPower >= 5.0f
        ? tr("SWR %1:1; full scale %2:1.").arg(m_swr, 0, 'f', 2).arg(m_swrHighRange ? 10 : 3)
        : tr("SWR unavailable below 5 W; full scale %1:1.").arg(m_swrHighRange ? 10 : 3);
    m_fwdGauge->setAccessibleDescription(power);
    m_pwrLabel->setAccessibleDescription(power);
    m_swrGauge->setAccessibleDescription(swr);
    m_swrLabel->setAccessibleDescription(swr);
}

void TunerApplet::updateValueLabels()
{
    if (m_fwdPower >= 5.0f) {
        m_labelClearTimer->stop();
        m_labelShowing = true;
        // The bar animates at the full rate; the digits do not. At the
        // transmit poll rate the text would change tens of times a second,
        // which is not readable -- same reason the client meters throttle
        // their readout to kMeterReadoutUpdateMs.
        if (m_readoutClock.isValid()
            && m_readoutClock.elapsed() < kMeterReadoutUpdateMs) {
            return;
        }
        m_readoutClock.restart();
        m_pwrLabel->setText(QStringLiteral("PWR  %1").arg(static_cast<int>(m_fwdPower)));
        m_swrLabel->setText(QStringLiteral("SWR  %1:1").arg(m_swr, 0, 'f', 1));
    } else if (m_labelShowing && !m_labelClearTimer->isActive()) {
        // Power dropped — start hold window before blanking
        m_labelClearTimer->start();
    }
}

void TunerApplet::updateAntennaButtons(int antA)
{
    // antA is 0-indexed: 0=ANT1, 1=ANT2, 2=ANT3
    static constexpr const char* kDefault =
        "QPushButton { background: #1a2a3a; border: 1px solid #205070; "
        "border-radius: 3px; color: #c8d8e8; font-size: 10px; font-weight: bold; }"
        "QPushButton:hover { background: #204060; }";
    static constexpr const char* kActive =
        "QPushButton { background: #006030; border: 1px solid #008040; "
        "border-radius: 3px; color: #ffffff; font-size: 10px; font-weight: bold; }";
    // Mirror the hardware display: the active antenna button turns red while
    // the radio is transmitting through the tuner.
    static constexpr const char* kActiveTx =
        "QPushButton { background: {{color.highlight.tx}}; border: 1px solid {{color.highlight.tx}}; "
        "border-radius: 3px; color: {{color.highlight.fg}}; font-size: 10px; font-weight: bold; }";

    // m_antTxActive covers TCI-only setups where the TGXL hardware interlock
    // cable is not wired (pttA/pttB stay 0); the ptt fallback covers setups
    // that DO have the cable — both paths yield the same visual outcome.
    const bool transmitting = m_antTxActive
        || (m_model && (m_model->pttA() || m_model->pttB()));
    const char* activeStyle = transmitting ? kActiveTx : kActive;
    auto& theme = AetherSDR::ThemeManager::instance();
    theme.applyStyleSheet(m_ant1Btn, antA == 0 ? activeStyle : kDefault);
    theme.applyStyleSheet(m_ant2Btn, antA == 1 ? activeStyle : kDefault);
    theme.applyStyleSheet(m_ant3Btn, antA == 2 ? activeStyle : kDefault);
}

} // namespace AetherSDR

// RelayBar has Q_OBJECT in a header-only class — include MOC output here
#include "moc_HGauge.cpp"
