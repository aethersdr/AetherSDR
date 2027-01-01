#include "RxApplet.h"
#include "AudioButtonIcon.h"
#include <QScopeGuard>
#include "AntennaChoiceGate.h"
#include "StationAntennaMenu.h"
#include "SplitAudioProfile.h"
#include "AgcModeAvailability.h"
#include "AgcGainText.h"
#include "ControlAvailabilityRegistry.h"
#include "ModeFilterPresets.h"
#include "models/ModeVocabulary.h"
#include "ScopedChildWidget.h"
#include "gui/CtcssToneLabel.h"

#include "gui/FilterStepMath.h"
#include "gui/FmTonePresentation.h"
#include "FilterPassbandWidget.h"
#include "VoiceModeGate.h"   // isCwMode() — one CW-mode list, not thirteen
#include "FrequencyEntryParser.h"
#include "GuardedSlider.h"
#include "SquelchSlider.h"
#include "CenterMarkSlider.h"
#include "ComboStyle.h"
#include "ModeFamily.h"
#include "InteractionSettings.h"
#include "SliceColorManager.h"
#include "SliceLabel.h"
#include "core/DigitalVoiceFeature.h"
#include "core/KiwiSdrManager.h"
#include "core/KiwiSdrProtocol.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "Theme.h"
#include "models/TransmitModel.h"

#include <QPushButton>
#include <QSlider>
#include <QLabel>
#include <QLineEdit>
#include <QStackedWidget>
#include <QComboBox>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFrame>
#include <QGridLayout>
#include <QMenu>
#include <QToolTip>
#include <QApplication>
#include <QToolButton>
#include <QButtonGroup>
#include <QSpinBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include "core/AppSettings.h"
#include <QAction>
#include <QAccessible>
#include <QFontMetrics>
#include <QPainter>
#include <QPointer>
#include <QWheelEvent>
#include <QKeyEvent>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QPainterPath>
#include <QDoubleSpinBox>
#include <QDir>
#include <algorithm>
#include <cmath>
#include <limits>
#include "core/ThemeManager.h"
#include "FreqLineEdit.h"

// Button that paints a solid left- or right-pointing triangle.
class TriBtn : public QPushButton {
public:
    enum Dir { Left, Right };
    explicit TriBtn(Dir dir, QWidget* parent = nullptr)
        : QPushButton(parent), m_dir(dir)
    {
        setFlat(false);
        setFixedSize(22, 22);
        AetherSDR::ThemeManager::instance().applyStyleSheet(this, "QPushButton { background: {{color.tile.key|color.background.1}}; border: 1px solid {{color.tile.keyEdge|color.background.1}}; "
            "border-radius: 3px; padding: 0; margin: 0; min-width: 0; min-height: 0; }"
            "QPushButton:hover { background: {{color.tile.keyHover|color.background.1}}; }"
            "QPushButton:pressed { background: {{color.tile.on|color.accent}}; }");
    }
protected:
    void paintEvent(QPaintEvent* ev) override {
        QPushButton::paintEvent(ev);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setBrush(isDown() ? QColor(0, 0, 0) : QColor(0xc8, 0xd8, 0xe8));
        p.setPen(Qt::NoPen);
        const int cx = width() / 2, cy = height() / 2;
        QPolygon tri;
        if (m_dir == Left)
            tri << QPoint(cx - 5, cy) << QPoint(cx + 4, cy - 5) << QPoint(cx + 4, cy + 5);
        else
            tri << QPoint(cx + 5, cy) << QPoint(cx - 4, cy - 5) << QPoint(cx - 4, cy + 5);
        p.drawPolygon(tri);
    }
private:
    Dir m_dir;
};

namespace AetherSDR {

// ─── Helpers ──────────────────────────────────────────────────────────────────

static QString percentText(int value)
{
    return QStringLiteral("%1%").arg(value);
}

// ── Style constants (matching docs/style/applet-style-guide.md) ───────────────
//
// Templates: apply them with ThemeManager::applyStyleSheet(), so the buttons
// take their applet's theme scope and follow a theme change.

static const QString& kButtonBase()
{
    static const QString s = QStringLiteral(
        "QPushButton { background: {{color.tile.key|color.background.1}}; "
        "border: 1px solid {{color.tile.keyEdge|color.background.2}}; "
        "border-radius: 3px; color: {{color.tile.keyInk|color.text.primary}}; "
        "font-size: 10px; font-weight: bold; padding: 1px 2px; }"
        "QPushButton:hover { background: {{color.tile.keyHover|color.background.2}}; }");
    return s;
}

static constexpr const char* kDimLabelStyle =
    "QLabel { color: {{color.tile.muted|#8090a0}}; font-size: 11px; }";

static const QString& kBlueActive()
{
    static const QString s = QStringLiteral(
        "QPushButton:checked { background: {{color.tile.on|color.accent.dim}}; "
        "color: {{color.tile.onInk|color.text.primary}}; "
        "border: 1px solid {{color.tile.onEdge|color.accent.bright}}; }");
    return s;
}

static const QString kIdleSliceBadge =
    "QLabel { background: {{color.background.2}}; color: {{color.text.primary}}; "
    "border-radius: 3px; font-weight: bold; font-size: 11px; }";

// A slice key: the slice's color on a dark key, filled with it when selected.
static QString sliceButtonStyle(const QString& color)
{
    return QStringLiteral(
        "QToolButton { background: {{color.tile.key|#2a2a2a}}; color: %1; border: 1px solid %1; "
        "border-radius: 3px; font-weight: bold; font-size: 10px; padding: 0; }"
        "QToolButton:checked { background: %1; color: #000000; }"
        "QToolButton:disabled { background: {{color.tile.clear|#1a1a1a}}; color: {{color.tile.off|#444444}}; "
        "border-color: {{color.tile.line|#333333}}; }"
        "QToolButton[slotState=\"foreign\"] { background: {{color.tile.key|#1f1f1f}}; "
        "color: {{color.tile.muted|#707070}}; border-color: {{color.tile.keyEdge|#555555}}; }")
        .arg(color);
}

static const QString kGreenActive =
    "QPushButton:checked { background-color: {{color.tile.good|#006040}}; color: {{color.tile.goodInk|#00ff88}}; "
    "border: 1px solid {{color.tile.goodEdge|#00a060}}; }";

static const QString kDisabledBtn =
    "QPushButton:disabled { background-color: {{color.tile.clear|#1a1a2a}}; color: {{color.tile.off|#556070}}; "
    "border: 1px solid {{color.tile.line|#2a3040}}; }";

static const QString kAmberActive =
    "QPushButton:checked { background-color: {{color.tile.warn|#604000}}; color: {{color.tile.warnInk|#ffb800}}; "
    "border: 1px solid {{color.tile.warnEdge|#906000}}; }";

static bool likelyTxAntennaFallbackToken(const QString& token)
{
    const QString upper = token.toUpper();
    if (upper.startsWith(QStringLiteral("RX")))
        return false;
    return upper.startsWith(QStringLiteral("ANT"))
        || upper.startsWith(QStringLiteral("TX"))
        || upper == QStringLiteral("XVTR");
}


// ── Per-mode filter widths and step sizes (from SmartSDR) ─────────────────────

struct ModeSettings {
    QVector<int> filterWidths;   // Hz — empty means no filter presets (FM modes)
    QVector<int> stepSizes;      // Hz
};

static const ModeSettings& modeSettingsFor(const QString& mode)
{
    // USB / LSB (default) — first 6 of VfoWidget's 8 presets
    static const ModeSettings ssbSettings{
        {1800, 2100, 2400, 2700, 2900, 3300},
        {1, 10, 50, 100, 500, 1000, 2000, 3000}
    };
    // AM / SAM — double-sideband: width split ±half around carrier
    static const ModeSettings amSettings{
        {5600, 6000, 8000, 10000, 12000, 14000},
        {250, 500, 2500, 3000, 5000, 9000, 10000}
    };
    // CW — first 6 of VfoWidget's 8 presets
    static const ModeSettings cwSettings{
        {50, 100, 250, 400, 500, 600},
        {1, 5, 10, 50, 100, 200, 400}
    };
    // DIGL / DIGU
    static const ModeSettings digSettings{
        {100, 300, 600, 1000, 1500, 2000},
        {1, 5, 10, 20, 100, 250, 500, 1000}
    };
    // RAD2 — first 6 of ModeFilters::widthsForMode(); narrower cuts the modem
    static const ModeSettings rad2Settings{
        {1400, 1600, 1800, 2000, 2400, 3000},
        {1, 5, 10, 20, 100, 250, 500, 1000}
    };
    // RTTY
    static const ModeSettings rttySettings{
        {250, 300, 350, 400, 500, 1000},
        {1, 5, 10, 20, 100, 250, 500, 1000}
    };
    // FM / NFM / DFM — no filter presets
    static const ModeSettings fmSettings{
        {},
        {50, 250, 500, 2500, 3000, 5000, 10000, 12500}
    };

    if (mode == "USB" || mode == "LSB")  return ssbSettings;
    if (isAmFamilyMode(mode))            return amSettings;
    if (isCwMode(mode))                  return cwSettings;
    if (mode == "RAD2")                  return rad2Settings;
    if (ModeFamily::isDigital(mode))     return digSettings;
    if (isRttyMode(mode))                return rttySettings;
    if (ModeFilters::isFmMode(mode) || mode == "DFM") {
        return fmSettings;
    }
    if (mode.startsWith("FDV"))          return digSettings;  // FreeDV digital voice
    return ssbSettings;  // fallback for unknown modes
}

// Small checkable button used throughout the applet.
static QPushButton* mkToggle(const QString& text, QWidget* parent = nullptr,
                             const QString& activeStyle = QString())
{
    auto* b = new QPushButton(text, parent);
    b->setCheckable(true);
    b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    b->setFixedHeight(20);
    ThemeManager::instance().applyStyleSheet(b, kButtonBase() + activeStyle);
    return b;
}

static QPushButton* mkLeft(QWidget* parent = nullptr)  { return new TriBtn(TriBtn::Left,  parent); }
static QPushButton* mkRight(QWidget* parent = nullptr) { return new TriBtn(TriBtn::Right, parent); }

// ─── Construction ─────────────────────────────────────────────────────────────

RxApplet::RxApplet(QWidget* parent) : QWidget(parent)
{
    theme::setContainer(this, QStringLiteral("applet/rx"));
    // Slider fill at applet/rx scope (green semantic — receive is passive).
    AetherSDR::ThemeManager::instance().applyStyleSheet(this,
        "QSlider::sub-page:horizontal { background: {{color.slider.foreground}}; }"
        "QSlider::sub-page:vertical   { background: {{color.slider.foreground}}; }");
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    // m_sqlManualLevel is only the fallback for when no slice is attached;
    // it takes its class-default (20) here. Squelch is radio-authoritative
    // (AGENTS.md "do NOT persist") — no AppSettings seed (#4592).
    m_accessibleFrequencyTimer.setSingleShot(true);
    connect(&m_accessibleFrequencyTimer, &QTimer::timeout, this, [this]() {
        if (!QAccessible::isActive() || !m_freqLabel) {
            return;
        }
        if (m_pendingAccessibleFrequencyText == m_lastAccessibleFrequencyText) {
            return;
        }
        m_lastAccessibleFrequencyText = m_pendingAccessibleFrequencyText;
        QAccessibleValueChangeEvent event(m_freqLabel,
                                          m_pendingAccessibleFrequencyText);
        QAccessible::updateAccessibility(&event);
    });
    buildUI();
}

void RxApplet::buildUI()
{
    // Outer layout: title bar flush to edges, then padded content below.
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto* inner = new QWidget;
    auto* root = new QVBoxLayout(inner);
    root->setContentsMargins(4, 2, 4, 2);
    root->setSpacing(2);
    outer->addWidget(inner);

    // ── Slice tab toggle row (populated later by setMaxSlices) ──────────
    {
        m_sliceTabRow = new QWidget;
        m_sliceTabRow->setVisible(false);  // hidden until setMaxSlices called
        auto* tabLayout = new QHBoxLayout(m_sliceTabRow);
        tabLayout->setContentsMargins(0, 0, 0, 0);
        tabLayout->setSpacing(2);
        m_sliceGroup = new QButtonGroup(this);
        m_sliceGroup->setExclusive(true);
        tabLayout->addStretch();

        root->addWidget(m_sliceTabRow);
    }

    // ── Header: slice badge | lock | RX ant | TX ant | filter width | QSK ──
    {
        auto* row = new QHBoxLayout;
        m_headerRow = row;
        row->setSpacing(3);

        // Slice letter badge (A/B/C/D)
        m_sliceBadge = new QLabel("A");
        m_sliceBadge->setFixedSize(20, 20);
        m_sliceBadge->setAlignment(Qt::AlignCenter);
        m_sliceBadge->setTextFormat(Qt::RichText);  // slice letter may be HTML (#2606)
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_sliceBadge, kIdleSliceBadge);
        row->addWidget(m_sliceBadge);

        // Tune-lock toggle (🔓 unlocked / 🔒 locked)
        m_lockBtn = new QPushButton("\U0001F513");  // 🔓
        m_lockBtn->setCheckable(true);
        m_lockBtn->setFixedSize(20, 20);
        m_lockBtn->setFlat(true);
        ThemeManager::instance().applyStyleSheet(m_lockBtn,
            "QPushButton { font-size: 13px; padding: 0; }"
            "QPushButton:checked { color: {{color.tile.accent|#4488ff}}; }");
        connect(m_lockBtn, &QPushButton::toggled, this, [this](bool locked) {
            m_lockBtn->setText(locked ? "\U0001F512" : "\U0001F513");
            if (m_slice) m_slice->setLocked(locked);
        });
        row->addWidget(m_lockBtn);

        // RX antenna dropdown (blue text, no border)
        m_rxAntBtn = new QPushButton("ANT1");
        m_rxAntBtn->setFlat(true);
        m_rxAntBtn->setFixedHeight(20);
        ThemeManager::instance().applyStyleSheet(m_rxAntBtn,
            "QPushButton { color: {{color.tile.accent|#4488ff}}; background: transparent; border: none; "
            "font-size: 10px; font-weight: bold; padding: 0 2px; }"
            "QPushButton:hover { color: {{color.tile.accent|#66aaff}}; }");
        connect(m_rxAntBtn, &QPushButton::clicked, this, [this] {
            if (!m_slice) {
                return;
            }
            QPointer<SliceModel> slice = m_slice;
            const QVector<StationAntennaView> stations =
                m_radioModel ? m_radioModel->stationAntennaViews() : QVector<StationAntennaView>{};
            const bool station = !stations.isEmpty();
            const bool published = !slice->rxAntennaList().isEmpty()
                || (m_radioModel && !m_radioModel->antennaList().isEmpty());
            // Nothing real to choose -- the radio published no port and no
            // Kiwi receiver or station switch is on offer: refuse visibly
            // instead of opening a menu of invented ANT1/ANT2 (AntennaChoiceGate.h).
            {
                const bool connected = m_radioModel && m_radioModel->isConnected();
                const bool virtualAntennas = m_kiwiSdrManager
                    && !m_kiwiSdrManager->virtualAntennaTokens().isEmpty();
                if (rxAntennaChoiceRefused(connected, published, virtualAntennas,
                                           station)) {
                    emit antennaChoiceRefused(false);
                    return;
                }
            }
            const QString cur = slice->rxAntenna();
            // A station switch with no radio port beside it is the whole list.
            QStringList menuOptions = withKiwiReceivers(
                published || !station ? rxAntennaOptions() : QStringList{});
            if (menuOptions.isEmpty() && !station) {
                menuOptions << QStringLiteral("ANT1") << QStringLiteral("ANT2");
            }
            const QString activeKiwiProfile =
                m_kiwiSdrManager
                    ? m_kiwiSdrManager->assignedProfileForSlice(slice->sliceId())
                    : QString();
            QMenu* menu = new QMenu(m_rxAntBtn);
            // The label is antennaMenuLabel() — an alias or KiwiSDR profile
            // name — so the per-action tooltip is the only place the raw
            // ANT1/RX_A token is legible.  Qt discards it unless the menu opts
            // in (#5546).
            menu->setToolTipsVisible(true);
            connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
            for (const QString& ant : menuOptions) {
                QAction* act = menu->addAction(antennaMenuLabel(ant, menuOptions));
                act->setData(ant);
                act->setCheckable(true);
                const QString profileId = m_kiwiSdrManager
                    ? m_kiwiSdrManager->profileIdForVirtualAntennaToken(ant)
                    : QString();
                act->setChecked(profileId.isEmpty()
                    ? ant == cur && activeKiwiProfile.isEmpty()
                    : profileId == activeKiwiProfile);
                act->setToolTip(ant);
                act->setStatusTip(ant);
            }
            // A Kiwi receiver on this slice is what it hears: no switch port is checked.
            addStationAntennaMenus(*menu, stations, false, activeKiwiProfile.isEmpty());
            connect(menu, &QMenu::triggered, this, [this, slice](QAction* sel) {
                if (!sel || !slice) {
                    return;
                }
                const QString token = sel->data().toString();
                if (const auto pick = stationAntennaPickFrom(sel->data())) {
                    const QString refusal = m_radioModel
                        ? m_radioModel->selectStationAntenna(pick->id, pick->token, false)
                        : QString();
                    // Only a pick that was taken ends the slice's Kiwi receiver.
                    if (refusal.isEmpty()) {
                        emit flexRxAntennaSelected(slice->sliceId());
                    } else {
                        showStationAntennaRefusal(m_rxAntBtn, refusal);
                    }
                    return;
                }
                const QString profileId = m_kiwiSdrManager
                    ? m_kiwiSdrManager->profileIdForVirtualAntennaToken(token)
                    : QString();
                if (!profileId.isEmpty()) {
                    emit kiwiRxAntennaSelected(slice->sliceId(), profileId);
                } else {
                    emit flexRxAntennaSelected(slice->sliceId());
                    if (slice->rxAntenna() != token) { slice->setRxAntenna(token); }
                }
            });
            menu->popup(
                m_rxAntBtn->mapToGlobal(QPoint(0, m_rxAntBtn->height())));
        });
        row->addWidget(m_rxAntBtn);

        // TX antenna dropdown (red text, no border)
        m_txAntBtn = new QPushButton("ANT1");
        m_txAntBtn->setFlat(true);
        m_txAntBtn->setFixedHeight(20);
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_txAntBtn, "QPushButton { color: {{color.accent.danger}}; background: transparent; border: none; "
            "font-size: 10px; font-weight: bold; padding: 0 2px; }"
            "QPushButton:hover { color: #ff6666; }");
        connect(m_txAntBtn, &QPushButton::clicked, this, [this] {
            // TX has no Kiwi escape: a virtual receiver never transmits.
            const QVector<StationAntennaView> stations =
                m_radioModel ? m_radioModel->stationAntennaViews() : QVector<StationAntennaView>{};
            const bool station = !stations.isEmpty();
            const bool published = m_slice
                && (!m_slice->txAntennaList().isEmpty()
                    || (m_radioModel && !m_radioModel->antennaList().isEmpty()));
            if (m_slice) {
                const bool connected = m_radioModel && m_radioModel->isConnected();
                if (txAntennaChoiceRefused(connected, published, station)) {
                    emit antennaChoiceRefused(true);
                    return;
                }
            }
            const QPointer<RxApplet> self(this);
            const QPointer<SliceModel> slice(m_slice);
            const QPointer<QPushButton> button(m_txAntBtn);
            ScopedChildWidget<QMenu> menuOwner(this);
            QMenu& menu = *menuOwner.get();
            menu.setToolTipsVisible(true);  // raw token behind the alias (#5546)
            const QString cur = m_slice ? m_slice->txAntenna() : "";
            const QStringList options =
                published || !station ? txAntennaOptions() : QStringList{};
            for (const QString& ant : options) {
                QAction* act = menu.addAction(antennaMenuLabel(ant, options));
                act->setData(ant);
                act->setCheckable(true);
                act->setChecked(ant == cur);
                act->setToolTip(ant);
                act->setStatusTip(ant);
            }
            addStationAntennaMenus(menu, stations, true);
            const QAction* sel = menu.exec(
                m_txAntBtn->mapToGlobal(QPoint(0, m_txAntBtn->height())));
            if (!self || !menuOwner || !button || !slice
                || self->m_slice != slice.data() || !sel) {
                return;
            }
            const QString token = sel->data().toString();
            if (const auto pick = stationAntennaPickFrom(sel->data())) {
                const QString refusal = self->m_radioModel
                    ? self->m_radioModel->selectStationAntenna(pick->id, pick->token, true)
                    : QString();
                if (!refusal.isEmpty()) {
                    showStationAntennaRefusal(button, refusal);
                }
                return;
            }
            slice->setTxAntenna(token);
        });
        row->addWidget(m_txAntBtn);

        row->addStretch(1);

        // Filter width and QSK share the antenna controls' font and row height.
        m_filterWidthLbl = new QLabel("2.7K");
        m_filterWidthLbl->setFixedHeight(20);
        m_filterWidthLbl->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        m_filterWidthLbl->setAlignment(Qt::AlignCenter);
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_filterWidthLbl, "QLabel { color: {{color.accent.bright}}; font-size: 10px; font-weight: bold; }");
        row->addWidget(m_filterWidthLbl);

        // QSK indicator (read-only — controlled via CW applet Breakin button)
        m_qskBtn = new QPushButton("QSK");
        m_qskBtn->setCheckable(true);
        m_qskBtn->setFlat(true);
        m_qskBtn->setFixedHeight(20);
        m_qskBtn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        m_qskBtn->setEnabled(false);
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_qskBtn, "QPushButton { color: {{color.tile.keyInk|color.text.secondary}}; background: transparent; border: none; "
            "font-size: 10px; font-weight: bold; padding: 0 2px; }"
            "QPushButton:checked { color: #ffb800; }");
        row->addWidget(m_qskBtn);

        root->addLayout(row);
    }

    // ── Frequency row ──────────────────────────────────────────────────────
    {
        m_freqRow = new QHBoxLayout;
        m_freqRow->setContentsMargins(0, 0, 0, 0);
        m_freqRow->setSpacing(0);

        // TX slice indicator badge — click to set this slice as TX
        m_txBadge = new QPushButton("TX");
        m_txBadge->setFixedSize(20, 20);
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_txBadge, "QPushButton { background: {{color.meter.bar.fill}}; color: {{color.tile.keyInk|color.text.primary}}; "
            "border-radius: 3px; border: none; font-weight: bold; font-size: 10px;"
            " padding: 0px; margin: 0px; }"
            "QPushButton:hover { background: {{color.tile.keyHover|color.background.3}}; }");
        connect(m_txBadge, &QPushButton::clicked, this, [this] {
            if (m_slice) m_slice->setTxSlice(!m_slice->isTxSlice());
        });
        m_freqRow->addWidget(m_txBadge);
        m_freqRow->addSpacing(4);

        // Mode selector combo
        m_modeCombo = new GuardedComboBox;
        m_modeCombo->setFixedHeight(20);
        m_modeCombo->setMaxVisibleItems(20);   // every mode without scrolling
        m_modeCombo->addItems(filterUnavailableDigitalVoiceModes(
            {"USB", "LSB", "CW", "AM", "SAM", "FM",
             "NFM", "DFM", "DSTR", "DIGU", "DIGL", "RTTY"}));
        AetherSDR::applyComboStyle(m_modeCombo);
        m_modeCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        connect(m_modeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int) {
            if (m_modeCombo->signalsBlocked()) return;
            QString mode = m_modeCombo->currentText();
            // Selecting a real radio mode tears down the WFM software-demod
            // overlay if it was running on this slice. ("WFM" is never an
            // entry in m_modeCombo — it is toggled from the VFO-flag WFM
            // button — so there is no "turn WFM on" branch here.)
            emit wfmActivated(false, m_slice ? m_slice->sliceId() : -1);
            if (!m_slice) { return; }
            m_slice->setMode(mode);
            // Refused (RAD2 while another program provides it): show what it is in.
            const int actual = m_modeCombo->findText(m_slice->mode());
            if (m_slice->mode() != mode && actual >= 0) {
                QSignalBlocker sb(m_modeCombo);
                m_modeCombo->setCurrentIndex(actual);
            }
        });
        m_freqRow->addWidget(m_modeCombo);

        // Parent the stack explicitly before registering scoped styles.  Qt
        // does not reparent widgets in nested layouts until layout activation,
        // so an unparented stack makes its children resolve root theme tokens
        // at startup and miss the applet/rx scope (#4159).
        m_freqStack = new QStackedWidget(this);
        m_freqStack->setFixedHeight(34);

        m_freqLabel = new QLabel("0.000.000");
        m_freqLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        // font-family resolves via the user-pickable font.family.freq token —
        // VfoWidget's frequency label reads the same token so both surfaces
        // re-theme in lockstep when the operator picks a new family in the
        // Theme Editor.
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_freqLabel, "QLabel { color: {{color.text.primary}}; font-size: {{font.size.freq}}px; font-weight: bold;"
            " font-family: {{font.family.freq}};"
            " background: transparent; padding: 0; margin: 0; }");
        m_freqLabel->installEventFilter(this);
        m_freqStack->addWidget(m_freqLabel);

        auto* freqEdit = new FreqLineEdit;
        m_freqEdit = freqEdit;
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_freqEdit, "QLineEdit { background: {{color.background.0}}; border: 1px solid {{color.accent}};"
            " border-radius: 3px; color: {{color.tile.accent|#00e5ff}}; font-size: 20px;"
            " font-family: {{font.family.freq}};"
            " font-weight: bold; padding: 0 4px; }");
        m_freqEdit->setAlignment(Qt::AlignRight);
        freqEdit->setHintText("MHz");
        m_freqEdit->installEventFilter(this);
        m_freqStack->addWidget(m_freqEdit);
        m_freqStack->setCurrentIndex(0);

        connect(m_freqEdit, &QLineEdit::returnPressed, this, [this] {
            const QString text = m_freqEdit->text().trimmed();
            if (!text.isEmpty() && m_slice) {
                QString clean = FrequencyEntryParser::normalizedMhzText(text);
                bool ok = false;
                double freqMhz = clean.toDouble(&ok);
                const bool explicitMhzEntry = FrequencyEntryParser::isExplicitMhzEntry(text, clean);
                const bool onXvtr = m_slice &&
                    (m_slice->rxAntenna().startsWith("XVT") || m_slice->frequency() > 54.0);
                const bool highExplicitMhzEntry = ok && explicitMhzEntry && freqMhz > 54.0;
                const double maxMhz = (onXvtr || highExplicitMhzEntry) ? 50000.0 : 54.0;
                if (onXvtr) {
                    // 3-digit-band convenience (2m/70cm): 1446 → 144.6.
                    // Skip for 23cm/microwave — 1296 means 1296 MHz.
                    const double sliceMhz = m_slice->frequency();
                    const bool threeDigitBand = sliceMhz >= 100.0 && sliceMhz < 1000.0;
                    if (ok && threeDigitBand && freqMhz > 450.0 && !clean.contains('.')) {
                        int digits = clean.length();
                        if (digits >= 4) {
                            clean.insert(3, '.');
                            freqMhz = clean.toDouble(&ok);
                        }
                    }
                } else if (!highExplicitMhzEntry) {
                    if (ok && freqMhz > 54000.0) freqMhz /= 1e6;
                    else if (ok && freqMhz > 54.0) freqMhz /= 1e3;
                }
                if (ok && freqMhz >= 0.001 && freqMhz <= maxMhz)
                    emit directEntryCommitted(freqMhz, QStringLiteral("rx-direct-entry"));
            }
            m_freqStack->setCurrentIndex(0);
        });
        connect(m_freqEdit, &QLineEdit::editingFinished, this, [this] {
            m_freqStack->setCurrentIndex(0);
        });

        m_freqRow->addStretch(1);
        m_freqRow->addWidget(m_freqStack);
        root->addLayout(m_freqRow);
    }

    // ── Two-column area ─────────────────────────────────────────────────────
    auto* columns = new QHBoxLayout;
    columns->setSpacing(4);

    // ── Left column (60%) ────────────────────────────────────────────────
    auto* leftCol = new QVBoxLayout;
    leftCol->setSpacing(2);

    // Step size
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(0);
        auto* lbl = new QLabel("STEP:");
        ThemeManager::instance().applyStyleSheet(lbl, kDimLabelStyle);
        lbl->setFixedWidth(34);
        row->addWidget(lbl);

        m_stepDown  = mkLeft();
        m_stepLabel = new ScrollableLabel(formatStepLabel(m_stepSizes[m_stepIdx]));
        m_stepLabel->setAlignment(Qt::AlignCenter);
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_stepLabel, "QLabel { font-size: 11px; background: {{color.background.0}}; border: 1px solid {{color.background.1}}; "
            "border-radius: 3px; padding: 1px 2px; }");
        m_stepUp = mkRight();

        auto stepDown = [this] {
            if (m_stepIdx > 0) {
                m_stepIdx--;
                m_stepLabel->setText(formatStepLabel(m_stepSizes[m_stepIdx]));
                emit stepSizeChanged(m_stepSizes[m_stepIdx]);
                emit stepSizeChangedByUser(m_stepSizes[m_stepIdx]);
            }
        };
        auto stepUp = [this] {
            if (m_stepIdx < m_stepSizes.size() - 1) {
                m_stepIdx++;
                m_stepLabel->setText(formatStepLabel(m_stepSizes[m_stepIdx]));
                emit stepSizeChanged(m_stepSizes[m_stepIdx]);
                emit stepSizeChangedByUser(m_stepSizes[m_stepIdx]);
            }
        };
        connect(m_stepDown, &QPushButton::clicked, this, stepDown);
        connect(m_stepUp, &QPushButton::clicked, this, stepUp);
        connect(m_stepLabel, &ScrollableLabel::scrolled, this, [stepUp, stepDown](int dir) {
            if (dir > 0) stepUp(); else stepDown();
        });

        row->addWidget(m_stepDown);
        row->addWidget(m_stepLabel, 1);
        row->addWidget(m_stepUp);
        leftCol->addLayout(row);
    }

    // Filter presets (dynamically rebuilt on mode change)
    {
        m_filterContainer = new QWidget;
        m_filterGrid = new QGridLayout(m_filterContainer);
        m_filterGrid->setContentsMargins(0, 0, 0, 0);
        m_filterGrid->setSpacing(2);
        rebuildFilterButtons();
        leftCol->addWidget(m_filterContainer);
    }

    // Visual filter passband widget (draggable lo/hi edges)
    {
        m_filterPassband = new AetherSDR::FilterPassbandWidget;
        // Leave room for the AGC slider at the dock's normal 248 px width.
        m_filterPassband->setMinimumWidth(96);
        m_filterPassband->setMinimumHeight(40);
        m_filterPassband->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
        connect(m_filterPassband, &AetherSDR::FilterPassbandWidget::filterChanged,
                this, [this](int lo, int hi) {
            if (acceptsFilterEdges(lo, hi)) {
                m_slice->setFilterWidth(lo, hi);
            }
            if (m_slice && (m_slice->receiveControlsConfirmed() || !acceptsFilterEdges(lo, hi))) {
                m_filterPassband->setFilter(m_slice->filterLow(), m_slice->filterHigh());
            }
        });
        leftCol->addWidget(m_filterPassband);
    }

    // FM duplex/repeater controls (hidden by default, shown for FM modes)
    {
        m_fmContainer = new QWidget;
        m_fmContainer->setVisible(false);
        m_fmLayout = new QVBoxLayout(m_fmContainer);
        m_fmLayout->setContentsMargins(0, 0, 0, 0);
        m_fmLayout->setSpacing(2);

        // Tone mode dropdown
        {
            auto* row = new QHBoxLayout;
            row->setSpacing(4);
            m_toneModeCmb = new GuardedComboBox;
            m_toneModeCmb->addItem("Off",      QString("off"));
            m_toneModeCmb->addItem("CTCSS TX", QString("ctcss_tx"));
            AetherSDR::applyComboStyle(m_toneModeCmb);
            row->addWidget(m_toneModeCmb, 1);
            m_fmLayout->addLayout(row);

            connect(m_toneModeCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
                    this, [this](int idx) {
                if (m_toneModeCmb->signalsBlocked()) return;
                const QString mode = m_toneModeCmb->itemData(idx).toString();
                if (m_slice) m_slice->setFmToneMode(mode);
            });
        }

        // CTCSS tone value dropdown
        {
            m_toneValueCmb = new GuardedComboBox;
            AetherSDR::populateCtcssToneCombo(m_toneValueCmb);
            AetherSDR::applyComboStyle(
                m_toneValueCmb, AetherSDR::ctcssToneComboStyleRules());
            m_toneValueCmb->setEnabled(false);  // enabled only when CTCSS TX
            m_fmLayout->addWidget(m_toneValueCmb);

            connect(m_toneValueCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
                    this, [this](int idx) {
                if (m_toneValueCmb->signalsBlocked()) return;
                if (m_slice)
                    m_slice->setFmToneValue(m_toneValueCmb->itemData(idx).toString());
            });

            m_toneRxValueCmb = new GuardedComboBox;
            AetherSDR::populateCtcssToneCombo(m_toneRxValueCmb);
            m_toneRxValueCmb->setAccessibleName("Receive CTCSS tone frequency");
            AetherSDR::applyComboStyle(
                m_toneRxValueCmb, AetherSDR::ctcssToneComboStyleRules());
            m_toneRxValueCmb->setVisible(false);
            m_fmLayout->addWidget(m_toneRxValueCmb);
            connect(m_toneRxValueCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
                    this, [this](int idx) {
                if (!m_toneRxValueCmb->signalsBlocked() && m_slice) {
                    m_slice->setFmToneRxValue(m_toneRxValueCmb->itemData(idx).toString());
                }
            });

            m_dtcsCodeCmb = new GuardedComboBox;
            m_dtcsCodeCmb->setAccessibleName("DTCS code");
            m_dtcsCodeCmb->setPlaceholderText("DTCS code");
            AetherSDR::applyComboStyle(m_dtcsCodeCmb);
            m_dtcsCodeCmb->setVisible(false);

            m_dtcsPolarityCmb = new GuardedComboBox;
            m_dtcsPolarityCmb->setAccessibleName("DTCS polarity");
            m_dtcsPolarityCmb->setPlaceholderText("Polarity");
            m_dtcsPolarityCmb->setCurrentIndex(-1);
            AetherSDR::applyComboStyle(m_dtcsPolarityCmb);
            m_dtcsPolarityCmb->setVisible(false);

            m_dtcsContainer = new QWidget;
            auto* dtcsRow = new QHBoxLayout(m_dtcsContainer);
            dtcsRow->setContentsMargins(0, 0, 0, 0);
            dtcsRow->setSpacing(4);
            dtcsRow->addWidget(m_dtcsCodeCmb, 3);
            dtcsRow->addWidget(m_dtcsPolarityCmb, 2);
            m_dtcsContainer->setVisible(false);
            m_fmLayout->addWidget(m_dtcsContainer);

            const auto applyDtcs = [this]() {
                if (!m_slice || m_dtcsCodeCmb->signalsBlocked()
                    || m_dtcsPolarityCmb->signalsBlocked()
                    || m_dtcsCodeCmb->currentIndex() < 0
                    || m_dtcsPolarityCmb->currentIndex() < 0) {
                    return;
                }
                const QString polarity = m_dtcsPolarityCmb->currentData().toString();
                m_slice->setFmDtcs(m_dtcsCodeCmb->currentData().toInt(),
                                   polarity.startsWith(QLatin1Char('R')),
                                   polarity.endsWith(QLatin1Char('R')));
            };
            connect(m_dtcsCodeCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
                    this, [applyDtcs](int) { applyDtcs(); });
            connect(m_dtcsPolarityCmb,
                    QOverload<int>::of(&QComboBox::currentIndexChanged),
                    this, [applyDtcs](int) { applyDtcs(); });
        }

        // Offset frequency
        {
            auto* row = new QHBoxLayout;
            row->setSpacing(4);
            auto* lbl = new QLabel("Offset:");
            ThemeManager::instance().applyStyleSheet(lbl, kDimLabelStyle);
            row->addWidget(lbl);

            m_offsetSpin = new QDoubleSpinBox;
            m_offsetSpin->setRange(0.0, 100.0);
            m_offsetSpin->setDecimals(3);
            m_offsetSpin->setSingleStep(0.1);
            m_offsetSpin->setValue(0.0);
            m_offsetSpin->setSuffix(" Mhz");
            AetherSDR::ThemeManager::instance().applyStyleSheet(m_offsetSpin, "QDoubleSpinBox { background: {{color.background.0}}; border: 1px solid {{color.background.1}}; "
                "border-radius: 3px; color: {{color.text.primary}}; font-size: 10px; padding: 1px 2px; }"
                "QDoubleSpinBox:disabled { color: {{color.text.disabled}}; }"
                "QDoubleSpinBox::up-button, QDoubleSpinBox::down-button { width: 0; }");
            row->addWidget(m_offsetSpin, 1);
            m_fmLayout->addLayout(row);

            connect(m_offsetSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
                    this, [this](double val) {
                if (m_offsetSpin->signalsBlocked() || !m_offsetSpin->isEnabled()) return;
                if (m_slice) {
                    m_slice->setFmRepeaterOffsetFreq(val);
                    // Recompute tx_offset_freq based on current direction
                    applyOffsetDir(m_slice->repeaterOffsetDir());
                }
            });
        }

        // Offset direction: − | Simplex | + | REV
        {
            auto* row = new QHBoxLayout;
            row->setSpacing(2);

            m_offsetDown = mkToggle(QString::fromUtf8("\xe2\x88\x92")); // −
            ThemeManager::instance().applyStyleSheet(m_offsetDown, kButtonBase() + kBlueActive());
            ThemeManager::instance().applyStyleSheet(m_offsetDown, m_offsetDown->styleSheet()
                + QStringLiteral("QPushButton:disabled { color: {{color.tile.off|color.text.disabled}}; "
                                 "background: {{color.tile.clear|color.background.2}}; }"));
            connect(m_offsetDown, &QPushButton::clicked, this, [this] {
                applyOffsetDir("down");
            });
            row->addWidget(m_offsetDown);

            m_simplexBtn = mkToggle("Simplex");
            ThemeManager::instance().applyStyleSheet(m_simplexBtn, kButtonBase() + kBlueActive());
            ThemeManager::instance().applyStyleSheet(m_simplexBtn, m_simplexBtn->styleSheet()
                + QStringLiteral("QPushButton:disabled { color: {{color.tile.off|color.text.disabled}}; "
                                 "background: {{color.tile.clear|color.background.2}}; }"));
            m_simplexBtn->setChecked(true);
            connect(m_simplexBtn, &QPushButton::clicked, this, [this] {
                applyOffsetDir("simplex");
            });
            row->addWidget(m_simplexBtn);

            m_offsetUp = mkToggle("+");
            ThemeManager::instance().applyStyleSheet(m_offsetUp, kButtonBase() + kBlueActive());
            ThemeManager::instance().applyStyleSheet(m_offsetUp, m_offsetUp->styleSheet()
                + QStringLiteral("QPushButton:disabled { color: {{color.tile.off|color.text.disabled}}; "
                                 "background: {{color.tile.clear|color.background.2}}; }"));
            connect(m_offsetUp, &QPushButton::clicked, this, [this] {
                applyOffsetDir("up");
            });
            row->addWidget(m_offsetUp);

            m_revBtn = mkToggle("REV");
            m_revBtn->setObjectName("rxFmReverseButton");
            ThemeManager::instance().applyStyleSheet(m_revBtn, kButtonBase() + kAmberActive);
            // The same :disabled rule its three neighbours carry. Without it a
            // gated-off REV is indistinguishable from a live one, which is the
            // "dead control that looks live" failure the gate exists to remove.
            ThemeManager::instance().applyStyleSheet(m_revBtn, m_revBtn->styleSheet()
                + QStringLiteral("QPushButton:disabled { color: {{color.tile.off|color.text.disabled}}; "
                                 "background: {{color.tile.clear|color.background.2}}; }"));
            connect(m_revBtn, &QPushButton::toggled, this, [this](bool on) {
                if (m_revBtn->signalsBlocked()) return;
                if (!m_slice || usesTransmitFrequencyCheck()) return;
                // REV flips the sign of tx_offset_freq
                double offset = m_slice->fmRepeaterOffsetFreq();
                const QString& dir = m_slice->repeaterOffsetDir();
                if (dir == "up")
                    m_slice->setTxOffsetFreq(on ? -offset : offset);
                else if (dir == "down")
                    m_slice->setTxOffsetFreq(on ? offset : -offset);
            });
            connect(m_revBtn, &QPushButton::pressed, this, [this] {
                if (usesTransmitFrequencyCheck()) {
                    m_xfcHeldByThisControl = true;
                    m_radioModel->setTransmitFrequencyCheck(true);
                }
            });
            connect(m_revBtn, &QPushButton::released, this, [this] {
                releaseTransmitFrequencyCheck();
            });
            m_revBtn->installEventFilter(this);
            row->addWidget(m_revBtn);

            m_fmLayout->addLayout(row);
        }

        leftCol->addWidget(m_fmContainer);
    }

    // DSP toggles removed — use VFO DSP tab or spectrum overlay instead

    columns->addLayout(leftCol, 2);  // 40%

    // ── Right column (40%) ───────────────────────────────────────────────
    auto* rightCol = new QVBoxLayout;
    rightCol->setSpacing(2);

    // AF gain
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        m_muteBtn = new QPushButton;
        applyAudioIcon(m_muteBtn, AudioIcon::Speaker, false, 16);
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this] {
            applyAudioIcon(m_muteBtn, AudioIcon::Speaker, m_slice && m_slice->audioMute(), 16);
        });
        m_muteBtn->setFixedSize(18, 18);
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_muteBtn, "QPushButton { background: transparent; border: none; font-size: 12px; padding: 0px; }"
            "QPushButton:hover { background: {{color.tile.keyHover|color.background.1}}; border-radius: 3px; }");
        // Single click toggles this slice, double click all owned slices; the
        // single-click action is deferred by the double-click interval. The
        // icon flips on SliceModel::audioMuteChanged (radio ack), not on click.
        // eventFilter consumes MouseButtonDblClick, so the second release emits
        // no clicked().
        m_muteClickTimer = new QTimer(this);
        m_muteClickTimer->setSingleShot(true);
        connect(m_muteClickTimer, &QTimer::timeout, this, [this]() {
            AetherSDR::SplitAudioOperatorEdit op;  // #2242: operator-origin
            if (m_slice) m_slice->setAudioMute(!m_slice->audioMute());
        });
        connect(m_muteBtn, &QPushButton::clicked, this, [this]() {
            m_muteClickTimer->start(clickDiscriminationIntervalMs());
        });
        m_muteBtn->installEventFilter(this);
        row->addWidget(m_muteBtn);

        m_afSlider = new GuardedSlider(Qt::Horizontal);
        m_afSlider->setRange(0, 100);
        m_afSlider->setValue(70);
        static_cast<GuardedSlider*>(m_afSlider)->setDragValueFormatter(percentText);
        applyPrimarySliderStyle(m_afSlider);
        row->addWidget(m_afSlider, 1);

        connect(m_afSlider, &QSlider::valueChanged, this, [this](int v) {
            AetherSDR::SplitAudioOperatorEdit op;  // #2242: operator-origin
            if (m_slice) m_slice->setAudioGain(v);
            emit afGainChanged(v);
        });
        rightCol->addLayout(row);
    }

    // Audio pan (L ←→ R)
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        auto* lLbl = new QLabel("L");
        ThemeManager::instance().applyStyleSheet(lLbl, kDimLabelStyle);
        row->addWidget(lLbl);

        m_panSlider = new CenterMarkSlider(50, Qt::Horizontal);
        m_panSlider->setRange(0, 100);
        m_panSlider->setValue(50);
        applyPrimarySliderStyle(m_panSlider);
        row->addWidget(m_panSlider, 1);

        auto* rLbl = new QLabel("R");
        ThemeManager::instance().applyStyleSheet(rLbl, kDimLabelStyle);
        row->addWidget(rLbl);

        connect(m_panSlider, &QSlider::valueChanged, this, [this](int v) {
            AetherSDR::SplitAudioOperatorEdit op;  // #2242: operator-origin
            if (m_slice) m_slice->setAudioPan(v);
        });
        rightCol->addLayout(row);
    }

    // Squelch — single row with a 3-way cycle button + threshold slider.
    // Button cycles Off → Manual (SQL) → Auto (AUTO) → Off on each click.
    // Slider is enabled only in Manual mode; Auto drives the level itself.
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        m_sqlBtn = new QPushButton("SQL");
        m_sqlBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        m_sqlBtn->setFixedHeight(20);
        m_sqlBtn->setFixedWidth(52);
        row->addWidget(m_sqlBtn);

        m_sqlSlider = new SquelchSlider(this);
        m_sqlSlider->setRange(0, 100);
        m_sqlSlider->setValue(20);
        m_sqlSlider->setDragValueFormatter([this](int v) {
            if (m_sqlMode == SqlMode::Auto)
                return QStringLiteral("%1 dB").arg(v);
            return QString::number(v);
        });
        row->addWidget(m_sqlSlider, 1);

        applySqlModeVisuals();
        connect(m_sqlBtn, &QPushButton::clicked,
                this, &RxApplet::cycleSqlMode);
        connect(m_sqlSlider, &QSlider::valueChanged, this, [this](int v) {
            if (usingEngineAutoSquelch() && m_slice) {
                setSqlSliderValueExternal(v);
                return;
            }
            if (m_sqlMode == SqlMode::Manual) {
                // Cache the user's chosen manual level so re-entering
                // Manual from Auto/Off restores it on Flex. Kiwi replacement
                // receive keeps its level in the external receive state, so
                // it does not update the Flex manual cache.
                const int level = clampManualSqlLevelForCurrentSurface(v);
                setManualSqlLevelForCurrentSurface(level);
                m_clientSqlAwaitingReport = false;
                saveClientSquelchIntent();
                if (m_slice)
                    m_slice->setSquelch(true, level);
            } else if (m_sqlMode == SqlMode::Auto) {
                // Auto SQL: slider sets the dB margin above the measured
                // noise floor (5–20 dB). Retain this slice's margin and use
                // the existing setting only as the seed for new slices.
                const int margin = std::clamp(v, 5, 20);
                if (usingEngineAutoSquelch() && m_slice) {
                    m_slice->setAutomaticSquelch(true, margin);
                } else {
                    auto& s = AppSettings::instance();
                    s.setValue("AutoSqlMarginDb", QString::number(margin));
                    s.save();
                    if (m_slice && !usingExternalReceiveSquelch()) {
                        m_slice->setDisplayAutoSquelchMarginDb(margin);
                    }
                }
                emit autoSqlMarginDbChanged(margin);
            }
        });
        rightCol->addLayout(row);
    }

    // AGC mode + threshold (wrapped in container for FM hide)
    {
        m_agcContainer = new QWidget;
        auto* agcRow = new QHBoxLayout(m_agcContainer);
        agcRow->setContentsMargins(0, 0, 0, 0);
        agcRow->setSpacing(2);

        m_agcCombo = new GuardedComboBox;
        m_agcCombo->addItem("Off",  QString("off"));
        m_agcCombo->addItem("Slow", QString("slow"));
        m_agcCombo->addItem("Med",  QString("med"));
        m_agcCombo->addItem("Fast", QString("fast"));
        m_agcCombo->setCurrentIndex(2);
        m_agcCombo->setFixedWidth(52);
        AetherSDR::applyComboStyle(m_agcCombo);
        connect(m_agcCombo, &QComboBox::currentIndexChanged, this, [this](int idx) {
            if (m_slice && currentAgcModeAvailable(m_agcCombo)) {
                m_slice->setAgcMode(m_agcCombo->itemData(idx).toString());
            }
        });
        agcRow->addWidget(m_agcCombo);

        m_autoAgcTButton = mkToggle(tr("A"), nullptr, kBlueActive());
        m_autoAgcTButton->setFixedWidth(20);
        m_autoAgcTButton->setObjectName(QStringLiteral("autoAgcT"));
        m_autoAgcTButton->setAccessibleName(tr("Auto AGC-T"));
        m_autoAgcTButton->setAccessibleDescription(
            tr("Let the radio adjust AGC threshold automatically"));
        m_autoAgcTButton->setToolTip(tr("Radio Auto AGC-T"));
        m_autoAgcTButton->setEnabled(false);
        connect(m_autoAgcTButton, &QPushButton::clicked, this, [this] {
            if (m_slice && m_radioModel
                && m_radioModel->autoAgcThresholdUnavailableReason(m_slice).isEmpty()) {
                const bool automatic = m_slice->automaticAgcThresholdActiveOrPending();
                m_slice->requestAgcThresholdMode(automatic
                    ? AgcThresholdMode::Manual : AgcThresholdMode::Automatic);
            }
            syncAutoAgcThreshold();
        });
        m_agcTSlider = new GuardedSlider(Qt::Horizontal);
        m_agcTSlider->setMinimumWidth(60);
        m_agcTSlider->setRange(0, 100);
        m_agcTSlider->setValue(65);
        applyPrimarySliderStyle(m_agcTSlider);
        agcRow->addWidget(m_agcTSlider, 1);
        agcRow->addWidget(m_autoAgcTButton);

        // Right-click entry point for the AGC-T noise calibration panel.
        // (Discoverability mitigation for the right-click-only decision: the
        // tooltip advertises it; see docs/agc-t-calibration-design.md.)
        m_agcTSlider->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(m_agcTSlider, &QWidget::customContextMenuRequested, this,
                [this](const QPoint& pos) {
            if (!m_slice) {
                return;
            }
            QMenu menu(m_agcTSlider);
            QAction* calibrateAction =
                menu.addAction(QStringLiteral("Calibrate AGC-T against noise floor…"),
                               this, [this] {
                if (m_slice) {
                    emit calibrateAgcTRequested(m_slice->sliceId());
                }
            });
            calibrateAction->setEnabled(
                !m_slice->externalReceiveReplacementActive()
                && !m_slice->automaticAgcThresholdActiveOrPending());
            calibrateAction->setStatusTip(
                m_slice->automaticAgcThresholdActiveOrPending()
                    ? tr("Select manual AGC-T before calibrating the threshold") : QString());
            menu.exec(m_agcTSlider->mapToGlobal(pos));
        });

        connect(m_agcTSlider, &QSlider::valueChanged, this, [this](int v) {
            if (m_slice && m_agcTSlider->isEnabled()) {
                // As syncAgcSliderFromSlice() reads the capabilities.
                const bool scaled = m_radioModel && m_radioModel->isConnected()
                    && !m_slice->externalReceiveReplacementActive();
                const QString gain = agcKnobText(v, scaled
                    ? m_radioModel->backendCapabilities().agcGainScale : std::nullopt);
                if (m_slice->receiveAgcMode() == "off") {
                    m_agcTSlider->setToolTip(
                        QString("AGC Off Level: %1\nRight-click to calibrate against the noise floor").arg(gain));
                    m_slice->setAgcOffLevel(v);
                } else {
                    m_agcTSlider->setToolTip(
                        QString("AGC Threshold: %1\nRight-click to calibrate against the noise floor").arg(gain));
                    m_slice->setAgcThreshold(v);
                }
            }
        });
        rightCol->addWidget(m_agcContainer);
    }

    rightCol->addStretch(1);

    // RIT (wrapped in container for FM hide)
    {
        m_ritContainer = new QWidget;
        auto* row = new QHBoxLayout(m_ritContainer);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(0);

        m_ritOnBtn = mkToggle("RIT");
        ThemeManager::instance().applyStyleSheet(m_ritOnBtn, kButtonBase() + kAmberActive);
        row->addWidget(m_ritOnBtn);

        m_ritZero = new QPushButton("0");
        ThemeManager::instance().applyStyleSheet(m_ritZero,
            kButtonBase() + "QPushButton { padding: 1px 4px; }");
        connect(m_ritZero, &QPushButton::clicked, this, [this] {
            if (m_slice) m_slice->setRit(m_ritOnBtn->isChecked(), 0);
        });
        row->addSpacing(2);
        row->addWidget(m_ritZero);
        row->addSpacing(2);

        m_ritMinus = mkLeft();
        row->addWidget(m_ritMinus);

        m_ritLabel = new ScrollableLabel("+0 Hz");
        m_ritLabel->setAlignment(Qt::AlignCenter);
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_ritLabel, "QLabel { font-size: 10px; background: {{color.background.0}}; border: 1px solid {{color.background.1}}; "
            "border-radius: 3px; padding: 0px 2px; }");
        row->addWidget(m_ritLabel, 1);
        connect(m_ritLabel, &ScrollableLabel::scrolled, this, [this](int dir) {
            if (m_slice) m_slice->setRit(m_ritOnBtn->isChecked(),
                m_slice->ritFreq() + dir * RIT_STEP_HZ);
        });

        m_ritPlus = mkRight();
        row->addWidget(m_ritPlus);

        rightCol->addWidget(m_ritContainer);

        connect(m_ritOnBtn, &QPushButton::toggled, this, [this](bool on) {
            if (m_slice) m_slice->setRit(on, m_slice->ritFreq());
        });
        connect(m_ritMinus, &QPushButton::clicked, this, [this] {
            if (!m_slice) return;
            m_slice->setRit(m_ritOnBtn->isChecked(), m_slice->ritFreq() - RIT_STEP_HZ);
        });
        connect(m_ritPlus, &QPushButton::clicked, this, [this] {
            if (!m_slice) return;
            m_slice->setRit(m_ritOnBtn->isChecked(), m_slice->ritFreq() + RIT_STEP_HZ);
        });
    }

    // XIT (wrapped in container for FM hide)
    {
        m_xitContainer = new QWidget;
        auto* row = new QHBoxLayout(m_xitContainer);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(0);

        m_xitOnBtn = mkToggle("XIT");
        ThemeManager::instance().applyStyleSheet(m_xitOnBtn, kButtonBase() + kAmberActive);
        row->addWidget(m_xitOnBtn);

        m_xitZero = new QPushButton("0");
        ThemeManager::instance().applyStyleSheet(m_xitZero,
            kButtonBase() + "QPushButton { padding: 1px 4px; }");
        connect(m_xitZero, &QPushButton::clicked, this, [this] {
            if (m_slice) m_slice->setXit(m_xitOnBtn->isChecked(), 0);
        });
        row->addSpacing(2);
        row->addWidget(m_xitZero);
        row->addSpacing(2);

        m_xitMinus = mkLeft();
        row->addWidget(m_xitMinus);

        m_xitLabel = new ScrollableLabel("+0 Hz");
        m_xitLabel->setAlignment(Qt::AlignCenter);
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_xitLabel, "QLabel { font-size: 10px; background: {{color.background.0}}; border: 1px solid {{color.background.1}}; "
            "border-radius: 3px; padding: 0px 2px; }");
        row->addWidget(m_xitLabel, 1);
        connect(m_xitLabel, &ScrollableLabel::scrolled, this, [this](int dir) {
            if (m_slice) m_slice->setXit(m_xitOnBtn->isChecked(),
                m_slice->xitFreq() + dir * RIT_STEP_HZ);
        });

        m_xitPlus = mkRight();
        row->addWidget(m_xitPlus);

        rightCol->addWidget(m_xitContainer);

        connect(m_xitOnBtn, &QPushButton::toggled, this, [this](bool on) {
            if (m_slice) m_slice->setXit(on, m_slice->xitFreq());
        });
        connect(m_xitMinus, &QPushButton::clicked, this, [this] {
            if (!m_slice) return;
            m_slice->setXit(m_xitOnBtn->isChecked(), m_slice->xitFreq() - RIT_STEP_HZ);
        });
        connect(m_xitPlus, &QPushButton::clicked, this, [this] {
            if (!m_slice) return;
            m_slice->setXit(m_xitOnBtn->isChecked(), m_slice->xitFreq() + RIT_STEP_HZ);
        });
    }

    columns->addLayout(rightCol, 3);  // 60%

    root->addLayout(columns);

    // The adaptive RX filter controls (RFC #3878) live solely in the VFO flag —
    // a single host avoids syncing the enable/bounds/preset state across two
    // widgets. The applet's filter-width readout still shows "AUTO" while a fit
    // is live (refreshFilterWidth()).

    // Tooltips
    m_lockBtn->setToolTip("Locks the VFO frequency to prevent accidental tuning.");
    m_rxAntBtn->setToolTip("Select the receive antenna port.");
    m_txAntBtn->setToolTip("Select the transmit antenna port.");
    m_stepDown->setToolTip("Decrease tuning step size.");
    m_stepLabel->setToolTip("Current tuning step size. Scroll to change.");
    m_stepUp->setToolTip("Increase tuning step size.");
    m_muteBtn->setToolTip(
        "Click to mute/unmute this slice. Double-click to mute/unmute "
        "all owned slices.");
    m_afSlider->setToolTip("Audio output volume for this slice.");
    m_sqlBtn->setToolTip("Squelch gate \u2014 silences audio when the signal drops below the threshold.");
    m_sqlSlider->setToolTip("Squelch threshold. Increase to require a stronger signal before audio opens.");
    // Auto SQL tooltip set inline at construction
    m_agcCombo->setToolTip("AGC speed. Slow resists pumping on quiet bands; Fast tracks rapid signal changes.");
    m_agcTSlider->setToolTip(QString("AGC Threshold: %1 dB").arg(m_agcTSlider->value()));
    m_ritOnBtn->setToolTip("Receive Incremental Tuning \u2014 offsets the receive frequency without moving transmit.");
    m_ritZero->setToolTip("Resets the RIT offset to zero.");
    m_xitOnBtn->setToolTip("Transmit Incremental Tuning \u2014 offsets the transmit frequency without moving receive.");
    m_xitZero->setToolTip("Resets the XIT offset to zero.");

    // Accessible names for VoiceOver / screen reader support (#870)
    m_sliceBadge->setAccessibleName("Slice letter");
    m_lockBtn->setAccessibleName("VFO lock");
    m_lockBtn->setAccessibleDescription("Lock VFO frequency to prevent accidental tuning");
    m_rxAntBtn->setAccessibleName("RX antenna");
    m_rxAntBtn->setAccessibleDescription("Select receive antenna port");
    m_txAntBtn->setAccessibleName("TX antenna");
    m_txAntBtn->setAccessibleDescription("Select transmit antenna port");
    m_filterWidthLbl->setAccessibleName("Filter width");
    m_qskBtn->setAccessibleName("QSK indicator");
    m_qskBtn->setAccessibleDescription("Full break-in CW indicator");
    m_txBadge->setAccessibleName("TX slice selector");
    m_txBadge->setAccessibleDescription("Click to set this slice as the transmit slice");
    m_modeCombo->setAccessibleName("Operating mode");
    m_modeCombo->setAccessibleDescription("Select operating mode such as USB, LSB, CW, AM, FM");
    m_freqLabel->setAccessibleName("Frequency display");
    m_freqEdit->setAccessibleName("Frequency entry");
    m_freqEdit->setAccessibleDescription("Type a frequency in MHz and press Enter");
    m_stepDown->setAccessibleName("Step size down");
    m_stepLabel->setAccessibleName("Tuning step size");
    m_stepUp->setAccessibleName("Step size up");
    m_filterPassband->setAccessibleName("Filter passband");
    m_filterPassband->setAccessibleDescription("Visual filter passband with draggable edges");
    m_muteBtn->setAccessibleName("Slice audio mute");
    m_afSlider->setAccessibleName("AF gain");
    m_afSlider->setAccessibleDescription("Audio output volume for this slice");
    m_panSlider->setAccessibleName("Audio pan");
    m_panSlider->setAccessibleDescription("Stereo audio pan, left to right");
    m_sqlBtn->setAccessibleName("Squelch mode");
    applySqlButtonDescription();
    m_sqlSlider->setAccessibleName("Squelch threshold");
    m_sqlSlider->setAccessibleDescription("Signal level below which audio is muted");
    m_agcCombo->setAccessibleName("AGC mode");
    m_agcCombo->setAccessibleDescription("Automatic gain control speed");
    m_agcTSlider->setAccessibleName("AGC threshold");
    m_agcTSlider->setAccessibleDescription("Maximum gain applied to weak signals");
    m_ritOnBtn->setAccessibleName("RIT toggle");
    m_ritOnBtn->setAccessibleDescription("Receive incremental tuning");
    m_ritZero->setAccessibleName("RIT zero");
    m_ritMinus->setAccessibleName("RIT decrease");
    m_ritLabel->setAccessibleName("RIT offset");
    m_ritPlus->setAccessibleName("RIT increase");
    m_xitOnBtn->setAccessibleName("XIT toggle");
    m_xitOnBtn->setAccessibleDescription("Transmit incremental tuning");
    m_xitZero->setAccessibleName("XIT zero");
    m_xitMinus->setAccessibleName("XIT decrease");
    m_xitLabel->setAccessibleName("XIT offset");
    m_xitPlus->setAccessibleName("XIT increase");
    m_toneModeCmb->setAccessibleName("FM tone mode");
    m_toneValueCmb->setAccessibleName("CTCSS tone frequency");
    m_offsetSpin->setAccessibleName("Repeater offset frequency");
    m_offsetDown->setAccessibleName("Offset down");
    m_simplexBtn->setAccessibleName("Simplex");
    m_offsetUp->setAccessibleName("Offset up");
    m_revBtn->setAccessibleName("Reverse offset");

    root->addStretch();
}

// ─── NR button 3-state sync ──────────────────────────────────────────────────

// DSP sync functions removed — VFO DSP tab and spectrum overlay handle all DSP state

// ─── Squelch 3-way cycle button ──────────────────────────────────────────────

void RxApplet::applySqlModeVisuals()
{
    if (!m_sqlBtn) return;
    // Declared first so it runs last, after every tooltip below is set.
    const auto paintGate = qScopeGuard([this] { applySqlGateVisuals(); });
    const auto describeThreshold = qScopeGuard([this] {
        if (!m_exclusiveSquelch || usingExternalReceiveSquelch()
            || !m_sqlSlider || !m_sqlSlider->isEnabled()) { return; }
        const auto& sql = *m_exclusiveSquelch;
        const QString description = m_sqlMode == SqlMode::Auto
            ? tr("Auto squelch: margin in dB above the measured spectrum noise floor (%1)").arg(sql.unit)
            : tr("Squelch 0–100 maps to %1–%2 %3. A signal above this threshold opens audio.")
                .arg(sql.offsetDb).arg(sql.offsetDb + 100 * sql.dbPerStep).arg(sql.unit);
        m_sqlSlider->setToolTip(description);
        m_sqlSlider->setAccessibleDescription(description);
    });
    // Off: base style, "SQL" label, dim.
    // Manual: green active, "SQL" label.
    // Auto: amber active, "AUTO" label.  Distinct color so the operator can
    // tell at a glance whether they're driving the threshold manually or the
    // algorithm is.
    switch (m_sqlMode) {
    case SqlMode::Off:
        m_sqlBtn->setText("SQL");
        ThemeManager::instance().applyStyleSheet(m_sqlBtn, kButtonBase() + kDisabledBtn);
        break;
    case SqlMode::Manual:
        m_sqlBtn->setText("SQL");
        ThemeManager::instance().applyStyleSheet(m_sqlBtn,
            "QPushButton { background: {{color.tile.good|#006040}}; color: {{color.tile.goodInk|#00ff88}}; "
            "border: 1px solid {{color.tile.goodEdge|#00a060}}; border-radius: 3px; "
            "font-size: 10px; font-weight: bold; padding: 1px 2px; }"
            "QPushButton:hover { background: {{color.tile.goodHover|#007050}}; }"
            + kDisabledBtn);
        break;
    case SqlMode::Auto:
        m_sqlBtn->setText("AUTO");
        ThemeManager::instance().applyStyleSheet(m_sqlBtn,
            "QPushButton { background: {{color.tile.warn|#604000}}; color: {{color.tile.warnInk|#ffb800}}; "
            "border: 1px solid {{color.tile.warnEdge|#906000}}; border-radius: 3px; "
            "font-size: 10px; font-weight: bold; padding: 1px 2px; }"
            "QPushButton:hover { background: {{color.tile.warnHover|#705000}}; }"
            + kDisabledBtn);
        break;
    }
    // Slider has two distinct roles depending on mode:
    //   Manual: threshold input (Flex 0-100, Kiwi 0-99 signed-offset UI).
    //   Auto:   dB margin above measured noise floor (5–20).
    //   Off:    disabled.
    // Switching modes resizes the slider's range and restores the
    // appropriate value (live squelch_level for Manual, persisted
    // AutoSqlMarginDb for Auto).  Signals are blocked during the swap
    // so the resize doesn't fire a phantom valueChanged into either path.
    if (m_sqlSlider) {
        QSignalBlocker b(m_sqlSlider);
        switch (m_sqlMode) {
        case SqlMode::Manual: {
            m_sqlSlider->setRange(0, sqlManualMaximum());
            // Restore the cached manual level — receiveSquelchLevel() may
            // hold a stale Auto-algorithm value that doesn't represent the
            // user's chosen manual threshold. Kiwi replacement receive has
            // its own visible squelch state, independent of the Flex cache.
            m_sqlSlider->setValue(sqlManualLevel());
            m_sqlSlider->setEnabled(m_sqlBtn->isEnabled());
            m_sqlSlider->setToolTip(usingExternalReceiveSquelch()
                ? QStringLiteral("Kiwi SQL threshold (0-99, mapped to a "
                                 "signed dB offset from the receiver noise "
                                 "floor). Increase to require a stronger "
                                 "signal before audio opens.")
                : QStringLiteral("Squelch threshold (0-100). Increase to "
                                 "require a stronger signal before audio "
                                 "opens."));
            break;
        }
        case SqlMode::Auto: {
            m_sqlSlider->setRange(5, 20);
            const int margin = std::clamp(
                autoSqlMarginDb(), 5, 20);
            m_sqlSlider->setValue(margin);
            m_sqlSlider->setEnabled(m_sqlBtn->isEnabled());
            m_sqlSlider->setToolTip(
                "Auto SQL margin (5–20 dB). dB above the measured noise "
                "floor where the squelch gate opens.");
            break;
        }
        case SqlMode::Off:
            m_sqlSlider->setEnabled(false);
            m_sqlSlider->setToolTip(
                "Squelch threshold. Increase to require a stronger signal "
                "before audio opens.");
            break;
        }
        m_sqlSlider->style()->unpolish(m_sqlSlider);
        m_sqlSlider->style()->polish(m_sqlSlider);
        m_sqlSlider->update();
    }
    applySqlButtonDescription();
}

SquelchGateState RxApplet::shownSquelchGate() const
{
    if (!m_slice || m_sqlMode == SqlMode::Off || usingExternalReceiveSquelch()
        || !m_squelchGateModes.contains(m_slice->mode(), Qt::CaseInsensitive)) {
        return SquelchGateState::Unavailable;
    }
    return m_slice->squelchGate();
}

SquelchSlider::SquelchSlider(QWidget* parent)
    : GuardedSlider(Qt::Horizontal, parent)
{
    ThemeManager::instance().applyStyleSheet(this,
        primarySliderStyleTemplate() + QStringLiteral(
            "QSlider[squelchGate=\"closed\"]::sub-page:horizontal"
            " { background: {{color.slider.foreground.gateClosed}}; }"));
    m_settle.setSingleShot(true);
    m_settle.setInterval(250);
    connect(&m_settle, &QTimer::timeout, this, &SquelchSlider::announceGate);
}

// Replace only our suffix. A mode or availability change can supply a new
// base description while a gate announcement is pending.
static QString withGateLine(QString text, QChar separator, const QString& oldLine,
                            const QString& newLine)
{
    if (!oldLine.isEmpty() && text.endsWith(separator + oldLine)) {
        text.chop(oldLine.size() + 1);
    }
    if (!newLine.isEmpty()) {
        text += separator + newLine;
    }
    return text;
}

void SquelchSlider::setGate(SquelchGateState gate)
{
    QString name;
    QString line;
    if (gate == SquelchGateState::Open) {
        name = QStringLiteral("open");
        line = RxApplet::tr("Gate open: audio passes.");
    } else if (gate == SquelchGateState::Closed) {
        name = QStringLiteral("closed");
        line = RxApplet::tr("Gate closed: audio muted.");
    }
    if (property("squelchGate").toString() != name) {
        setProperty("squelchGate", name);
        style()->unpolish(this);
        style()->polish(this);
        update();
    }
    setToolTip(withGateLine(toolTip(), u'\n', m_liveLine, line));
    if (m_liveLine != line) {
        m_liveLine = line;
        if (line.isEmpty()) {
            m_settle.stop();
        } else {
            m_settle.start();
        }
    }
    if (!m_settle.isActive()) {
        announceGate();
    }
}

void SquelchSlider::announceGate()
{
    const QString text = withGateLine(accessibleDescription(), u' ', m_announcedLine, m_liveLine);
    m_announcedLine = m_liveLine;
    if (text != accessibleDescription()) {
        setAccessibleDescription(text);
    }
}

void RxApplet::applySqlGateVisuals()
{
    if (m_sqlSlider) {
        m_sqlSlider->setGate(shownSquelchGate());
    }
}

void RxApplet::applySqlButtonDescription()
{
    if (!m_sqlBtn) {
        return;
    }
    // An unavailable button carries the registry's mode reason; the Auto
    // reason describes a cycle the operator cannot start.
    if (m_filterAvailability
        && m_filterAvailability->stateOf(m_sqlBtn) == ControlAvailability::Unavailable) {
        return;
    }
    m_sqlBtn->setAccessibleDescription(sqlButtonAccessibleDescription());
    if (autoSqlAvailable()) {
        m_sqlBtn->setToolTip(tr(
            "Click to cycle:\n"
            "  Off — squelch open, all audio passes\n"
            "  SQL — manual threshold via the slider\n"
            "  AUTO — algorithm tracks the noise floor automatically"));
        return;
    }
    m_sqlBtn->setToolTip(tr(
        "Click to cycle:\n"
        "  Off — squelch open, all audio passes\n"
        "  SQL — manual threshold via the slider\n"
        "AUTO unavailable: %1").arg(autoSqlUnavailableReason()));
}

QString RxApplet::sqlButtonAccessibleDescription() const
{
    if (autoSqlAvailable()) {
        return tr("Cycle squelch through Off, Manual, and Auto modes");
    }
    return tr("Cycle squelch between Off and Manual. Auto is unavailable: %1")
        .arg(autoSqlUnavailableReason());
}

bool RxApplet::autoSqlAvailable() const
{
    return usingExternalReceiveSquelch() || usingEngineAutoSquelch() || m_autoSqlAvailable;
}

QString RxApplet::autoSqlUnavailableReason() const
{
    return autoSqlAvailable() ? QString() : m_autoSqlUnavailableReason;
}

void RxApplet::setAutoSqlAvailability(bool available, const QString& reason, bool reconcile)
{
    const QString why = available ? QString() : reason;
    if (available == m_autoSqlAvailable && why == m_autoSqlUnavailableReason) {
        return;
    }
    m_autoSqlAvailable = available;
    m_autoSqlUnavailableReason = why;
    if (reconcile && m_sqlMode == SqlMode::Auto && !autoSqlAvailable()) {
        // Eligible modes fall back to manual; unavailable modes stop client Auto.
        const bool eligible = !m_slice || squelchAvailableInMode(m_slice->mode());
        setSqlMode(eligible ? SqlMode::Manual : SqlMode::Off,
                   /*propagateToRadio=*/eligible);
    }
    applySqlButtonDescription();
    emit sqlAutoAvailabilityChanged();
}

void RxApplet::cycleSqlMode()
{
    if (m_slice && !squelchAvailableInMode(m_slice->mode())) { return; }
    const SqlMode next =
        (m_sqlMode == SqlMode::Off)    ? SqlMode::Manual :
        (m_sqlMode == SqlMode::Manual && autoSqlAvailable()) ? SqlMode::Auto :
                                          SqlMode::Off;
    setSqlMode(next, /*propagateToRadio=*/true);
}

// ── Cross-widget SQL drivers (for VfoWidget mirroring) ──────────────────
//
// VfoWidget hosts a second SQL button+slider that must show the same
// mode and value as the one in RxApplet.  These helpers let it pipe its
// own user events through RxApplet's existing state machine so the
// persistence (AppSettings AutoSqlMarginDb), algorithm enable/disable,
// and the per-slice manual-level cache (SliceModel::manualSquelchLevel,
// #4592) live in exactly one place.  RxApplet emits sqlModeChanged /
// autoSqlMarginDbChanged back so VfoWidget can refresh its UI.

void RxApplet::cycleSqlModeExternal()
{
    cycleSqlMode();
}

int RxApplet::autoSqlMarginDb() const
{
    if (usingEngineAutoSquelch() && m_slice) { return m_slice->automaticSquelchMarginDb(); }
    if (m_slice && !usingExternalReceiveSquelch() && m_slice->displayAutoSquelchMarginDb()) {
        return *m_slice->displayAutoSquelchMarginDb();
    }
    return std::clamp(
        AppSettings::instance().value("AutoSqlMarginDb", "10").toInt(), 5, 20);
}

bool RxApplet::usingEngineAutoSquelch() const
{
    return m_exclusiveSquelch && m_exclusiveSquelch->automaticInEngine
        && !usingExternalReceiveSquelch();
}

bool RxApplet::usingExternalReceiveSquelch() const
{
    return m_slice && m_slice->externalReceiveReplacementActive();
}

int RxApplet::sqlManualLevel() const
{
    if (usingExternalReceiveSquelch()) {
        return clampManualSqlLevelForCurrentSurface(
            m_slice->receiveSquelchLevel());
    }
    // Per-slice (#3326): m_sqlManualLevel is only the fallback for the rare
    // moment no slice is attached — once attached, each slice keeps its own
    // remembered manual threshold so switching the active slice doesn't
    // pull in whichever slice last touched the control.
    return clampManualSqlLevelForCurrentSurface(
        m_slice ? m_slice->manualSquelchLevel() : m_sqlManualLevel);
}

int RxApplet::sqlManualMaximum() const
{
    return usingExternalReceiveSquelch()
        ? KiwiSdrProtocol::kSquelchUiMaxLevel
        : 100;
}

int RxApplet::clampManualSqlLevelForCurrentSurface(int level) const
{
    return std::clamp(level, 0, sqlManualMaximum());
}

void RxApplet::setManualSqlLevelForCurrentSurface(int level)
{
    const int clamped = clampManualSqlLevelForCurrentSurface(level);
    if (usingExternalReceiveSquelch()) {
        return;
    }

    // Per-slice (#3326): the attached slice keeps its own threshold.
    // m_sqlManualLevel is refreshed unconditionally too (#4592), not just
    // when no slice is attached, so the no-slice fallback tracks the
    // operator's last choice instead of freezing at whatever it held the
    // first time a slice attached.
    if (m_slice) {
        m_slice->setManualSquelchLevel(clamped);
    }
    m_sqlManualLevel = clamped;
    if (m_clientSquelchScope.hasRadioIdentity()) {
        m_clientManualSqlLevel = clamped;
    }
}

void RxApplet::setSqlSliderValueExternal(int v)
{
    if (usingEngineAutoSquelch() && m_slice) {
        // A request may be refused or adopted later. Keep both sliders on
        // the accepted state until the backend publishes squelchChanged.
        if (m_sqlMode == SqlMode::Auto) {
            m_slice->setAutomaticSquelch(true, std::clamp(v, 5, 20));
            emit autoSqlMarginDbChanged(autoSqlMarginDb());
        } else if (m_sqlMode == SqlMode::Manual) {
            m_slice->setSquelch(true, clampManualSqlLevelForCurrentSurface(v));
            emit sqlModeChanged(static_cast<int>(m_sqlMode));
        }
        applySqlModeVisuals();
        return;
    }
    if (m_sqlMode == SqlMode::Manual) {
        if (m_slice) { m_slice->setRestoreManualSquelchAfterMode(false); }
        const int level = clampManualSqlLevelForCurrentSurface(v);
        setManualSqlLevelForCurrentSurface(level);
        m_clientSqlAwaitingReport = false;
        saveClientSquelchIntent();
        if (m_slice)
            m_slice->setSquelch(true, level);
        if (m_sqlSlider) {
            QSignalBlocker b(m_sqlSlider);
            m_sqlSlider->setRange(0, sqlManualMaximum());
            m_sqlSlider->setValue(level);
        }
    } else if (m_sqlMode == SqlMode::Auto) {
        const int margin = std::clamp(v, 5, 20);
        if (usingEngineAutoSquelch() && m_slice) {
            m_slice->setAutomaticSquelch(true, margin);
        } else {
            auto& s = AppSettings::instance();
            s.setValue("AutoSqlMarginDb", QString::number(margin));
            s.save();
            if (m_slice && !usingExternalReceiveSquelch()) {
                m_slice->setDisplayAutoSquelchMarginDb(margin);
            }
        }
        emit autoSqlMarginDbChanged(margin);
        if (m_sqlSlider) {
            QSignalBlocker b(m_sqlSlider);
            m_sqlSlider->setValue(margin);
        }
    }
    // Off: ignored — slider is disabled on both UIs.
}

void RxApplet::loadClientSquelchIntent()
{
    m_pendingSquelchWrites.flush();
    m_clientSquelchScope = {};
    m_clientManualSqlLevel.reset();
    m_restoreAutoSql = false;
    m_clientSqlAwaitingReport = false;
    if (!m_slice || !m_radioModel || usingExternalReceiveSquelch() || usingEngineAutoSquelch()) {
        return;
    }
    const RadioSettingsScope scope = m_radioModel->settingsScope();
    // Icom SQL Off erases the radio threshold. Flex retains it independently
    // and must continue to use its own radio-owned state, without client replay.
    if ((scope.family() != QLatin1String("icom") && !m_exclusiveSquelch) || !scope.hasRadioIdentity()) {
        return;
    }
    // Engine-owned native squelch keeps each stable receiver's manual/Auto
    // preference separate. The backend's RtlSlices document remains the sole
    // owner of accepted enabled/absolute-threshold state.
    m_clientSquelchFeature = m_exclusiveSquelch
        ? QStringLiteral("ReceiveSquelchIntent-%1").arg(m_slice->sliceId())
        : QStringLiteral("SquelchIntent");
    m_clientSquelchScope = scope;
    m_clientSqlAwaitingReport = true;
    int version = 0;
    const QJsonObject doc = scope.featureExact(m_clientSquelchFeature, &version);
    if (version != 1) {
        return;
    }
    const QJsonValue manual = doc.value(QStringLiteral("manualLevel"));
    const int level = manual.toInt(-1);
    if (manual.isDouble() && manual.toDouble() == level && level >= 0 && level <= 100) {
        m_clientManualSqlLevel = level;
        if (!m_slice->squelchStateKnown() || !m_slice->squelchOn()
            || doc.value(QStringLiteral("autoEnabled")).toBool(false)) {
            m_slice->setManualSquelchLevel(level);
        }
    }
    m_restoreAutoSql = doc.value(QStringLiteral("autoEnabled")).toBool(false);
}

void RxApplet::saveClientSquelchIntent()
{
    if (!m_clientSquelchScope.hasRadioIdentity() || !m_slice
        || usingExternalReceiveSquelch() || usingEngineAutoSquelch()) {
        return;
    }
    const RadioSettingsScope scope = m_clientSquelchScope;
    const int manualLevel = sqlManualLevel();
    const bool autoEnabled = m_sqlMode == SqlMode::Auto;
    const QString feature = m_clientSquelchFeature;
    m_pendingSquelchWrites.schedule(QStringLiteral("squelch"), [scope, feature, manualLevel, autoEnabled] {
        int version = 0;
        AppSettings::FeatureReadStatus status;
        QJsonObject doc = scope.featureExact(
            feature, &version, &status);
        if (version > 1 || status == AppSettings::FeatureReadStatus::Corrupt
            || status == AppSettings::FeatureReadStatus::Unavailable) {
            qWarning() << "SquelchIntent: refusing to replace unreadable or newer settings";
            return;
        }
        doc.insert(QStringLiteral("manualLevel"), manualLevel);
        doc.insert(QStringLiteral("autoEnabled"), autoEnabled);
        if (!scope.setFeature(feature, 1, doc)) {
            qWarning() << "SquelchIntent: settings write did not persist";
        }
    });
}

void RxApplet::setSqlMode(SqlMode m, bool propagateToRadio)
{
    // Mode eligibility precedes Auto capability, including saved intent.
    if (m != SqlMode::Off && m_slice && !squelchAvailableInMode(m_slice->mode())) {
        m = SqlMode::Off;
        propagateToRadio = false;
    }
    if (m == SqlMode::Auto && !autoSqlAvailable()) {
        m = SqlMode::Manual;
    }
    if (propagateToRadio && usingEngineAutoSquelch() && m_slice) {
        // Engine SQL is confirmed state, including transitions out of Auto.
        // Only the accepted delta below may publish a new presentation.
        if (m == SqlMode::Auto) {
            m_slice->setAutomaticSquelch(true, autoSqlMarginDb());
        } else {
            m_slice->setSquelch(m != SqlMode::Off, sqlManualLevel());
        }
        return;
    }
    if (propagateToRadio) {
        m_clientSqlAwaitingReport = false;
        if (m_slice && !usingExternalReceiveSquelch()) {
            m_slice->setRestoreManualSquelchAfterMode(false);
        }
    }
    if (m == m_sqlMode) {
        if (m_slice && usingExternalReceiveSquelch()) {
            m_slice->setExternalReceiveAutoSquelch(m == SqlMode::Auto);
        } else if (m_slice && !usingEngineAutoSquelch()) {
            if (m == SqlMode::Auto) { m_slice->setDisplayAutoSquelchMarginDb(autoSqlMarginDb()); }
            m_slice->setDisplayAutoSquelch(m == SqlMode::Auto);
        }
        applySqlModeVisuals();
        return;
    }
    const bool wasAuto = (m_sqlMode == SqlMode::Auto);
    const bool nowAuto = (m == SqlMode::Auto);
    m_sqlMode = m;
    if (m_slice && usingExternalReceiveSquelch()) {
        m_slice->setExternalReceiveAutoSquelch(nowAuto);
    } else if (m_slice && !usingEngineAutoSquelch()) {
        if (nowAuto) { m_slice->setDisplayAutoSquelchMarginDb(autoSqlMarginDb()); }
        m_slice->setDisplayAutoSquelch(nowAuto);
    }
    applySqlModeVisuals();

    // Notify any mirroring UI (VfoWidget's SQL button + slider) so it can
    // refresh label / color / slider role to match.  Fires before the
    // radio-push below so listeners see the new mode before any echo.
    emit sqlModeChanged(static_cast<int>(m));

    // Auto state is client-side only; tell the spectrum-side algorithm to
    // start or stop driving the level.
    if (wasAuto != nowAuto)
        emit sqlAutoChanged(nowAuto);

    // Re-gate the slice's status-echo handler on EVERY mode change, not only
    // the Auto edges: an echoed level counts as the operator's manual choice
    // only while we are in Manual.  Gating on `wasAuto != nowAuto` alone
    // would miss Off↔Manual entirely (wasAuto == nowAuto there), and would
    // leave the gate open across Auto→Off — the leg every return from Auto
    // to Manual goes through, since cycleSqlMode() runs Off→Manual→Auto→Off
    // (#4592).
    if (m_slice) m_slice->setSquelchEchoIsManual(m == SqlMode::Manual);

    // Absolute Auto starts at the accepted manual threshold until its own
    // pan supplies a floor. Only the external relative detector takes a margin.
    if (propagateToRadio && m_slice) {
        saveClientSquelchIntent();
        const bool sqOn = (m != SqlMode::Off);
        const int level = (m == SqlMode::Auto && usingExternalReceiveSquelch())
            ? autoSqlMarginDb()
            : sqlManualLevel();
        // For an absolute detector Auto starts from the accepted/manual
        // threshold. A dB margin is not an absolute threshold; the next FFT
        // supplies that through the spectrum's declared scale.
        if (m == SqlMode::Auto && usingEngineAutoSquelch()) {
            m_slice->setAutomaticSquelch(true, autoSqlMarginDb());
        } else {
            m_slice->setSquelch(sqOn, level);
        }
    }
}

void RxApplet::setAfGain(int pct)
{
    QSignalBlocker b(m_afSlider);
    m_afSlider->setValue(pct);
}

// ─── Slice wiring ─────────────────────────────────────────────────────────────

void RxApplet::setMaxSlices(int maxSlices)
{
    if (!m_sliceBtns.isEmpty()) {
        if (m_sliceBtns.size() == maxSlices) {
            return;
        }
        clearSliceButtons();
    }

    if (maxSlices <= 1) {
        m_sliceTabRow->setVisible(false);
        return;
    }

    // For ≤4 slices: inline on the header row (replace the static badge).
    // For >4 slices (6700): use the separate row above the header.
    const bool useInline = (maxSlices <= 4);
    QHBoxLayout* targetLayout = nullptr;
    int insertIdx = 0;

    if (useInline) {
        m_sliceBadge->setVisible(false);
        targetLayout = m_headerRow;
        // Insert at position 0 (where the badge was).  Hide the now-empty
        // slice-tab row above so it doesn't reserve a strip of vertical
        // space — the inline path uses the header row for slice tabs.
        insertIdx = 0;
        m_sliceTabRow->setVisible(false);
    } else {
        auto* layout = qobject_cast<QHBoxLayout*>(m_sliceTabRow->layout());
        targetLayout = layout;
        // Insert slice buttons before the stretch so receiver letters stay
        // left-aligned across the tab row.
        insertIdx = 0;
        m_sliceTabRow->setVisible(true);
    }

    for (int i = 0; i < maxSlices; ++i) {
        auto* btn = new QToolButton;
        btn->setText(QString(QChar('A' + i)));
        btn->setCheckable(true);
        btn->setEnabled(false);  // disabled until a slice occupies this slot
        btn->setFixedSize(22, 20);

        QString color = SliceColorManager::instance().hexActive(i);
        // Three slot states drive QSS via the `slotState` dynamic property:
        //   - "empty"   : no slice in this global slot (current default look)
        //   - "foreign" : another Multi-Flex client owns this slot (#2606,
        //                 dimmer than empty so it reads as "taken, not yours")
        //   - "ours"    : enabled, can be selected; uses the per-slice color
        ThemeManager::instance().applyStyleSheet(btn,
            sliceButtonStyle(color));

        m_sliceGroup->addButton(btn, i);
        targetLayout->insertWidget(insertIdx + i, btn);
        m_sliceBtns.append(btn);
    }

    if (!m_sliceButtonClicksConnected) {
        connect(m_sliceGroup, QOverload<int>::of(&QButtonGroup::idClicked),
                this, [this](int /*buttonId*/) {
            auto* btn = qobject_cast<QToolButton*>(m_sliceGroup->checkedButton());
            if (btn) {
                bool ok = false;
                int sliceId = btn->property("sliceId").toInt(&ok);
                if (ok) emit sliceActivationRequested(sliceId);
            }
        });
        m_sliceButtonClicksConnected = true;
    }

    if (!useInline) {
        m_sliceTabRow->setVisible(true);
    }

    // Re-apply the normal slice-tab palette after rebuild. Mute state belongs
    // on the speaker control; the slice tabs keep their identity colours.
    refreshAllMutedDim();
}

void RxApplet::clearSliceButtons()
{
    if (m_sliceBtns.isEmpty()) {
        return;
    }

    QSignalBlocker blocker(m_sliceGroup);
    while (!m_sliceBtns.isEmpty()) {
        QToolButton* btn = m_sliceBtns.takeLast();
        m_sliceGroup->removeButton(btn);
        delete btn;
    }

    m_sliceTabRow->setVisible(false);
    m_sliceBadge->setVisible(true);
}

void RxApplet::updateSliceButtons(const QList<SliceModel*>& slices, int activeSliceId)
{
    if (m_sliceBtns.isEmpty()) return;

    // Slot states drive both the QSS dynamic property and the per-button
    // configuration branch below.  Scoped to the function so the dispatch
    // is a typed switch rather than string compares.
    enum class SlotState { Ours, Foreign, Empty };

    // Build a map: slot index → SliceModel* for open slices we own.
    QMap<int, SliceModel*> slotToSlice;
    for (auto* s : slices)
        slotToSlice[s->sliceId()] = s;

    QSignalBlocker blocker(m_sliceGroup);
    const auto mode = SliceLabel::currentMode();
    const bool radioIdx = (mode == SliceLabel::Mode::RadioIndexed);

    // RadioIndexed layout, left to right: (1) owned slices in global-sliceId
    // order, per-client letter + 1-based slot subscript ("A₂"); (2) empty slots,
    // lettered sequentially after the owned set (the letter the radio would
    // assign); (3) foreign slots, shown as "—". Global mode: position == slot.
    QList<int> ownedSlots;
    for (auto it = slotToSlice.constBegin(); it != slotToSlice.constEnd(); ++it)
        ownedSlots.append(it.key());
    std::sort(ownedSlots.begin(), ownedSlots.end());

    QList<int> foreignSlots;
    QList<int> emptySlots;
    if (m_radioModel) {
        for (int i = 0; i < m_sliceBtns.size(); ++i) {
            if (slotToSlice.contains(i)) continue;
            if (m_radioModel->isSlotForeign(i)) foreignSlots.append(i);
            else                                emptySlots.append(i);
        }
    } else {
        for (int i = 0; i < m_sliceBtns.size(); ++i) {
            if (!slotToSlice.contains(i)) emptySlots.append(i);
        }
    }

    auto buildButtonStyle = [](int colourIdx) {
        const QString color = SliceColorManager::instance().hexActive(colourIdx);
        return sliceButtonStyle(color);
    };

    // Skip the stylesheet rebuild when a button's colour index is unchanged
    // (this loop runs often). Ours/foreign/empty transitions at the same index
    // are handled by the `slotState` property + QSS selectors via the
    // unpolish/polish at the end of the loop.
    auto applyStyleIfChanged = [](QToolButton* btn, int colourIdx,
                                   const QString& stylesheet) {
        btn->setProperty("normalStyleSheet", stylesheet);
        const QVariant prev = btn->property("colourIdx");
        if (prev.isValid() && prev.toInt() == colourIdx
            && btn->styleSheet() == stylesheet) {
            return;
        }
        btn->setProperty("colourIdx", colourIdx);
        btn->setProperty("sliceButtonsDimmed", false);
        ThemeManager::instance().applyStyleSheet(btn, stylesheet);
    };

    for (int btnPos = 0; btnPos < m_sliceBtns.size(); ++btnPos) {
        auto* btn = m_sliceBtns[btnPos];

        // Resolve which slot (if any) this button position represents,
        // and what state it's in.
        int slotId = -1;
        SliceModel* ourSlice = nullptr;
        SlotState state = SlotState::Empty;
        // The displayed sequential letter for empty slots in RadioIndexed
        // mode — only meaningful when state == Empty && radioIdx.
        QChar emptyLetter('?');

        if (radioIdx) {
            const int ownedN = ownedSlots.size();
            const int emptyN = emptySlots.size();
            if (btnPos < ownedN) {
                slotId = ownedSlots[btnPos];
                ourSlice = slotToSlice[slotId];
                state = SlotState::Ours;
            } else if (btnPos < ownedN + emptyN) {
                slotId = emptySlots[btnPos - ownedN];
                state = SlotState::Empty;
                emptyLetter = QChar('A' + btnPos);  // sequential after owned
            } else if (btnPos < ownedN + emptyN + foreignSlots.size()) {
                slotId = foreignSlots[btnPos - ownedN - emptyN];
                state = SlotState::Foreign;
            }
        } else {
            // Global mode: button position == global slot id (original).
            slotId = btnPos;
            if (slotToSlice.contains(btnPos)) {
                ourSlice = slotToSlice[btnPos];
                state = SlotState::Ours;
            } else if (m_radioModel && m_radioModel->isSlotForeign(btnPos)) {
                state = SlotState::Foreign;
            }
        }

        // Apply text + state-specific bits.
        if (state == SlotState::Ours) {
            btn->setText(SliceLabel::unicodeForm(slotId, ourSlice->letter()));
            btn->setEnabled(true);
            btn->setProperty("sliceId", slotId);
            btn->setProperty("slotState", "ours");
            const QString displayLetter = SliceLabel::plainText(slotId, ourSlice->letter());
            btn->setToolTip(QString("Slice %1 (global slot %2)")
                                .arg(displayLetter).arg(slotId + 1));
            btn->setChecked(slotId == activeSliceId);
            // Colour pairs with the displayed letter in RadioIndexed mode.
            const int colourIdx = SliceLabel::displayColorIndex(slotId, ourSlice->letter());
            applyStyleIfChanged(btn, colourIdx, buildButtonStyle(colourIdx));
        } else if (state == SlotState::Foreign) {
            // Foreign slots always render as "—" so they're visually
            // distinguishable from empty slots even with the dim styling
            // — colour-blind users couldn't separate grey/dim letters
            // from dim-letters before (#2606 follow-up).
            btn->setText(QString::fromUtf8("—"));
            btn->setEnabled(false);
            btn->setChecked(false);
            btn->setProperty("sliceId", QVariant());
            btn->setProperty("slotState", "foreign");
            const QString owner = m_radioModel
                                       ? m_radioModel->foreignSliceOwnerStation(slotId)
                                       : QString();
            btn->setToolTip(owner.isEmpty()
                                ? QString("Slot %1 — in use by another client")
                                      .arg(QChar('A' + slotId))
                                : QString("Slot %1 — in use by %2")
                                      .arg(QChar('A' + slotId)).arg(owner));
            // Foreign keeps its global slot colour as the base palette;
            // the slotState QSS override paints it in the dim grey scheme.
            applyStyleIfChanged(btn, slotId, buildButtonStyle(slotId));
        } else {
            // Empty / available slot.  In Global mode show the global
            // letter for the slot.  In RadioIndexed mode show the
            // sequential letter that the radio would assign if the user
            // claimed it (e.g. with one owned "A" slice, empty slots
            // show B, C, D).  Colour follows the displayed letter.
            const int colourPos = (slotId >= 0) ? slotId : btnPos;
            QString glyph;
            int colourIdx = colourPos;
            if (radioIdx) {
                glyph = QString(emptyLetter);
                colourIdx = (emptyLetter >= QChar('A') && emptyLetter <= QChar('H'))
                                ? emptyLetter.unicode() - 'A'
                                : colourPos;
            } else {
                glyph = QString(QChar('A' + colourPos));
            }
            btn->setText(glyph);
            btn->setEnabled(false);
            btn->setChecked(false);
            btn->setProperty("sliceId", QVariant());
            btn->setProperty("slotState", "empty");
            btn->setToolTip(QString("Slot %1 — empty").arg(QChar('A' + colourPos)));
            applyStyleIfChanged(btn, colourIdx, buildButtonStyle(colourIdx));
        }
        // Force a stylesheet re-evaluation so the slotState property change
        // is picked up by the QSS attribute selectors.
        btn->style()->unpolish(btn);
        btn->style()->polish(btn);
    }

    refreshAllMutedDim();
}

void RxApplet::setSlice(SliceModel* slice)
{
    m_pendingSquelchWrites.flush();
    if (m_slice != slice) {
        m_sqlSlider->setGate(SquelchGateState::Unavailable);
    }
    if (m_slice) disconnectSlice(m_slice);
    m_slice = slice;
    loadClientSquelchIntent();
    if (m_slice) connectSlice(m_slice);
    applySqlGateVisuals();
    syncAutoAgcThreshold();
    updateFreqLabel();
}

void RxApplet::setAntennaList(const QStringList& ants)
{
    if (ants.isEmpty()) return;
    m_antList = ants;
    updateAntennaButtons();
}

void RxApplet::setRadioModel(RadioModel* radioModel)
{
    m_pendingSquelchWrites.flush();
    QObject::disconnect(m_squelchDisconnectConnection);
    if (radioModel) {
        m_squelchDisconnectConnection = connect(radioModel, &RadioModel::connectionStateChanged,
            this, [this](bool connected) {
                if (!connected) {
                    m_pendingSquelchWrites.flush();
                }
            });
    }
    if (m_radioModel) {
        releaseTransmitFrequencyCheck();
        disconnect(m_radioModel, &RadioModel::antennaAliasesChanged,
                   this, &RxApplet::updateAntennaButtons);
        disconnect(m_radioModel, &RadioModel::stationAntennasChanged, this, nullptr);
        disconnect(m_radioModel, &RadioModel::slotOccupancyChanged,
                   this, nullptr);
        disconnect(m_radioModel, &RadioModel::capabilitiesChanged,
                   this, nullptr);
        disconnect(m_radioModel, &RadioModel::transmitFrequencyCheckChanged,
                   this, nullptr);
        disconnect(m_radioModel, &RadioModel::autoAgcThresholdAvailabilityChanged,
                   this, nullptr);
    }
    delete m_filterAvailability;
    m_filterAvailability = nullptr;
    m_radioModel = radioModel;
    m_receiveFilterControl = m_radioModel && m_radioModel->isConnected()
        ? m_radioModel->backendCapabilities().receiveFilterControl : std::nullopt;
    m_exclusiveSquelch = m_radioModel && m_radioModel->isConnected()
        ? exclusiveSquelchScaleValue(m_radioModel->backendCapabilities().squelchLevelScale) : std::nullopt;
    m_squelchGateModes = m_radioModel && m_radioModel->isConnected()
        ? m_radioModel->backendCapabilities().squelchGateModes : QStringList{};
    applySqlGateVisuals();
    if (!m_radioModel) {
        m_filterPassband->setEnabled(true);
        m_filterPassband->setAccessibleDescription(
            tr("Visual filter passband with draggable edges"));
    }
    if (m_radioModel) {
        m_filterAvailability = new ControlAvailabilityRegistry(*m_radioModel, this);
        m_filterAvailability->registerRestriction(m_panSlider,
            tr("Left/right balance is unavailable because this receiver supplies mono audio."),
            [this](bool, const RadioCapabilities& caps) {
                return !caps.sliceAudioControl || caps.sliceAudioControl->supports(SliceAudioRequest::Field::Pan)
                    || (m_slice && m_slice->externalReceiveReplacementActive());
            });
        m_filterAvailability->registerRestriction(m_txAntBtn,
            tr("This radio is receive-only; no transmit antenna is available"),
            txAntennaFieldAvailable);
        m_filterAvailability->registerRestriction(m_rxAntBtn,
            tr("This receiver has one fixed receive input"),
            [this](bool connected, const RadioCapabilities& caps) {
                const bool virtualAntennas = m_kiwiSdrManager
                    && !m_kiwiSdrManager->virtualAntennaTokens().isEmpty();
                return rxAntennaFieldAvailable(connected, caps, m_slice, virtualAntennas,
                    m_radioModel && m_radioModel->hasStationAntennas());
            });
        m_filterAvailability->registerRestriction(m_ritContainer,
            tr("Receive incremental tuning is unavailable in this mode"),
            [this](bool connected, const RadioCapabilities& caps) {
                return !connected || !caps.receiveDspControl
                    || (m_slice && caps.receiveDspControl->supports(
                        ReceiveDspControl::Feature::Rit, m_slice->mode()));
            });
        m_filterAvailability->registerWidget(m_autoAgcTButton,
            tr("Auto AGC-T requires a connected supported radio, an enabled license, and confirmed slice status"),
            [this](bool, const RadioCapabilities&) {
                return m_radioModel->autoAgcThresholdUnavailableReason(m_slice).isEmpty();
            },
            [this] { return m_slice && m_slice->agcThresholdMode()
                == AgcThresholdMode::Automatic; }, false);
        connect(m_radioModel, &RadioModel::autoAgcThresholdAvailabilityChanged,
                this, &RxApplet::syncAutoAgcThreshold);
        const auto supportsSquelch = [this](bool connected, const RadioCapabilities& caps) {
            if (!m_slice) {
                return !exclusiveSquelchScale(caps.squelchLevelScale);
            }
            return ModeFilters::squelchAvailableInMode(m_slice->mode(),
                connected && caps.squelchLevelScale ? &*caps.squelchLevelScale : nullptr,
                connected && caps.hasModeIndependentSquelch, usingExternalReceiveSquelch());
        };
        m_filterAvailability->registerWidget(m_sqlBtn,
            tr("Squelch is unavailable in this receive mode"), supportsSquelch,
            [this] { return m_sqlMode != SqlMode::Off; });
        m_filterAvailability->registerWidget(m_sqlSlider,
            tr("Enable squelch in a supported receive mode to adjust its threshold"),
            [this, supportsSquelch](bool connected, const RadioCapabilities& caps) {
                return supportsSquelch(connected, caps) && m_sqlMode != SqlMode::Off;
            },
            [this] { return m_sqlMode != SqlMode::Off; });
        m_filterAvailability->registerWidget(m_filterPassband,
            tr("Receive filter adjustment is unavailable in this mode"),
            [this](bool, const RadioCapabilities& caps) {
                return !m_slice || ModeFilters::fmFilterAdjustable(m_slice->mode(),
                    caps.receiveFilterControl ? &*caps.receiveFilterControl : nullptr,
                    !m_radioFilterWidths.isEmpty());
            }, [] { return true; });
    }
    if (m_radioModel) {
        connect(m_radioModel, &RadioModel::antennaAliasesChanged,
                this, &RxApplet::updateAntennaButtons);
        // Re-evaluate the RX ANT restriction first (a switch bound later opens
        // it), then redraw, so a lifted restriction does not restore a stale tooltip.
        connect(m_radioModel, &RadioModel::stationAntennasChanged, this, [this] {
            if (m_filterAvailability) { m_filterAvailability->refreshEngaged(); }
            updateAntennaButtons();
        });
        // Slot-occupancy changes (other Multi-Flex clients connecting /
        // disconnecting, slots claimed / released) restyle the slice tab
        // row so foreign slots dim and free slots open back up (#2606).
        connect(m_radioModel, &RadioModel::slotOccupancyChanged,
                this, [this](int /*sliceId*/) {
            if (!m_radioModel) return;
            const int active = m_slice ? m_slice->sliceId() : -1;
            updateSliceButtons(m_radioModel->slices(), active);
        });
        connect(m_radioModel, &RadioModel::capabilitiesChanged, this,
                [this](bool connected, const RadioCapabilities& caps) {
            m_receiveFilterControl = connected ? caps.receiveFilterControl : std::nullopt;
            m_exclusiveSquelch = connected ? exclusiveSquelchScaleValue(caps.squelchLevelScale) : std::nullopt;
            m_squelchGateModes = connected ? caps.squelchGateModes : QStringList{};
            applySqlGateVisuals();
            if (m_exclusiveSquelch && m_slice && !m_clientSquelchScope.hasRadioIdentity()) {
                setSlice(m_slice);
            }
            updateAntennaButtons();
            configureRepeaterReverseControl();
            configureFmToneControls();
            syncAgcSliderFromSlice();
            if (m_slice) {
                updateModeSettings(m_slice->mode());
            }
        });
        connect(m_radioModel, &RadioModel::transmitFrequencyCheckChanged, this,
                [this](bool on) {
            if (usesTransmitFrequencyCheck() && m_revBtn) {
                m_revBtn->setDown(on);
            }
        });
        // All-muted dim feedback: hook audioMuteChanged on every owned
        // slice so the slice-tab row dims when every owned slice is
        // muted (and brightens the moment any one unmutes).
        //
        // Critical: connect via member-function pointer, NOT a lambda —
        // Qt::UniqueConnection silently rejects lambda slots (the
        // connection is not made and Qt emits a runtime warning).  A
        // member-function pointer pairs correctly with UniqueConnection
        // so we get exactly one listener per (slice, applet) pair.
        connect(m_radioModel, &RadioModel::sliceAdded, this,
                [this](SliceModel* slice) {
            if (!slice) return;
            connect(slice, &SliceModel::audioMuteChanged,
                    this, &RxApplet::refreshAllMutedDim,
                    Qt::UniqueConnection);
            refreshAllMutedDim();
        });
        connect(m_radioModel, &RadioModel::sliceRemoved,
                this, &RxApplet::refreshAllMutedDim);
        for (SliceModel* s : m_radioModel->slices()) {
            if (!s) continue;
            connect(s, &SliceModel::audioMuteChanged,
                    this, &RxApplet::refreshAllMutedDim,
                    Qt::UniqueConnection);
        }
        refreshAllMutedDim();
    }
    updateAntennaButtons();
    configureRepeaterReverseControl();
    configureFmToneControls();
    syncAgcSliderFromSlice();
    syncAutoAgcThreshold();
    if (m_slice) {
        if (m_exclusiveSquelch) { setSlice(m_slice); }
        updateModeSettings(m_slice->mode());
    }
}

void RxApplet::configureFmToneControls()
{
    if (!m_toneModeCmb || !m_toneValueCmb || !m_toneRxValueCmb
        || !m_dtcsCodeCmb || !m_dtcsPolarityCmb || !m_dtcsContainer
        || !m_fmLayout) {
        return;
    }
    const bool connected = m_radioModel && m_radioModel->isConnected();
    const RadioCapabilities caps = connected
        ? m_radioModel->backendCapabilities() : RadioCapabilities{};
    const bool repeaterAvailable = !connected || caps.hasFmRepeaterOffset;
    if (m_offsetSpin) {
        m_offsetSpin->setEnabled(repeaterAvailable);
    }
    if (m_offsetDown) {
        m_offsetDown->setEnabled(repeaterAvailable);
    }
    if (m_simplexBtn) {
        m_simplexBtn->setEnabled(repeaterAvailable);
    }
    if (m_offsetUp) {
        m_offsetUp->setEnabled(repeaterAvailable);
    }
    const FmTonePresentation presentation = connected
        ? caps.fmTonePresentation : FmTonePresentation::Legacy;
    configureCtcssToneComboLabels(
        m_toneValueCmb, presentation, FmToneRole::Tx);
    configureCtcssToneComboLabels(
        m_toneRxValueCmb, presentation, FmToneRole::Rx);
    const QString sliceMode = m_slice ? m_slice->mode() : QString();
    const bool modeEligible = sliceMode == QLatin1String("FM")
        || sliceMode == QLatin1String("NFM") || sliceMode == QLatin1String("DFM");
    const QString selected = m_slice
        ? m_slice->fmToneMode() : m_toneModeCmb->currentData().toString();
    const QStringList modes = presentation == FmTonePresentation::Ctcss
        ? caps.fmToneModes : legacyFmToneModes();
    {
        QSignalBlocker blocker(m_toneModeCmb);
        m_toneModeCmb->clear();
        for (const QString& mode : modes) {
            m_toneModeCmb->addItem(fmToneModeDisplayLabel(mode), mode);
        }
        int index = m_toneModeCmb->findData(selected);
        if (index < 0 && presentation != FmTonePresentation::Ctcss) {
            index = m_toneModeCmb->findData(QStringLiteral("off"));
        }
        m_toneModeCmb->setCurrentIndex(index);
    }
    m_toneModeCmb->setVisible(modeEligible && presentation != FmTonePresentation::Hidden);
    const QString mode = m_toneModeCmb->currentData().toString();
    {
        const int selectedCode = m_slice ? m_slice->fmDtcsCode()
                                         : m_dtcsCodeCmb->currentData().toInt();
        QSignalBlocker blocker(m_dtcsCodeCmb);
        m_dtcsCodeCmb->clear();
        const QString role = fmDtcsCodeRole(mode);
        for (const int code : caps.fmDtcsCodes) {
            m_dtcsCodeCmb->addItem(
                QStringLiteral("%1: %2")
                    .arg(role, QStringLiteral("%1").arg(code, 3, 10, QLatin1Char('0'))),
                code);
        }
        const int index = m_dtcsCodeCmb->findData(selectedCode);
        m_dtcsCodeCmb->setCurrentIndex(index);
    }
    const bool tx = fmToneUsesCtcssTx(mode);
    const bool rx = fmToneUsesCtcssRx(mode);
    const bool dtcs = fmToneUsesDtcs(mode);
    const bool dtcsIsTx = fmToneUsesDtcsTx(mode);
    m_fmLayout->removeWidget(m_dtcsContainer);
    // Item 0 is always tone mode. TX occupies the next visible control slot;
    // an RX-only DTCS row follows the fixed CTCSS TX/RX slots instead.
    m_fmLayout->insertWidget(dtcsIsTx ? 1 : 3, m_dtcsContainer);
    {
        const bool txReverse = m_slice && m_slice->fmDtcsTxReverse();
        const bool rxReverse = m_slice && m_slice->fmDtcsRxReverse();
        const QString selectedPolarity = QStringLiteral("%1%2")
            .arg(txReverse ? QLatin1Char('R') : QLatin1Char('N'))
            .arg(rxReverse ? QLatin1Char('R') : QLatin1Char('N'));
        QSignalBlocker blocker(m_dtcsPolarityCmb);
        m_dtcsPolarityCmb->clear();
        for (const FmDtcsPolarityChoice& choice
             : fmDtcsPolarityChoices(mode, txReverse, rxReverse)) {
            m_dtcsPolarityCmb->addItem(choice.label, choice.value);
        }
        m_dtcsPolarityCmb->setCurrentIndex(
            m_dtcsPolarityCmb->findData(selectedPolarity));
    }
    m_toneValueCmb->setVisible(modeEligible && (presentation == FmTonePresentation::Legacy
        || (presentation == FmTonePresentation::Ctcss && tx)));
    m_toneValueCmb->setEnabled(tx);
    m_toneRxValueCmb->setVisible(modeEligible
        && presentation == FmTonePresentation::Ctcss && rx);
    m_toneRxValueCmb->setEnabled(rx);
    m_dtcsCodeCmb->setVisible(modeEligible
        && presentation == FmTonePresentation::Ctcss && dtcs);
    m_dtcsCodeCmb->setEnabled(dtcs);
    m_dtcsPolarityCmb->setVisible(modeEligible
        && presentation == FmTonePresentation::Ctcss && dtcs);
    m_dtcsPolarityCmb->setEnabled(dtcs);
    m_dtcsContainer->setVisible(modeEligible
        && presentation == FmTonePresentation::Ctcss && dtcs);
}

bool RxApplet::usesTransmitFrequencyCheck() const
{
    return m_radioModel && m_radioModel->isConnected()
        && m_radioModel->backendCapabilities().hasTransmitFrequencyCheck;
}

void RxApplet::configureRepeaterReverseControl()
{
    if (!m_revBtn) {
        return;
    }
    const bool xfc = usesTransmitFrequencyCheck();
    if (!xfc) {
        releaseTransmitFrequencyCheck();
    }
    QSignalBlocker blocker(m_revBtn);
    m_revBtn->setText(xfc ? QStringLiteral("XFC") : QStringLiteral("REV"));
    m_revBtn->setAccessibleName(xfc ? QStringLiteral("Transmit frequency check")
                                    : QStringLiteral("Reverse repeater offset"));
    m_revBtn->setCheckable(!xfc);
    m_revBtn->setChecked(false);
    m_revBtn->setDown(xfc && m_radioModel->transmitFrequencyCheck());
    // REV is gated here, not in configureFmToneControls(): the button is XFC
    // when hasTransmitFrequencyCheck, else REV, and only REV moves the
    // repeater offset. The capabilities are independent (IC-7300MK2: XFC
    // without duplex), so gate on the personality the button is wearing.
    const bool connected = m_radioModel && m_radioModel->isConnected();
    const bool repeaterAvailable = !connected
        || m_radioModel->backendCapabilities().hasFmRepeaterOffset;
    m_revBtn->setEnabled(xfc || repeaterAvailable);
    // AGENTS.md: "unavailable (the radio lacks it, dimmed WITH A STATED
    // REASON)", and the reason "must reach a screen reader via
    // accessibleDescription ... because a tooltip is a mouse affordance that is
    // never announced". Cleared when the control is live so a stale reason
    // cannot be read out over a working button.
    m_revBtn->setAccessibleDescription((xfc || repeaterAvailable)
        ? QString()
        : QStringLiteral("Unavailable: this radio declares no repeater duplex "
                         "offset, so there is nothing for REV to reverse."));
    if (!xfc) {
        m_xfcHeldByThisControl = false;
    }
}

void RxApplet::releaseTransmitFrequencyCheck()
{
    if (!m_xfcHeldByThisControl) {
        m_xfcHeldByThisControl = false;
        return;
    }
    m_xfcHeldByThisControl = false;
    if (m_revBtn) {
        m_revBtn->setDown(false);
    }
    if (m_radioModel) {
        m_radioModel->setTransmitFrequencyCheck(false);
    }
}

void RxApplet::setKiwiSdrManager(KiwiSdrManager* manager)
{
    if (m_kiwiSdrManager) {
        disconnect(m_kiwiSdrManager, &KiwiSdrManager::profilesChanged,
                   this, &RxApplet::updateAntennaButtons);
        disconnect(m_kiwiSdrManager, &KiwiSdrManager::sliceAssignmentChanged,
                   this, nullptr);
    }
    m_kiwiSdrManager = manager;
    if (m_kiwiSdrManager) {
        connect(m_kiwiSdrManager, &KiwiSdrManager::profilesChanged,
                this, &RxApplet::updateAntennaButtons);
        connect(m_kiwiSdrManager, &KiwiSdrManager::sliceAssignmentChanged,
                this, [this](int sliceId, const QString&) {
            if (m_slice && m_slice->sliceId() == sliceId) {
                updateAntennaButtons();
                applySqlModeVisuals();
                emit sqlModeChanged(static_cast<int>(m_sqlMode));
                emit sqlAutoChanged(m_sqlMode == SqlMode::Auto);
                m_slice->setSquelchEchoIsManual(m_sqlMode == SqlMode::Manual);
            }
        });
    }
    updateAntennaButtons();
}

void RxApplet::setTransmitModel(TransmitModel* txModel)
{
    if (m_txModel) m_txModel->disconnect(this);
    m_txModel = txModel;
    if (!m_txModel) return;

    // Sync QSK indicator from transmit model's break_in state
    {
        QSignalBlocker b(m_qskBtn);
        m_qskBtn->setChecked(m_txModel->cwBreakIn());
    }
    connect(m_txModel, &TransmitModel::phoneStateChanged, this, [this] {
        QSignalBlocker b(m_qskBtn);
        m_qskBtn->setChecked(m_txModel->cwBreakIn());
    });
}

QString RxApplet::antennaMenuLabel(const QString& token,
                                   const QStringList& options) const
{
    if (m_kiwiSdrManager) {
        const QString profileId =
            m_kiwiSdrManager->profileIdForVirtualAntennaToken(token);
        if (!profileId.isEmpty()) {
            return m_kiwiSdrManager->displayName(profileId);
        }
    }
    if (!m_radioModel)
        return token;
    return m_radioModel->antennaDisplayName(
        token, m_radioModel->antennaAliasNeedsDisambiguation(token, options));
}

QStringList RxApplet::rxAntennaOptions() const
{
    if (m_radioModel && m_radioModel->isConnected()
        && !m_radioModel->backendCapabilities().canTransmit && m_slice
        && !m_slice->rxAntennaList().isEmpty()) {
        return m_slice->rxAntennaList();
    }
    QStringList options;
    auto append = [&options](const QString& token) {
        if (!token.isEmpty() && !options.contains(token)) {
            options.append(token);
        }
    };

    if (m_slice) {
        for (const QString& ant : m_slice->rxAntennaList()) {
            append(ant);
        }
    }

    for (const QString& ant : m_antList) {
        append(ant);
    }

    if (m_radioModel) {
        for (const QString& ant : m_radioModel->rxAntennaMenuTokens()) {
            append(ant);
        }
    }

    if (m_slice) {
        append(m_slice->rxAntenna());
    }
    return options;
}

QStringList RxApplet::withKiwiReceivers(QStringList options) const
{
    if (m_kiwiSdrManager) {
        for (const QString& ant : m_kiwiSdrManager->virtualAntennaTokens()) {
            if (!ant.isEmpty() && !options.contains(ant)) {
                options.append(ant);
            }
        }
    }
    return options;
}

QString RxApplet::currentRxAntennaChoice() const
{
    if (!m_slice) { return {}; }
    const QString profileId = m_kiwiSdrManager
        ? m_kiwiSdrManager->assignedProfileForSlice(m_slice->sliceId())
        : QString();
    return profileId.isEmpty() ? m_slice->rxAntenna()
                               : m_kiwiSdrManager->virtualAntennaToken(profileId);
}

QString RxApplet::nextRxAntennaChoice() const
{
    if (!m_slice) { return {}; }
    const QStringList choices = rxAntennaChoices();
    const QString current = currentRxAntennaChoice();
    const int at = static_cast<int>(choices.indexOf(current));
    for (int step = 1; step <= choices.size(); ++step) {
        const QString& choice = choices.at((at + step) % choices.size());
        const QString profileId = m_kiwiSdrManager
            ? m_kiwiSdrManager->profileIdForVirtualAntennaToken(choice)
            : QString();
        const int user = profileId.isEmpty()
            ? -1 : m_kiwiSdrManager->assignedSliceForProfile(profileId);
        if (choice != current && (user < 0 || user == m_slice->sliceId())) {
            return choice;
        }
    }
    return {};
}

QStringList RxApplet::txAntennaOptions() const
{
    if (m_radioModel && m_radioModel->isConnected()
        && !m_radioModel->backendCapabilities().canTransmit) { return {}; }
    QStringList options;
    auto append = [&options](const QString& token) {
        if (!token.isEmpty() && !options.contains(token))
            options.append(token);
    };

    if (m_slice && !m_slice->txAntennaList().isEmpty()) {
        for (const QString& ant : m_slice->txAntennaList())
            append(ant);
        append(m_slice->txAntenna());
        return options;
    }

    for (const QString& ant : m_antList) {
        if (likelyTxAntennaFallbackToken(ant))
            append(ant);
    }
    if (m_slice)
        append(m_slice->txAntenna());
    return options;
}

void RxApplet::updateAntennaButton(QPushButton* button, const QString& token, bool tx)
{
    if (!button)
        return;

    QString effectiveToken = token;
    if (tx && m_radioModel && m_radioModel->isConnected()
        && !m_radioModel->backendCapabilities().canTransmit) {
        effectiveToken = tr("None");
    }
    if (!tx && m_kiwiSdrManager && m_slice) {
        const QString profileId =
            m_kiwiSdrManager->assignedProfileForSlice(m_slice->sliceId());
        if (!profileId.isEmpty()) {
            effectiveToken = m_kiwiSdrManager->virtualAntennaToken(profileId);
        }
    }

    const QString profileId = m_kiwiSdrManager
        ? m_kiwiSdrManager->profileIdForVirtualAntennaToken(effectiveToken)
        : QString();
    const QString shortLabel = !profileId.isEmpty()
        ? m_kiwiSdrManager->displayName(profileId)
        : (m_radioModel
            ? m_radioModel->antennaShortDisplayName(effectiveToken, 6)
            : effectiveToken);
    const QFontMetrics fm(button->font());
    constexpr int kMinWidth = 30;
    constexpr int kMaxWidth = 58;
    constexpr int kPad = 8;
    const QString text = fm.elidedText(shortLabel, Qt::ElideRight, kMaxWidth - kPad);
    button->setText(text);
    button->setFixedWidth(qBound(kMinWidth, fm.horizontalAdvance(text) + kPad, kMaxWidth));

    const QString full = !profileId.isEmpty()
        ? m_kiwiSdrManager->displayName(profileId)
        : (m_radioModel
            ? m_radioModel->antennaDisplayName(
                  effectiveToken, !m_radioModel->antennaAlias(effectiveToken).isEmpty())
            : effectiveToken);
    button->setToolTip(!profileId.isEmpty()
        ? QStringLiteral("Receive antenna: %1").arg(full)
        : QStringLiteral("%1 antenna port: %2")
              .arg(tx ? QStringLiteral("Transmit") : QStringLiteral("Receive"),
                   full));

    // A Kiwi receiver on this slice still wins for RX.
    if (profileId.isEmpty()) {
        if (const auto station = stationAntennaField(m_radioModel, m_slice, tx)) {
            const QString stationText =
                fm.elidedText(station->text, Qt::ElideRight, kMaxWidth - kPad);
            button->setText(stationAntennaActionText(stationText));
            button->setFixedWidth(
                qBound(kMinWidth, fm.horizontalAdvance(stationText) + kPad, kMaxWidth));
            button->setToolTip(station->toolTip);
        }
    }
    if (m_filterAvailability) { m_filterAvailability->refreshEngaged(); }
}

void RxApplet::updateAntennaButtons()
{
    if (!m_slice)
        return;
    updateAntennaButton(m_rxAntBtn, m_slice->rxAntenna(), false);
    updateAntennaButton(m_txAntBtn, m_slice->txAntenna(), true);
}

void RxApplet::refreshFilterWidth()
{
    if (!m_slice) return;
    // Mirror VfoWidget::updateFilterLabel: show "AUTO" while the adaptive filter
    // holds a confident live fit, otherwise the normal width readout. Keeps this
    // label in sync with the VFO flag's (#794/#1225/#2197 two-readout drift)
    // instead of animating a gliding number against the flag's "AUTO". (#3945)
    if (m_slice->adaptiveFilterEnabled() && m_slice->adaptiveActive()) {
        m_filterWidthLbl->setText(QStringLiteral("AUTO"));
    } else {
        m_filterWidthLbl->setText(formatFilterWidth(
            m_slice->filterLow(), m_slice->filterHigh(), m_slice->mode()));
    }
}

void RxApplet::connectSlice(SliceModel* s)
{
    connect(s, &SliceModel::receiveAgcRequested, this, [this] {
        if (m_slice && m_slice->receiveControlsConfirmed()) {
            updateAgcCombo();
            syncAgcSliderFromSlice();
        }
    });
    connect(s, &SliceModel::agcThresholdModeChanged,
            this, &RxApplet::syncAutoAgcThreshold);
    connect(s, &SliceModel::externalReceiveReplacementChanged,
            this, &RxApplet::syncAutoAgcThreshold);
    syncAutoAgcThreshold();
    // ── Header ─────────────────────────────────────────────────────────────

    // Slice badge — display follows SliceLetterDisplay AppSettings (#2606).
    m_sliceBadge->setText(SliceLabel::richText(s->sliceId(), s->letter()));
    const int sid = s->sliceId();
    // Colour pairs with the visible letter — see SliceLabel::displayColorIndex.
    const int colourIdx = SliceLabel::displayColorIndex(sid, s->letter());
    ThemeManager::instance().applyStyleSheet(m_sliceBadge,
        QString("QLabel { background: %1; color: #000000; "
                "border-radius: 3px; font-weight: bold; font-size: 11px; }")
            .arg(SliceColorManager::instance().hexActive(colourIdx)));

    // Lock
    {
        QSignalBlocker b(m_lockBtn);
        m_lockBtn->setChecked(s->isLocked());
        m_lockBtn->setText(s->isLocked() ? "\U0001F512" : "\U0001F513");
    }
    connect(s, &SliceModel::lockedChanged, this, [this, s](bool locked) {
        QSignalBlocker b(m_lockBtn);
        m_lockBtn->setChecked(locked);
        m_lockBtn->setText(locked ? "\U0001F512" : "\U0001F513");
        if (locked && m_freqStack && m_freqStack->currentIndex() == 1) {
            m_freqEdit->setText(QString::number(s->frequency(), 'f', 6));
            m_freqStack->setCurrentIndex(0);
            m_freqEdit->clearFocus();
        }
    });

    // Per-client letter refresh — Multi-Flex sessions can deliver
    // index_letter after slice creation (#2606).
    connect(s, &SliceModel::letterChanged, this,
            [this, s](const QString&) {
        m_sliceBadge->setText(SliceLabel::richText(s->sliceId(), s->letter()));
        // Tab row also needs to pick up the new letter on the active
        // slice's button.
        if (m_radioModel) {
            updateSliceButtons(m_radioModel->slices(), s->sliceId());
        }
    });

    // RX antenna
    updateAntennaButton(m_rxAntBtn, s->rxAntenna(), false);
    connect(s, &SliceModel::rxAntennaChanged, this, [this](const QString& ant) {
        updateAntennaButton(m_rxAntBtn, ant, false);
    });
    connect(s, &SliceModel::rxAntennaListChanged,
            this, [this](const QStringList&) { updateAntennaButtons(); });

    // TX antenna
    updateAntennaButton(m_txAntBtn, s->txAntenna(), true);
    connect(s, &SliceModel::txAntennaChanged, this, [this](const QString& ant) {
        updateAntennaButton(m_txAntBtn, ant, true);
    });
    connect(s, &SliceModel::txAntennaListChanged,
            this, [this](const QStringList&) { updateAntennaButtons(); });

    // Filter width label
    refreshFilterWidth();

    // QSK
    {
        QSignalBlocker b(m_qskBtn);
        m_qskBtn->setChecked(s->qskOn());
    }
    connect(s, &SliceModel::qskChanged, this, [this](bool on) {
        QSignalBlocker b(m_qskBtn); m_qskBtn->setChecked(on);
    });

    // TX slice badge
    auto updateTxBadge = [this](bool tx) {
        ThemeManager::instance().applyStyleSheet(m_txBadge, tx
            ? "QPushButton { background: {{color.tile.danger|#c03030}}; color: {{color.tile.dangerInk|#ffffff}}; "
              "border-radius: 3px; border: none; font-weight: bold; font-size: 10px;"
              " padding: 0px; margin: 0px; }"
              "QPushButton:hover { background: {{color.tile.dangerHover|#d04040}}; }"
            : "QPushButton { background: {{color.tile.key|#405060}}; color: {{color.tile.keyInk|#ffffff}}; "
              "border-radius: 3px; border: none; font-weight: bold; font-size: 10px;"
              " padding: 0px; margin: 0px; }"
              "QPushButton:hover { background: {{color.tile.keyHover|#506070}}; }");
    };
    updateTxBadge(s->isTxSlice());
    connect(s, &SliceModel::txSliceChanged, this, updateTxBadge);

    // Mode combo
    {
        QSignalBlocker b(m_modeCombo);
        int idx = m_modeCombo->findText(s->mode());
        if (idx >= 0) m_modeCombo->setCurrentIndex(idx);
    }
    connect(s, &SliceModel::modeListChanged, this, [this](const QStringList& modes) {
        if (modes.isEmpty()) return;          // keep static fallback list (#891)
        QSignalBlocker b(m_modeCombo);
        QString cur = m_modeCombo->currentText();
        m_modeCombo->clear();
        m_modeCombo->addItems(filterUnavailableDigitalVoiceModes(modes));
        int idx = m_modeCombo->findText(cur);
        if (idx >= 0) m_modeCombo->setCurrentIndex(idx);
    });
    if (!s->modeList().isEmpty()) {
        QSignalBlocker b(m_modeCombo);
        QString cur = m_modeCombo->currentText();
        m_modeCombo->clear();
        m_modeCombo->addItems(filterUnavailableDigitalVoiceModes(s->modeList()));
        int idx = m_modeCombo->findText(cur);
        if (idx >= 0) m_modeCombo->setCurrentIndex(idx);
    }
    connect(s, &SliceModel::modeChanged, this, [this](const QString& mode) {
        QSignalBlocker b(m_modeCombo);
        int idx = m_modeCombo->findText(mode);
        if (idx >= 0) m_modeCombo->setCurrentIndex(idx);
        updateModeSettings(mode);
        syncAgcSliderFromSlice();
    });

    // Initialize filter/step arrays for the current mode
    updateModeSettings(s->mode());

    // Frequency display (XX.XXX.XXX format)
    updateFreqLabel();
    connect(s, &SliceModel::frequencyChanged, this, [this](double) {
        updateFreqLabel();
    });
    // Blocked tune: cancel any in-flight direct-entry (widget-local side
    // effect), then let lockedFeedbackActiveChanged drive the LOCKED repaint
    // (single source of truth in SliceModel — see #2983).
    connect(s, &SliceModel::tuneBlockedByLock, this, [this] {
        if (m_freqStack && m_freqStack->currentIndex() == 1) {
            m_freqEdit->setText(QString::number(m_slice->frequency(), 'f', 6));
            m_freqStack->setCurrentIndex(0);
            m_freqEdit->clearFocus();
        }
    });
    connect(s, &SliceModel::lockedFeedbackActiveChanged,
            this, [this](bool) { updateFreqLabel(); });

    // ── Filter ─────────────────────────────────────────────────────────────
    updateFilterButtons();
    m_filterPassband->setFilter(s->filterLow(), s->filterHigh());
    m_filterPassband->setMode(s->mode());
    connect(s, &SliceModel::filterChanged, this, [this](int lo, int hi) {
        updateFilterButtons();
        refreshFilterWidth();
        m_filterPassband->setFilter(lo, hi);
    });
    connect(s, &SliceModel::modeChanged, this, [this](const QString& mode) {
        m_filterPassband->setMode(mode);
        refreshFilterWidth();
    });
    connect(s, &SliceModel::rttyShiftChanged, this, [this](int) {
        refreshRttyFilterFloor();
    });
    // Keep the width label switching between "AUTO" and the number as the
    // adaptive filter engages/disengages, matching the VFO flag. (#3945 review)
    connect(s, &SliceModel::adaptiveActiveChanged, this, [this](bool) {
        refreshFilterWidth();
    });

    // AGC mode
    updateAgcCombo();
    connect(s, &SliceModel::agcModeChanged, this, [this](const QString&) {
        updateAgcCombo();
        syncAgcSliderFromSlice();
    });
    connect(s, &SliceModel::externalReceiveAgcModeChanged,
            this, [this](const QString&) {
        updateAgcCombo();
        syncAgcSliderFromSlice();
    });

    // AGC threshold / off level — slider switches based on AGC mode
    syncAgcSliderFromSlice();
    connect(s, &SliceModel::agcThresholdChanged, this, [this](int v) {
        Q_UNUSED(v);
        if (m_slice && m_slice->receiveAgcMode() != "off") {
            syncAgcSliderFromSlice();
        }
    });
    connect(s, &SliceModel::externalReceiveAgcThresholdChanged,
            this, [this](int v) {
        Q_UNUSED(v);
        if (m_slice && m_slice->receiveAgcMode() != "off") {
            syncAgcSliderFromSlice();
        }
    });
    connect(s, &SliceModel::agcOffLevelChanged, this, [this](int v) {
        Q_UNUSED(v);
        if (m_slice && m_slice->receiveAgcMode() == "off") {
            syncAgcSliderFromSlice();
        }
    });
    connect(s, &SliceModel::externalReceiveAgcOffLevelChanged,
            this, [this](int v) {
        Q_UNUSED(v);
        if (m_slice && m_slice->receiveAgcMode() == "off") {
            syncAgcSliderFromSlice();
        }
    });

    // Audio mute — icon-only state (button is not checkable; double-click
    // routes to muteAllToggled via eventFilter).  The icon flips when the
    // radio acks the mute change via audioMuteChanged so the source of
    // truth is the slice state, not the click.
    applyAudioIcon(m_muteBtn, AudioIcon::Speaker, s->audioMute(), 16);
    connect(s, &SliceModel::audioMuteChanged, this, [this](bool muted) {
        applyAudioIcon(m_muteBtn, AudioIcon::Speaker, muted, 16);
    });

    // Audio pan
    {
        QSignalBlocker b(m_panSlider);
        m_panSlider->setValue(s->audioPan());
    }
    connect(s, &SliceModel::audioPanChanged, this, [this](int v) {
        QSignalBlocker b(m_panSlider);
        m_panSlider->setValue(v);
    });

    auto applySquelchState = [this](bool on, int level, bool externalReceive) {
        if (!externalReceive && usingEngineAutoSquelch()) {
            if (on && !m_slice->automaticSquelch()) { setManualSqlLevelForCurrentSurface(level); }
            const SqlMode mode = !on ? SqlMode::Off
                : (m_slice->automaticSquelch() ? SqlMode::Auto : SqlMode::Manual);
            setSqlMode(mode, /*propagateToRadio=*/false);
            emit autoSqlMarginDbChanged(autoSqlMarginDb());
            emit squelchStateChanged(on, level);
            return;
        }
        if (!externalReceive && m_clientSqlAwaitingReport) {
            if (!m_slice->squelchStateKnown()) {
                return;
            }
            m_clientSqlAwaitingReport = false;
            if (m_clientManualSqlLevel && (!on || m_restoreAutoSql)) {
                m_slice->setManualSquelchLevel(*m_clientManualSqlLevel);
            }
            // Wait for real readback before enabling the algorithm. A radio
            // now reporting Off wins over old client Auto intent. An enabled
            // manual radio threshold is otherwise adopted by the usual path.
            if (on && m_restoreAutoSql) {
                setSqlMode(SqlMode::Auto, /*propagateToRadio=*/false);
            } else if (!on && m_restoreAutoSql) {
                saveClientSquelchIntent();
            }
        }
        if (!externalReceive && !on && m_clientSquelchScope.hasRadioIdentity()
            && m_clientManualSqlLevel) {
            // Icom Off is zero on the wire, not the previous manual choice.
            m_slice->setManualSquelchLevel(*m_clientManualSqlLevel);
        }
        // A band/profile restore can enable SQL and publish its manual level
        // in the same status while our echo gate still reflects Off (#5501).
        // Adopt that level before setSqlMode() repaints from the manual cache.
        // SliceModel publishes SQL before modeChanged for a combined delta;
        // the button's enabled state can still describe the previous mode.
        const bool radioEnablesManual =
            on && m_sqlMode == SqlMode::Off
            && squelchAvailableInMode(m_slice->mode());
        // In Auto mode the slider represents the operator-chosen dB margin,
        // NOT the algorithm-suggested threshold — skip the value update so
        // the algorithm's tick-by-tick setSquelch echoes don't overwrite
        // the user's margin choice.  The spectrum-side yellow SQL line
        // still tracks `level` via MainWindow.
        if (m_sqlMode != SqlMode::Auto) {
            QSignalBlocker blocker(m_sqlSlider);
            m_sqlSlider->setValue(level);
            // Keep only the Flex manual-level cache in sync with radio-side
            // squelch changes. Kiwi replacement SQL is independent and lives
            // in the external receive state on the slice.
            if (!externalReceive
                && (!m_clientSquelchScope.hasRadioIdentity() || on)
                && !m_slice->restoreManualSquelchAfterMode()
                && (m_sqlMode == SqlMode::Manual || radioEnablesManual)) {
                setManualSqlLevelForCurrentSurface(level);
            }
        }
        // Auto drives setSquelch every algorithm tick; don't demote out of
        // Auto when the echo arrives with squelch-on.  Only flip the mode
        // when the source reports squelch-off or when we were Off and
        // squelch came on.
        bool modeChanged = false;
        if (!on && m_sqlMode != SqlMode::Off) {
            setSqlMode(SqlMode::Off, /*propagateToRadio=*/false);
            saveClientSquelchIntent();
            modeChanged = true;
        } else if (radioEnablesManual) {
            setSqlMode(SqlMode::Manual, /*propagateToRadio=*/false);
            modeChanged = true;
        }
        if (!modeChanged) {
            applySqlModeVisuals();
        }
        emit squelchStateChanged(on, level);
    };

    // Squelch — derive 3-way mode from the current receive surface's
    // squelch on/off state. Display Auto belongs to this slice; selecting it
    // never imports another slice's Auto intent.
    {
        QSignalBlocker b1(m_sqlBtn), b2(m_sqlSlider);
        // Do NOT overwrite the Flex manual cache from the slice here. Flex
        // restores the persisted manual choice; Kiwi replacement receive
        // reads its own external state through sqlManualLevel().
        m_sqlSlider->setValue(s->receiveSquelchLevel());
        SqlMode mode = s->receiveSquelchOn() ? SqlMode::Manual : SqlMode::Off;
        if (s->externalReceiveReplacementActive()) {
            if (s->externalReceiveAutoSquelchOn()) {
                mode = SqlMode::Auto;
            }
        } else if (usingEngineAutoSquelch()) {
            mode = s->squelchOn() && s->automaticSquelch() ? SqlMode::Auto : mode;
        } else if (m_clientSqlAwaitingReport) {
            // A previous radio/slice's Auto mode is not this radio's intent.
            // Wait for its first SQL report instead of starting on defaults.
            if (s->squelchStateKnown()) {
                mode = s->squelchOn() && m_restoreAutoSql ? SqlMode::Auto : mode;
            } else {
                mode = SqlMode::Off;
            }
        } else if (s->displayAutoSquelch()) {
            mode = SqlMode::Auto;
        }
        setSqlMode(mode, /*propagateToRadio=*/false);
    }
    if (m_clientSqlAwaitingReport && s->squelchStateKnown()) {
        applySquelchState(s->squelchOn(), s->squelchLevel(), false);
    }
    emit sqlModeChanged(static_cast<int>(m_sqlMode));
    emit sqlAutoChanged(m_sqlMode == SqlMode::Auto);
    // Explicit re-sync on every (re)attach: setSqlMode() above is a no-op
    // when the mode it computed already matches m_sqlMode, so a freshly
    // connected slice can arrive with the gate at its class default rather
    // than this applet's actual mode (#4592).
    s->setSquelchEchoIsManual(m_sqlMode == SqlMode::Manual);
    emit squelchStateChanged(s->receiveSquelchOn(), s->receiveSquelchLevel());
    // AF gain → radio's per-slice audio_level
    {
        QSignalBlocker sb(m_afSlider);
        m_afSlider->setValue(static_cast<int>(s->audioGain()));
    }
    connect(s, &SliceModel::audioGainChanged, this, [this](float g) {
        QSignalBlocker sb(m_afSlider);
        m_afSlider->setValue(static_cast<int>(g));
    });

    connect(s, &SliceModel::squelchGateChanged, this, [this] { applySqlGateVisuals(); });
    connect(s, &SliceModel::modeChanged, this, [this] { applySqlGateVisuals(); });
    connect(s, &SliceModel::squelchModeReportSettled, this, [this] {
        if (!m_slice || usingExternalReceiveSquelch() || m_clientSqlAwaitingReport
            || !squelchAvailableInMode(m_slice->mode())) {
            return;
        }
        if (m_slice->receiveSquelchOn() && m_sqlMode == SqlMode::Off) {
            setSqlMode(SqlMode::Manual, /*propagateToRadio=*/false);
        }
    });
    connect(s, &SliceModel::squelchChanged, this, [this, applySquelchState](bool on, int level) {
        if (m_slice && m_slice->externalReceiveReplacementActive()) {
            return;
        }
        applySquelchState(on, level, false);
    });
    connect(s, &SliceModel::externalReceiveSquelchChanged,
            this, [this, applySquelchState](bool on, int level) {
        if (!m_slice || !m_slice->externalReceiveReplacementActive()) {
            return;
        }
        applySquelchState(on, level, true);
    });
    connect(s, &SliceModel::externalReceiveAutoSquelchChanged,
            this, [this](bool on) {
        if (!m_slice || !m_slice->externalReceiveReplacementActive()) {
            return;
        }
        setSqlMode(on ? SqlMode::Auto
                      : (m_slice->receiveSquelchOn() ? SqlMode::Manual
                                                     : SqlMode::Off),
                   /*propagateToRadio=*/false);
    });

    // DSP toggles removed — use VFO DSP tab or spectrum overlay

    connect(s, &SliceModel::ritCommandIssued, this, [this] {
        if (!m_slice || !m_slice->receiveControlsConfirmed()) { return; }
        QSignalBlocker blocker(m_ritOnBtn);
        m_ritOnBtn->setChecked(m_slice->ritOn());
        m_ritLabel->setText(formatHz(m_slice->ritFreq()));
    });
    // RIT
    {
        QSignalBlocker b(m_ritOnBtn);
        m_ritOnBtn->setChecked(s->ritOn());
        m_ritLabel->setText(formatHz(s->ritFreq()));
    }
    connect(s, &SliceModel::ritChanged, this, [this](bool on, int hz) {
        QSignalBlocker b(m_ritOnBtn);
        m_ritOnBtn->setChecked(on);
        m_ritLabel->setText(formatHz(hz));
    });

    // XIT
    {
        QSignalBlocker b(m_xitOnBtn);
        m_xitOnBtn->setChecked(s->xitOn());
        m_xitLabel->setText(formatHz(s->xitFreq()));
    }
    connect(s, &SliceModel::xitChanged, this, [this](bool on, int hz) {
        QSignalBlocker b(m_xitOnBtn);
        m_xitOnBtn->setChecked(on);
        m_xitLabel->setText(formatHz(hz));
    });

    // ── FM duplex/repeater ────────────────────────────────────────────────

    // Tone mode
    {
        QSignalBlocker b(m_toneModeCmb);
        int idx = m_toneModeCmb->findData(s->fmToneMode());
        if (idx >= 0) m_toneModeCmb->setCurrentIndex(idx);
        configureFmToneControls();
    }
    connect(s, &SliceModel::fmToneModeChanged, this, [this](const QString& mode) {
        QSignalBlocker b(m_toneModeCmb);
        int idx = m_toneModeCmb->findData(mode);
        if (idx >= 0) m_toneModeCmb->setCurrentIndex(idx);
        configureFmToneControls();
    });

    // Tone value
    {
        QSignalBlocker b(m_toneValueCmb);
        for (int i = 0; i < m_toneValueCmb->count(); ++i) {
            if (m_toneValueCmb->itemData(i).toString() == s->fmToneValue()) {
                m_toneValueCmb->setCurrentIndex(i);
                break;
            }
        }
    }
    connect(s, &SliceModel::fmToneValueChanged, this, [this](const QString& val) {
        QSignalBlocker b(m_toneValueCmb);
        for (int i = 0; i < m_toneValueCmb->count(); ++i) {
            if (m_toneValueCmb->itemData(i).toString() == val) {
                m_toneValueCmb->setCurrentIndex(i);
                break;
            }
        }
    });
    {
        QSignalBlocker b(m_toneRxValueCmb);
        const int idx = m_toneRxValueCmb->findData(s->fmToneRxValue());
        if (idx >= 0) {
            m_toneRxValueCmb->setCurrentIndex(idx);
        }
    }
    connect(s, &SliceModel::fmToneRxValueChanged, this, [this](const QString& val) {
        QSignalBlocker b(m_toneRxValueCmb);
        const int idx = m_toneRxValueCmb->findData(val);
        if (idx >= 0) {
            m_toneRxValueCmb->setCurrentIndex(idx);
        }
    });
    const auto syncDtcs = [this](int, bool, bool) {
        // Rebuild mode-aware values from the radio echo so changing the visible
        // polarity never overwrites the hidden direction's polarity bit.
        configureFmToneControls();
    };
    syncDtcs(s->fmDtcsCode(), s->fmDtcsTxReverse(), s->fmDtcsRxReverse());
    connect(s, &SliceModel::fmDtcsChanged, this, syncDtcs);

    // Repeater offset frequency
    {
        QSignalBlocker b(m_offsetSpin);
        m_offsetSpin->setValue(s->fmRepeaterOffsetFreq());
    }
    connect(s, &SliceModel::fmRepeaterOffsetFreqChanged, this, [this](double mhz) {
        QSignalBlocker b(m_offsetSpin);
        m_offsetSpin->setValue(mhz);
    });

    // Offset direction
    updateOffsetDirButtons();
    connect(s, &SliceModel::repeaterOffsetDirChanged, this, [this](const QString&) {
        updateOffsetDirButtons();
    });

    // REV — derive from txOffsetFreq sign vs direction
    if (!usesTransmitFrequencyCheck()) {
        QSignalBlocker b(m_revBtn);
        m_revBtn->setChecked(false);  // REV state not persisted by radio
    }

    // Step size — sync from radio's per-slice step and step_list
    syncStepFromSlice(s->stepHz(), s->stepList());
    connect(s, &SliceModel::stepChanged, this, &RxApplet::syncStepFromSlice);
}

void RxApplet::disconnectSlice(SliceModel* s)
{
    s->disconnect(this);
    // Background Auto and unavailable-mode reports cannot become manual
    // choices. Eligible manual reports still update a detached receiver.
    s->setSquelchEchoIsManual(!s->displayAutoSquelch()
        && !s->restoreManualSquelchAfterMode() && squelchAvailableInMode(s->mode()));
}

// ─── Private helpers ──────────────────────────────────────────────────────────

QString RxApplet::formatHz(int hz)
{
    return (hz >= 0 ? "+" : "") + QString::number(hz) + " Hz";
}

QString RxApplet::formatFilterWidth(int lo, int hi, const QString& /*mode*/)
{
    // Bandwidth is the passband span (hi - lo) for every mode. The old
    // per-mode branches returned the hi cut (USB) or |lo| (LSB), so the
    // indicator showed the cut frequency instead of the bandwidth (#3659).
    const int w = hi - lo;
    if (w <= 0) return "?";
    if (w >= 1000) return QString::number(w / 1000.0, 'f', 1) + "K";
    return QString::number(w);
}

void RxApplet::applyFilterPreset(int widthHz)
{
    if (!m_slice) return;

    const ModeFilters::Edges edges = ModeFilters::edgesForWidth(
        m_slice->mode(), widthHz,
        {m_slice->diguOffset(), m_slice->diglOffset(), m_slice->rttyShift(), m_slice->rttyCarrierLowCutHz()});

    if (acceptsFilterEdges(edges.lo, edges.hi)) {
        m_slice->setFilterWidth(edges.lo, edges.hi);
    }
}

bool RxApplet::selectRxAntenna(const QString& token)
{
    if (!m_slice || token.isEmpty() || !rxAntennaChoices().contains(token)) return false;
    const QString profileId = m_kiwiSdrManager
        ? m_kiwiSdrManager->profileIdForVirtualAntennaToken(token)
        : QString();
    if (!profileId.isEmpty()) {
        emit kiwiRxAntennaSelected(m_slice->sliceId(), profileId);
    } else {
        emit flexRxAntennaSelected(m_slice->sliceId());
        if (m_slice->rxAntenna() != token) { m_slice->setRxAntenna(token); }
    }
    return true;
}

bool RxApplet::selectTxAntenna(const QString& token)
{
    if (!m_slice || token.isEmpty() || !txAntennaOptions().contains(token)) return false;
    if (m_slice->txAntenna() != token) { m_slice->setTxAntenna(token); }
    return true;
}

bool RxApplet::applyNearestFilterWidth(int widthHz)
{
    if (!m_slice || widthHz <= 0) return false;
    int width = widthHz;
    if (!m_radioFilterWidths.isEmpty()) {
        width = m_radioFilterWidths.first();
        for (int w : m_radioFilterWidths) {
            if (std::abs(w - widthHz) < std::abs(width - widthHz))
                width = w;
        }
    }
    const ModeFilters::Edges edges = ModeFilters::edgesForWidth(
        m_slice->mode(), width,
        {m_slice->diguOffset(), m_slice->diglOffset(), m_slice->rttyShift(), m_slice->rttyCarrierLowCutHz()});
    if (!acceptsFilterEdges(edges.lo, edges.hi)) return false;
    m_slice->setFilterWidth(edges.lo, edges.hi);
    return true;
}

void RxApplet::stepFilterWidth(int steps)
{
    // ONE list, searched, clamped and applied — see FilterStepMath.h for why
    // that is stated rather than assumed.
    const QVector<int>& stepWidths = effectiveFilterWidths();
    if (!m_slice) return;
    const int currentWidth = m_slice->filterHigh() - m_slice->filterLow();
    const int next = steppedFilterWidthIndex(stepWidths, currentWidth, steps);
    if (next < 0) return;
    applyFilterPreset(stepWidths[next]);
}

ModeFilters::Edges RxApplet::filterPresetEdges(int index) const
{
    if (m_radioFilterWidths.isEmpty() && m_filterCustomLo[index] != INT_MIN) {
        return {m_filterCustomLo[index], m_filterCustomHi[index]};
    }
    return ModeFilters::edgesForWidth(
        m_slice->mode(), effectiveFilterWidths()[index],
        {m_slice->diguOffset(), m_slice->diglOffset(), m_slice->rttyShift(), m_slice->rttyCarrierLowCutHz()});
}

void RxApplet::activateFilterPreset(int index)
{
    const QVector<int>& widths = effectiveFilterWidths();
    if (!m_slice || index < 0 || index >= widths.size()) {
        return;
    }
    if (hasCompleteRxFilterPresets(m_radioFilterControl, widths.size())) {
        if (m_radioModel) {
            m_radioModel->selectRadioFilterPreset(
                m_slice->sliceId(), m_radioFilterControl.presets.at(index).id);
        }
        return;
    }
    const ModeFilters::Edges edges = filterPresetEdges(index);
    if (acceptsFilterEdges(edges.lo, edges.hi)) {
        m_slice->setFilterWidth(edges.lo, edges.hi);
    }
}

void RxApplet::cycleFilterPreset()
{
    const QVector<int>& widths = effectiveFilterWidths();
    if (!m_slice || widths.isEmpty()) {
        return;
    }
    const int count = static_cast<int>(widths.size());
    const int low = m_slice->filterLow();
    const int high = m_slice->filterHigh();
    const auto inForce = [&](int index) {
        if (hasCompleteRxFilterPresets(m_radioFilterControl, count)) {
            return m_radioFilterControl.presets.at(index).id
                == m_radioFilterControl.selectedPresetId;
        }
        const ModeFilters::Edges edges = filterPresetEdges(index);
        return edges.lo == low && edges.hi == high;
    };
    int current = nearestFilterWidthIndex(widths, high - low);
    for (int i = 0; i < count; ++i) {
        if (inForce(i)) {
            current = i;
            break;
        }
    }
    const auto repeatsEarlier = [&](int index) {
        if (hasCompleteRxFilterPresets(m_radioFilterControl, count)) {
            return false;
        }
        const ModeFilters::Edges edges = filterPresetEdges(index);
        for (int i = 0; i < index; ++i) {
            const ModeFilters::Edges earlier = filterPresetEdges(i);
            if (earlier.lo == edges.lo && earlier.hi == edges.hi) {
                return true;
            }
        }
        return false;
    };
    for (int step = 1; step <= count; ++step) {
        const int next = (current + step) % count;
        if (!inForce(next) && !repeatsEarlier(next)) {
            activateFilterPreset(next);
            return;
        }
    }
}

void RxApplet::updateFilterButtons()
{
    if (!m_slice) return;

    // Reload presets from AppSettings in case VfoWidget changed them.
    // RxApplet shows at most 6 (first 6 of the shared preset list).
    static constexpr int kMaxRxFilters = 6;
    const QString key = QStringLiteral("FilterPresets_%1").arg(m_slice->mode());
    const QString saved = AppSettings::instance().value(key, "").toString();
    if (m_radioFilterWidths.isEmpty() && !saved.isEmpty()
        && ModeFilters::fmFilterAdjustable(m_slice->mode(),
               m_receiveFilterControl ? &*m_receiveFilterControl : nullptr, false)) {
        QVector<int> loadedWidths;
        QVector<int> loadedLo;
        QVector<int> loadedHi;
        for (const auto& s : saved.split(',', Qt::SkipEmptyParts)) {
            if (s.contains(':')) {
                const auto parts = s.split(':');
                if (parts.size() != 2) continue;
                bool okLo, okHi;
                int lo = parts[0].toInt(&okLo);
                int hi = parts[1].toInt(&okHi);
                if (!okLo || !okHi || hi <= lo || !acceptsFilterEdges(lo, hi)) {
                    continue;
                }
                loadedWidths.append(hi - lo);
                loadedLo.append(lo);
                loadedHi.append(hi);
            } else {
                bool ok;
                int w = s.toInt(&ok);
                if (!ok || w <= 0) continue;
                const ModeFilters::Edges edges = ModeFilters::edgesForWidth(
                    m_slice->mode(), w,
                    {m_slice->diguOffset(), m_slice->diglOffset(), m_slice->rttyShift(), m_slice->rttyCarrierLowCutHz()});
                if (!acceptsFilterEdges(edges.lo, edges.hi)) {
                    continue;
                }
                loadedWidths.append(w);
                loadedLo.append(INT_MIN);
                loadedHi.append(INT_MIN);
            }
            if (loadedWidths.size() >= kMaxRxFilters) break;
        }
        if (!loadedWidths.isEmpty() && (loadedWidths != m_filterWidths
                || loadedLo != m_filterCustomLo
                || loadedHi != m_filterCustomHi)) {
            m_filterWidths = loadedWidths;
            m_filterCustomLo = loadedLo;
            m_filterCustomHi = loadedHi;
            rebuildFilterButtons();
        }
    }

    if (hasCompleteRxFilterPresets(m_radioFilterControl, m_filterBtns.size())) {
        for (int i = 0; i < m_filterBtns.size(); ++i) {
            QSignalBlocker blocker(m_filterBtns[i]);
            m_filterBtns[i]->setChecked(
                m_radioFilterControl.presets.at(i).id
                == m_radioFilterControl.selectedPresetId);
        }
        return;
    }

    const int width = m_slice->filterHigh() - m_slice->filterLow();

    // Find the single closest matching filter preset
    int bestIdx = -1;
    int bestDist = INT_MAX;
    if (width >= 0) {
        // Through the EFFECTIVE list, like the buttons themselves — reading the
        // operator's list here while the buttons were built from the radio's
        // would highlight a button by an index into a different array.
        const QVector<int>& widths = effectiveFilterWidths();
        for (int i = 0; i < widths.size(); ++i) {
            int dist = std::abs(width - widths[i]);
            if (dist < bestDist) { bestDist = dist; bestIdx = i; }
        }
        // Only highlight if reasonably close (within 10% of the preset width)
        if (bestIdx >= 0 && bestDist > widths[bestIdx] / 10)
            bestIdx = -1;
    }

    for (int i = 0; i < m_filterBtns.size(); ++i) {
        QSignalBlocker sb(m_filterBtns[i]);
        m_filterBtns[i]->setChecked(i == bestIdx);
    }
}

QString RxApplet::formatStepLabel(int hz)
{
    if (hz >= 1000000) return QString("%1M").arg(hz / 1000000.0, 0, 'f',
                                                  (hz % 1000000) ? 1 : 0);
    if (hz >= 1000)    return QString("%1K").arg(hz / 1000.0, 0, 'f',
                                                  (hz % 1000) ? 1 : 0);
    return QString::number(hz);
}

bool RxApplet::squelchAvailableInMode(const QString& mode) const
{
    const RadioCapabilities caps = m_radioModel ? m_radioModel->backendCapabilities()
                                               : RadioCapabilities{};
    return ModeFilters::squelchAvailableInMode(mode,
        m_radioModel && m_radioModel->isConnected()
                ? (caps.squelchLevelScale ? &*caps.squelchLevelScale : nullptr)
                : (m_exclusiveSquelch ? &*m_exclusiveSquelch : nullptr),
        m_radioModel && m_radioModel->isConnected()
            && m_radioModel->backendCapabilities().hasModeIndependentSquelch,
        usingExternalReceiveSquelch());
}

void RxApplet::updateModeSettings(const QString& mode)
{
    const bool isFM = (mode == "FM" || mode == "NFM" || mode == "FMN" || mode == "DFM");

    // Load custom filter presets from AppSettings, fall back to defaults.
    // RxApplet shows at most 6 (first 6 of VfoWidget's 8).
    // Storage format mirrors VfoWidget — "width" or "lo:hi" entries (#2259).
    static constexpr int kMaxRxFilters = 6;
    QString key = QStringLiteral("FilterPresets_%1").arg(mode);
    QString saved = AppSettings::instance().value(key, "").toString();
    m_filterWidths.clear();
    m_filterCustomLo.clear();
    m_filterCustomHi.clear();
    if (m_radioFilterWidths.isEmpty() && !saved.isEmpty()
        && ModeFilters::fmFilterAdjustable(m_slice->mode(),
               m_receiveFilterControl ? &*m_receiveFilterControl : nullptr, false)) {
        for (const auto& s : saved.split(',', Qt::SkipEmptyParts)) {
            if (s.contains(':')) {
                const auto parts = s.split(':');
                if (parts.size() != 2) continue;
                bool okLo, okHi;
                int lo = parts[0].toInt(&okLo);
                int hi = parts[1].toInt(&okHi);
                if (!okLo || !okHi || hi <= lo || !acceptsFilterEdges(lo, hi)) {
                    continue;
                }
                m_filterWidths.append(hi - lo);
                m_filterCustomLo.append(lo);
                m_filterCustomHi.append(hi);
            } else {
                bool ok;
                int w = s.toInt(&ok);
                if (!ok || w <= 0) continue;
                const ModeFilters::Edges edges = ModeFilters::edgesForWidth(
                    m_slice->mode(), w,
                    {m_slice->diguOffset(), m_slice->diglOffset(), m_slice->rttyShift(), m_slice->rttyCarrierLowCutHz()});
                if (!acceptsFilterEdges(edges.lo, edges.hi)) {
                    continue;
                }
                m_filterWidths.append(w);
                m_filterCustomLo.append(INT_MIN);
                m_filterCustomHi.append(INT_MIN);
            }
            if (m_filterWidths.size() >= kMaxRxFilters) break;
        }
    }
    if (m_filterWidths.isEmpty()) {
        m_filterWidths = defaultFilterWidths(mode);
        m_filterCustomLo.fill(INT_MIN, m_filterWidths.size());
        m_filterCustomHi.fill(INT_MIN, m_filterWidths.size());
    }
    rebuildFilterButtons();
    // An adjustable FM passband without presets keeps the row hidden, as
    // before; a refused one shows the "Filter unavailable" placeholder.
    m_filterContainer->setVisible(!effectiveFilterWidths().isEmpty()
        || !ModeFilters::fmFilterAdjustable(mode,
               m_receiveFilterControl ? &*m_receiveFilterControl : nullptr,
               !m_radioFilterWidths.isEmpty()));
    if (m_filterAvailability) {
        m_filterAvailability->refreshEngaged();
    }

    // Show/hide FM vs SSB/CW controls
    m_fmContainer->setVisible(isFM);
    // configureFmToneControls() explicitly hides individual children while a
    // non-FM mode is active. Re-evaluate those child visibilities when the
    // containing FM panel becomes eligible again (PR #5203 review).
    configureFmToneControls();
    m_agcContainer->setVisible(!isFM);
    m_ritContainer->setVisible(!isFM);
    m_xitContainer->setVisible(!isFM);

    // QSK visibility — only meaningful in CW mode
    m_qskBtn->setVisible(isCwMode(mode));

    // Disable squelch in digital, RTTY, and CW modes
    // Digital/RTTY: audio feeds external decoders via DAX, SQL not meaningful
    //   and gates weak FSK signals (#2504)
    // CW: radio locks squelch on at fixed level, rejects changes
    const bool sqlDisabled = !squelchAvailableInMode(mode);
    m_sqlBtn->setEnabled(!sqlDisabled);
    // Slider enabled when the mode allows squelch AND we're not in SqlMode::Off.
    // Manual mode = threshold input; Auto mode = dB margin input.
    m_sqlSlider->setEnabled(!sqlDisabled && m_sqlMode != SqlMode::Off);
    if (m_filterAvailability) { m_filterAvailability->refreshEngaged(); }
    applySqlModeVisuals();
    if (sqlDisabled && m_slice) {
        // Keep the operator's threshold separate from the algorithm's last
        // value. Manual recovery after a data-mode override depends on the
        // receiver's mode memory (#2504, #7874).
        if (m_slice->displayAutoSquelch() || m_sqlMode == SqlMode::Auto) {
            m_slice->setRestoreManualSquelchAfterMode(true);
        }
        // RAD2 counts as a decoder mode here, though it transmits the microphone.
        if ((m_slice->receiveSquelchOn() || m_sqlMode == SqlMode::Auto)
            && (isDecoderDataMode(mode) || isDataMode(mode))) {
            m_slice->suspendSquelchForDataMode();
        }
        setSqlMode(SqlMode::Off, /*propagateToRadio=*/false);
    } else if (!sqlDisabled && m_slice && !usingExternalReceiveSquelch()
               && !m_clientSqlAwaitingReport) {
        if (m_slice->restoreManualSquelchAfterMode()) {
            m_slice->restoreManualSquelchAfterModeChange();
        }
        if (!m_slice->squelchAwaitingModeReport() && m_slice->receiveSquelchOn()
            && m_sqlMode == SqlMode::Off) {
            setSqlMode(SqlMode::Manual, /*propagateToRadio=*/false);
        }
    }

    // Step sizes are radio-authoritative — driven by SliceModel::stepChanged
    // signal connected in connectSlice(). No client-side step update here.

    // Refresh filter highlight for current slice filter
    if (m_slice) updateFilterButtons();
}

bool RxApplet::acceptsFilterEdges(int low, int high) const
{
    if (!m_slice) {
        return false;
    }
    return ModeFilters::acceptsFilterEdges(m_slice->mode(),
        m_receiveFilterControl ? &*m_receiveFilterControl : nullptr,
        !m_radioFilterWidths.isEmpty(), {low, high});
}

QVector<int> RxApplet::defaultFilterWidths(const QString& mode) const
{
    if (ModeFilters::isFmMode(mode)) {
        const QVector<int> widths = ModeFilters::widthsForMode(mode,
            m_receiveFilterControl ? &*m_receiveFilterControl : nullptr);
        return widths.mid(0, 6);
    }
    return ModeFilters::raiseRttyFloor(mode, modeSettingsFor(mode).filterWidths,
        m_receiveFilterControl ? &*m_receiveFilterControl : nullptr,
        m_slice ? m_slice->rttyShift() : 0);
}

void RxApplet::refreshRttyFilterFloor()
{
    if (!m_slice || m_slice->mode() != "RTTY" || !m_radioFilterWidths.isEmpty()
        || !AppSettings::instance().value("FilterPresets_RTTY", "").toString().isEmpty()) {
        return;
    }
    const QVector<int> widths = defaultFilterWidths(m_slice->mode());
    if (widths == m_filterWidths) {
        return;
    }
    m_filterWidths = widths;
    m_filterCustomLo.fill(INT_MIN, widths.size());
    m_filterCustomHi.fill(INT_MIN, widths.size());
    rebuildFilterButtons();
    updateFilterButtons();
}

void RxApplet::setRadioFilterWidths(const QList<int>& widthsHz)
{
    QVector<int> wanted(widthsHz.begin(), widthsHz.end());
    if (wanted == m_radioFilterWidths)
        return;   // rides capabilitiesChanged, which repeats on every edge
    m_radioFilterWidths = wanted;
    if (m_slice) {
        updateModeSettings(m_slice->mode());
    } else {
        rebuildFilterButtons();
    }
}

void RxApplet::setRadioFilterControl(const RxFilterControl& control)
{
    if (control == m_radioFilterControl) {
        return;
    }
    m_radioFilterControl = control;
    if (!control.presets.isEmpty()) {
        QVector<int> widths;
        widths.reserve(control.presets.size());
        for (const RxFilterPreset& preset : control.presets) {
            widths.append(preset.widthHz);
        }
        m_radioFilterWidths = widths;
    }
    if (m_filterPassband) {
        m_filterPassband->setWidthRange(control.minimumWidthHz,
                                        control.maximumWidthHz,
                                        control.widthStepHz);
    }
    if (m_slice) {
        updateModeSettings(m_slice->mode());
    } else {
        rebuildFilterButtons();
    }
}

void RxApplet::rebuildFilterButtons()
{
    // Remove old buttons
    for (auto* btn : m_filterBtns) delete btn;
    m_filterBtns.clear();
    delete m_filterUnavailable;
    m_filterUnavailable = nullptr;
    if (m_filterAvailability) {
        m_filterAvailability->refreshEngaged();
    }
    if (m_slice && effectiveFilterWidths().isEmpty()
        && !ModeFilters::fmFilterAdjustable(m_slice->mode(),
               m_receiveFilterControl ? &*m_receiveFilterControl : nullptr,
               !m_radioFilterWidths.isEmpty())) {
        m_filterUnavailable = mkToggle(tr("Filter unavailable"));
        m_filterUnavailable->setAccessibleName(tr("Receive filter"));
        m_filterGrid->addWidget(m_filterUnavailable, 0, 0, 1, 3);
        if (m_filterAvailability) {
            m_filterAvailability->registerWidget(m_filterUnavailable,
                tr("This receiver does not support adjustable filters in this mode"),
                [](bool, const RadioCapabilities&) { return false; });
        }
    }

    // Create new buttons matching current mode's filter widths
    const QVector<int>& widths = effectiveFilterWidths();
    // Custom edges belong to the OPERATOR'S presets. A radio-declared set is
    // fixed hardware — there is no edge to customise — so the parallel arrays
    // are only consulted when that list is the one in force, which is also what
    // keeps them from being indexed out of range by a shorter radio list.
    const bool customisable = m_radioFilterWidths.isEmpty();
    for (int i = 0; i < widths.size(); ++i) {
        const int w = widths[i];
        const bool stablePresets =
            hasCompleteRxFilterPresets(m_radioFilterControl, widths.size());
        const RxFilterPreset preset = stablePresets
            ? m_radioFilterControl.presets.at(i) : RxFilterPreset{};
        auto* btn = mkToggle(stablePresets ? preset.label : formatStepLabel(w));
        if (stablePresets) {
            btn->setToolTip(QStringLiteral("%1: %2 receive bandwidth")
                                .arg(preset.label, formatStepLabel(preset.widthHz)));
            btn->setAccessibleName(QStringLiteral("Receive filter %1")
                                       .arg(preset.label));
        }
        // Three preset columns must leave room for the 60 px AGC slider
        // and Auto button within the dock's 248 px viewport.
        ThemeManager::instance().applyStyleSheet(btn, kButtonBase() + kBlueActive()
            + QStringLiteral("QPushButton { padding: 1px; }"));
        connect(btn, &QPushButton::clicked, this,
                [this, i](bool) { activateFilterPreset(i); });

        // Customise menu only for the operator's presets: with a
        // radio-declared set, `i` indexes the radio list while
        // m_filterCustomLo/Hi and m_filterWidths (1-6 saved entries) are
        // operator arrays, so it would read/write out of range.
        if (customisable) {
            btn->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(btn, &QPushButton::customContextMenuRequested, this, [this, i, btn](const QPoint& pos) {
                ScopedChildWidget<QMenu> menuOwner(this);
                QMenu& menu = *menuOwner.get();
                menu.addAction("Set Custom Edges...", btn, [this, i,
                                                               button = QPointer<QPushButton>(btn)] {
                    if (!m_slice) return;
                    const QPointer<RxApplet> self(this);
                    const QPointer<SliceModel> slice(m_slice);
                    ScopedChildWidget<QDialog> dialogOwner(this);
                    QDialog& dlg = *dialogOwner.get();
                    dlg.setWindowTitle("Set Custom Filter Edges");
                    auto* form = new QFormLayout(&dlg);
                    auto* loSpin = new QSpinBox(&dlg);
                    auto* hiSpin = new QSpinBox(&dlg);
                    loSpin->setRange(-20000, 20000);
                    hiSpin->setRange(-20000, 20000);
                    loSpin->setSingleStep(50);
                    hiSpin->setSingleStep(50);
                    loSpin->setSuffix(" Hz");
                    hiSpin->setSuffix(" Hz");
                    int curLo = m_filterCustomLo[i] != INT_MIN
                                    ? m_filterCustomLo[i] : m_slice->filterLow();
                    int curHi = m_filterCustomHi[i] != INT_MIN
                                    ? m_filterCustomHi[i] : m_slice->filterHigh();
                    loSpin->setValue(curLo);
                    hiSpin->setValue(curHi);
                    form->addRow("Low edge:", loSpin);
                    form->addRow("High edge:", hiSpin);
                    auto* btns = new QDialogButtonBox(
                        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
                    QObject::connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
                    QObject::connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
                    form->addRow(btns);
                    const int result = dlg.exec();
                    if (!self || !dialogOwner || !button || !slice
                        || self->m_slice != slice.data()
                        || result != QDialog::Accepted) {
                        return;
                    }
                    int lo = loSpin->value();
                    int hi = hiSpin->value();
                    if (hi <= lo || !acceptsFilterEdges(lo, hi)) {
                        return;
                    }
                    m_filterCustomLo[i] = lo;
                    m_filterCustomHi[i] = hi;
                    m_filterWidths[i] = hi - lo;
                    saveFilterPresets();
                    rebuildFilterButtons();
                    slice->setFilterWidth(lo, hi);
                });
                menu.addAction("Reset to Default", btn, [this, i] {
                    if (!m_slice) return;
                    const QVector<int> factory = defaultFilterWidths(m_slice->mode());
                    const int folded = m_slice->mode() == "RTTY"
                        ? std::max<int>(0, m_filterWidths.size() - factory.size()) : 0;
                    const int factoryIndex = std::max(0, i - folded);
                    if (factoryIndex >= factory.size()) return;
                    m_filterWidths[i] = factory[factoryIndex];
                    m_filterCustomLo[i] = INT_MIN;
                    m_filterCustomHi[i] = INT_MIN;
                    saveFilterPresets();
                    rebuildFilterButtons();
                    applyFilterPreset(m_filterWidths[i]);
                });
                menu.exec(btn->mapToGlobal(pos));
            });
        }   // if (customisable)

        // OUTSIDE the guard: the button itself is always created and shown.
        m_filterBtns.append(btn);
        m_filterGrid->addWidget(btn, i / 3, i % 3);
    }
}

void RxApplet::saveFilterPresets()
{
    if (!m_slice) return;
    const QString key = QStringLiteral("FilterPresets_%1").arg(m_slice->mode());
    auto& s = AppSettings::instance();

    // Read existing entries verbatim so VfoWidget's 7th/8th slots survive
    // (they may include "lo:hi" custom-edge entries we don't want to lose).
    QStringList full;
    QString existing = s.value(key, "").toString();
    if (!existing.isEmpty())
        full = existing.split(',', Qt::SkipEmptyParts);

    // Encode our slots (up to 6) — emit "lo:hi" when custom edges set,
    // bare width otherwise. (#2259)
    auto encode = [this](int i) {
        if (m_filterCustomLo[i] != INT_MIN)
            return QString("%1:%2").arg(m_filterCustomLo[i]).arg(m_filterCustomHi[i]);
        return QString::number(m_filterWidths[i]);
    };

    for (int i = 0; i < m_filterWidths.size(); ++i) {
        if (i < full.size())
            full[i] = encode(i);
        else
            full.append(encode(i));
    }

    s.setValue(key, full.join(','));
    s.save();
}

void RxApplet::rebuildStepSizes()
{
    // Step buttons are already connected; just clamp index
    if (m_stepIdx >= m_stepSizes.size())
        m_stepIdx = m_stepSizes.size() - 1;
    if (m_stepIdx < 0) m_stepIdx = 0;
}

void RxApplet::cycleStepUp()
{
    if (m_stepSizes.isEmpty()) return;
    m_stepIdx = (m_stepIdx + 1) % m_stepSizes.size();
    m_stepLabel->setText(formatStepLabel(m_stepSizes[m_stepIdx]));
    emit stepSizeChanged(m_stepSizes[m_stepIdx]);
    emit stepSizeChangedByUser(m_stepSizes[m_stepIdx]);
}

void RxApplet::cycleStepDown()
{
    if (m_stepIdx > 0) {
        m_stepIdx--;
        m_stepLabel->setText(formatStepLabel(m_stepSizes[m_stepIdx]));
        emit stepSizeChanged(m_stepSizes[m_stepIdx]);
        emit stepSizeChangedByUser(m_stepSizes[m_stepIdx]);
    }
}

void RxApplet::setInitialStepSize(int hz)
{
    if (m_stepSizes.isEmpty()) return;
    int bestIdx = 0;
    int bestDist = std::abs(m_stepSizes[0] - hz);
    for (int i = 1; i < m_stepSizes.size(); ++i) {
        int dist = std::abs(m_stepSizes[i] - hz);
        if (dist < bestDist) { bestDist = dist; bestIdx = i; }
    }
    m_stepIdx = bestIdx;
    m_stepLabel->setText(formatStepLabel(m_stepSizes[m_stepIdx]));
}

void RxApplet::syncStepFromSlice(int stepHz, const QVector<int>& stepList)
{
    // Update step list if the radio sent one (mode-specific)
    if (!stepList.isEmpty() && stepList != m_stepSizes) {
        m_stepSizes = stepList;
    }
    // Find closest matching step index
    if (m_stepSizes.isEmpty()) return;
    int bestIdx = 0;
    int bestDist = std::abs(m_stepSizes[0] - stepHz);
    for (int i = 1; i < m_stepSizes.size(); ++i) {
        int dist = std::abs(m_stepSizes[i] - stepHz);
        if (dist < bestDist) { bestDist = dist; bestIdx = i; }
    }
    m_stepIdx = bestIdx;
    m_stepLabel->setText(formatStepLabel(m_stepSizes[m_stepIdx]));

    // Notify SpectrumWidget so scroll-to-tune uses the radio's step size
    emit stepSizeChanged(m_stepSizes[m_stepIdx]);
}

void RxApplet::updateAgcCombo()
{
    const QString cur = m_slice ? m_slice->receiveAgcMode() : "";
    QSignalBlocker sb(m_agcCombo);
    for (int i = 0; i < m_agcCombo->count(); ++i) {
        if (m_agcCombo->itemData(i).toString() == cur) {
            m_agcCombo->setCurrentIndex(i);
            break;
        }
    }
}

int RxApplet::agcThresholdMinimum() const
{
    return m_slice && m_slice->externalReceiveReplacementActive()
        ? KiwiSdrProtocol::kAgcThresholdMinDb
        : 0;
}

int RxApplet::agcThresholdMaximum() const
{
    return m_slice && m_slice->externalReceiveReplacementActive()
        ? KiwiSdrProtocol::kAgcThresholdMaxDb
        : 100;
}

void RxApplet::syncAgcSliderFromSlice()
{
    if (!m_slice || !m_agcTSlider) {
        return;
    }

    const bool connected = m_radioModel && m_radioModel->isConnected();
    const RadioCapabilities backendCaps = connected
        ? m_radioModel->backendCapabilities() : RadioCapabilities{};
    const bool modeAvailable = !connected || m_slice->externalReceiveReplacementActive()
        || !backendCaps.receiveDspControl
        || backendCaps.receiveDspControl->supports(ReceiveDspControl::Feature::Agc, m_slice->mode());
    const bool available = modeAvailable && (!connected || m_slice->externalReceiveReplacementActive()
        || backendCaps.hasAgcThreshold);
    m_agcTSlider->setEnabled(available);
    const RadioCapabilities caps = connected && !m_slice->externalReceiveReplacementActive()
        ? m_radioModel->backendCapabilities() : RadioCapabilities{};
    setAgcModeAvailability(m_agcCombo, caps.agcModes);
    m_agcCombo->setEnabled(modeAvailable);
    m_agcCombo->setAccessibleDescription(modeAvailable ? tr("Automatic gain control speed")
        : tr("AGC is unavailable in this receive mode"));
    m_agcTSlider->setAccessibleDescription(available ? tr("Receive AGC gain control")
        : tr("AGC threshold and off level are unavailable in this receive mode"));
    const bool agcOff = m_slice->receiveAgcMode() == QStringLiteral("off");
    const int minimum = agcOff ? 0 : agcThresholdMinimum();
    const int maximum = agcOff ? 100 : agcThresholdMaximum();
    const int value = std::clamp(
        agcOff ? m_slice->receiveAgcOffLevel()
               : m_slice->receiveAgcThreshold(),
        minimum, maximum);

    QSignalBlocker b(m_agcTSlider);
    m_agcTSlider->setRange(minimum, maximum);
    m_agcTSlider->setValue(value);
    m_agcTSlider->setToolTip(!available
        ? tr("AGC threshold and off level are unavailable on this radio")
        : agcOff ? QStringLiteral("AGC Off Level: %1").arg(agcKnobText(value, caps.agcGainScale))
        : QStringLiteral("AGC Threshold: %1").arg(agcKnobText(value, caps.agcGainScale)));
}

void RxApplet::syncAutoAgcThreshold()
{
    const QSignalBlocker blocker(m_autoAgcTButton);
    m_autoAgcTButton->setChecked(m_slice && m_slice->agcThresholdMode()
        == AgcThresholdMode::Automatic);
    if (m_filterAvailability) {
        m_filterAvailability->refreshEngaged();
    }
    const QString reason = m_radioModel
        ? m_radioModel->autoAgcThresholdUnavailableReason(m_slice)
        : tr("Connect a radio to use Auto AGC-T");
    if (!reason.isEmpty()) {
        m_autoAgcTButton->setEnabled(false);
        m_autoAgcTButton->setToolTip(reason);
        m_autoAgcTButton->setAccessibleDescription(reason);
    } else {
        const QString description = m_slice->automaticAgcThresholdActiveOrPending()
            && m_slice->agcThresholdMode() != AgcThresholdMode::Automatic
            ? tr("Waiting for radio Auto AGC-T confirmation. Click again to request manual mode.")
            : tr("Auto AGC-T: automatically adjusts the threshold as band noise changes. "
                 "AGC speed stays independent. Move the slider to return to manual control.");
        m_autoAgcTButton->setToolTip(description);
        m_autoAgcTButton->setAccessibleDescription(description);
    }
}

void RxApplet::updateOffsetDirButtons()
{
    const QString dir = m_slice ? m_slice->repeaterOffsetDir() : "simplex";
    QSignalBlocker b1(m_offsetDown), b2(m_simplexBtn), b3(m_offsetUp);
    m_offsetDown->setChecked(dir == "down");
    m_simplexBtn->setChecked(dir == "simplex");
    m_offsetUp->setChecked(dir == "up");
}

void RxApplet::applyOffsetDir(const QString& dir)
{
    if (!m_slice || !m_offsetSpin->isEnabled()) return;
    m_slice->setRepeaterOffsetDir(dir);

    // Compute and apply tx_offset_freq
    m_slice->setTxOffsetFreq(SliceModel::txOffsetForDirection(
        dir, m_slice->fmRepeaterOffsetFreq()));

    // Clear REV when direction changes
    if (!usesTransmitFrequencyCheck()) {
        QSignalBlocker b(m_revBtn);
        m_revBtn->setChecked(false);
    }

    updateOffsetDirButtons();
}

bool RxApplet::eventFilter(QObject* obj, QEvent* ev)
{
    if (obj == m_revBtn
        && (ev->type() == QEvent::Hide
            || ev->type() == QEvent::HideToParent
            || ev->type() == QEvent::UngrabMouse
            || ev->type() == QEvent::WindowDeactivate)) {
        releaseTransmitFrequencyCheck();
    }
    // Mute button double-click → mute/unmute all owned slices.  The single-
    // click action is deferred via m_muteClickTimer (see m_muteBtn setup);
    // a real double-click cancels that timer and emits muteAllToggled.
    if (obj == m_muteBtn && ev->type() == QEvent::MouseButtonDblClick) {
        if (m_muteClickTimer) m_muteClickTimer->stop();
        emit muteAllToggled();
        return true;
    }

    if (obj == m_freqEdit
        && (ev->type() == QEvent::ShortcutOverride
            || ev->type() == QEvent::KeyPress)) {
        auto* ke = static_cast<QKeyEvent*>(ev);
        if ((ke->key() == Qt::Key_Escape || ke->key() == Qt::Key_Cancel)
            && m_freqStack->currentIndex() == 1) {
            if (m_slice)
                m_freqEdit->setText(QString::number(m_slice->frequency(), 'f', 6));
            m_freqStack->setCurrentIndex(0);
            m_freqEdit->clearFocus();
            ev->accept();
            return true;
        }
    }

    // Double-click frequency label → inline edit
    if (obj == m_freqLabel && ev->type() == QEvent::MouseButtonDblClick) {
        if (m_slice && m_slice->isLocked()) {
            m_slice->notifyTuneBlockedByLock();
            return true;
        }

        if (m_slice) {
            m_freqEdit->setText(QString::number(m_slice->frequency(), 'f', 6));
            m_freqEdit->selectAll();
        }
        m_freqStack->setCurrentIndex(1);
        m_freqEdit->setFocus();
        return true;
    }

    if (obj == m_freqLabel && ev->type() == QEvent::Wheel) {
        auto* we = static_cast<QWheelEvent*>(ev);
        if (m_slice && m_slice->isLocked()) {
            m_slice->notifyTuneBlockedByLock();
            we->accept();
            return true;
        }

        // Clamp to ±1: KDE/Cinnamon send 960 per notch (#504)
        const int raw = we->angleDelta().y() / 120;
        const int steps = qBound(-1, raw, 1);
        if (steps == 0 || !m_slice) { we->ignore(); return true; }

        // Determine which character the cursor is over.
        // Format is "N.NNN.NNN" where the MHz part varies in width (1-3 digits).
        // We count digits right-to-left from the end so place values are stable
        // regardless of how many MHz digits are shown.
        const QString text = m_freqLabel->text();
        const QFontMetrics fm(m_freqLabel->font());
        const int textWidth = fm.horizontalAdvance(text);
        const int rightPad = 1; // matches stylesheet padding
        const int textX0 = m_freqLabel->width() - textWidth - rightPad;
        const int mx = static_cast<int>(we->position().x()) - textX0;

        double place = 0.0;
        if (mx >= 0 && mx < textWidth) {
            // Find which character index the cursor is over
            int cumX = 0;
            int hitIdx = -1;
            for (int i = 0; i < text.size(); ++i) {
                int cw = fm.horizontalAdvance(text[i]);
                if (mx < cumX + cw) { hitIdx = i; break; }
                cumX += cw;
            }
            if (hitIdx >= 0 && text[hitIdx] != '.') {
                // Count digit position from the right end (0 = ones Hz)
                int digitsFromRight = 0;
                for (int i = text.size() - 1; i > hitIdx; --i)
                    if (text[i] != '.') ++digitsFromRight;
                // digitsFromRight: 0=1Hz, 1=10Hz, 2=100Hz, 3=1kHz, ... 8=100MHz
                place = std::pow(10.0, digitsFromRight) / 1.0e6; // in MHz
            }
        }

        // Fall back to step size if cursor is on a dot or outside digits
        if (place == 0.0)
            place = m_stepSizes[m_stepIdx] / 1.0e6;

        m_slice->setFrequency(m_slice->frequency() + place * steps);
        we->accept();
        return true;
    }
    return QWidget::eventFilter(obj, ev);
}

void RxApplet::updateFreqLabel()
{
    if (!m_slice)
        return;

    if (m_slice->isLockedFeedbackActive()) {
        m_accessibleFrequencyTimer.stop();
        m_freqLabel->setText(QStringLiteral("LOCKED"));
        if (QAccessible::isActive()
            && m_lastAccessibleFrequencyText != QStringLiteral("LOCKED")) {
            m_lastAccessibleFrequencyText = QStringLiteral("LOCKED");
            QAccessibleValueChangeEvent event(m_freqLabel,
                                              QStringLiteral("LOCKED"));
            QAccessible::updateAccessibility(&event);
        }
        return;
    }

    // An open entry box follows the slice until the operator starts editing,
    // so Enter on an untouched box cannot tune back to the old frequency.
    if (m_freqStack->currentIndex() == 1 && !m_freqEdit->isModified()
        && m_freqEdit->selectedText() == m_freqEdit->text()) {
        m_freqEdit->setText(QString::number(m_slice->frequency(), 'f', 6));
        m_freqEdit->selectAll();
    }

    long long hz = static_cast<long long>(std::round(m_slice->frequency() * 1e6));
    int mhzPart  = static_cast<int>(hz / 1000000);
    int khzPart  = static_cast<int>((hz / 1000) % 1000);
    int hzPart   = static_cast<int>(hz % 1000);
    const QString freqText = QString("%1.%2.%3")
        .arg(mhzPart)
        .arg(khzPart, 3, 10, QChar('0'))
        .arg(hzPart, 3, 10, QChar('0'));
    m_freqLabel->setText(freqText);
    scheduleFrequencyAnnouncement(freqText);
}

void RxApplet::scheduleFrequencyAnnouncement(const QString& text)
{
    if (!QAccessible::isActive()) {
        return;
    }
    m_pendingAccessibleFrequencyText = text;
    m_accessibleFrequencyTimer.start(300);
}

void RxApplet::refreshAllMutedDim()
{
    // The slice tabs are identity and selection controls. Older RX Controls
    // code greyed the entire row when all owned slices were muted, but that
    // masked the active slice and made the buttons read as disabled. Keep the
    // slice colours stable; mute state is shown by the speaker button.
    setSliceButtonsDimmed(false);
}

void RxApplet::setSliceButtonsDimmed(bool dim)
{
    Q_UNUSED(dim);
    for (QToolButton* btn : m_sliceBtns) {
        if (!btn) {
            continue;
        }
        btn->setProperty("sliceButtonsDimmed", false);
        const QVariant normal = btn->property("normalStyleSheet");
        if (normal.isValid()) {
            ThemeManager::instance().applyStyleSheet(btn, normal.toString());
        }
    }
    if (m_sliceBadge) {
        const QVariant cached = m_sliceBadge->property("originalStyleSheet");
        if (cached.isNull()) {
            // The idle sheet is kept unresolved, so it follows a theme change.
            const QString sheet = m_sliceBadge->styleSheet();
            const bool idle = sheet == ThemeManager::instance().resolveFor(m_sliceBadge, kIdleSliceBadge);
            m_sliceBadge->setProperty("originalStyleSheet", idle ? kIdleSliceBadge : sheet);
        }
        ThemeManager::instance().applyStyleSheet(m_sliceBadge,
            m_sliceBadge->property("originalStyleSheet").toString());
    }
}

} // namespace AetherSDR
#include "moc_GuardedSlider.cpp"
