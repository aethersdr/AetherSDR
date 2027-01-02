#include "PhoneCwApplet.h"
#include "GuardedSlider.h"
#include "CenterMarkSlider.h"
#include "VoiceModeGate.h"   // isCwMode() — one CW-mode list, not thirteen
#include "ComboStyle.h"
#include "HGauge.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"
#include "Theme.h"
#include "core/AppSettings.h"
#include "ShortcutActionMarker.h"

#include <algorithm>
#include <cmath>
#include <QPushButton>
#include <QAccessible>
#include <QStyle>
#include <QLabel>
#include <QLineEdit>
#include <QIntValidator>
#include <QSlider>
#include <QComboBox>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QSignalBlocker>
#include <QTimer>
#include <QFocusEvent>
#include <QDir>
#include <QStandardPaths>
#include "core/ThemeManager.h"

namespace AetherSDR {

// The ALC Gain gauge's face, named because two places need the SAME numbers
// and one of them is "no reading" (resetAlcGain()). The HL2 ALC only reduces
// (Hl2TxAlc caps its target at unity), so readings stay at or below 0 dB and
// the face above 0 is never reached; Hl2Backend declares TX:ALCGAIN -20..0.
// -20 is a presentation floor: a deeper reduction clamps to it.
static constexpr float kAlcGainGaugeMinDb = -20.0f;
static constexpr float kAlcGainGaugeMaxDb = 40.0f;

// ── Style constants ──────────────────────────────────────────────────────────

static const QString kBlueActive =
    "QPushButton:checked { background-color: {{color.tile.on|#0070c0}}; color: {{color.tile.onInk|#ffffff}}; "
    "border: 1px solid {{color.tile.onEdge|#0090e0}}; }"
    // "Checked but holding nothing" is a real state for the Hold Delay toggle
    // (the preference persists across a disconnect, the held delay does not —
    // #5288), so it must not look identical to "checked and protecting".
    // Alpha-dims the accent above rather than naming a second colour: no new
    // hardcoded colour and no new setStyleSheet() call site for the ratchet
    // (tools/audit_colours.py), and it tracks the accent if that is retokenised.
    // Buttons without the property simply do not match this rule.
    "QPushButton[holdUnarmed=\"true\"]:checked { "
    "background-color: rgba(0, 112, 192, 0.35); "
    "color: rgba(255, 255, 255, 0.6); "
    "border: 1px dashed rgba(0, 144, 224, 0.5); }";

static const QString kGreenActive =
    "QPushButton:checked { background-color: {{color.tile.good|#006040}}; color: {{color.tile.goodInk|#00ff88}}; "
    "border: 1px solid {{color.tile.goodEdge|#00a060}}; }";

static constexpr const char* kButtonBase =
    "QPushButton { background: {{color.tile.key|#1a3a5a}}; border: 1px solid {{color.tile.keyEdge|#205070}}; "
    "border-radius: {{sizing.key.radius|3}}px; color: {{color.tile.keyInk|#c8d8e8}}; font-size: 10px; font-weight: bold; }"
    "QPushButton[continuousCompressor=\"true\"] { font-size: 11px; font-weight: normal; }"
    "QPushButton:hover { background: {{color.tile.keyHover|#204060}}; }";

static const QString kStepBtnStyle =
    "QPushButton { background-color: {{color.tile.key|#1a2a3a}}; color: {{color.tile.keyInk|#c8d8e8}}; "
    "border: 1px solid {{color.tile.keyEdge|#205070}}; border-radius: {{sizing.key.radius|2}}px; font-size: 11px; "
    "font-weight: bold; padding: 0px; }";

static constexpr const char* kLabelStyle =
    "QLabel { color: {{color.text.primary}}; font-size: 10px; }";

static constexpr const char* kDimLabelStyle =
    "QLabel { color: {{color.text.secondary}}; font-size: 10px; }";

static constexpr const char* kInsetEditStyle =
    "QLineEdit { font-size: 10px; background: {{color.tile.well|#0a0a18}}; border: 1px solid {{color.tile.line|#1e2e3e}}; "
    "border-radius: 3px; padding: 1px 2px; color: {{color.tile.ink|#c8d8e8}}; }"
    "QLineEdit:focus { border: 1px solid {{color.tile.accent|#00b4d8}}; }";

static constexpr float kAlcGaugeFloorDbfs = -20.0f;
static constexpr float kLevelGaugeFloorDbfs = -40.0f;

// Mouse-over readout formatter for the ALC gauges — one decimal of dBFS so a
// transmitting operator can read the exact SSB-peak level off the bar rather
// than eyeballing it against the -20…0 scale. (#3936)
static HGauge::HoverValueFormatter alcHoverFormatter()
{
    return [](float v) {
        return QStringLiteral("%1 dBFS").arg(QString::number(v, 'f', 1));
    };
}


// ── PhoneCwApplet ────────────────────────────────────────────────────────────

PhoneCwApplet::PhoneCwApplet(QWidget* parent)
    : QWidget(parent)
{
    theme::setContainer(this, QStringLiteral("applet/digi"));
    hide();
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    // Stacked widget holding Phone (index 0) and CW (index 1) panels
    m_stack = new QStackedWidget;
    buildPhonePanel();
    buildCwPanel();
    m_stack->addWidget(m_phonePanel);
    m_stack->addWidget(m_cwPanel);
    m_stack->setCurrentIndex(0);  // Phone by default

    outer->addWidget(m_stack);
}

// ── Phone sub-panel (existing P/CW controls) ────────────────────────────────

void PhoneCwApplet::setMonitorAvailable(bool available)
{
    m_monitorAvailable = available;
    if (!m_monBtn || !m_monSlider) {
        return;
    }
    // Three-state doctrine: dimmed, and the reason where a screen reader hears
    // it (accessibleDescription), not in a tooltip alone.
    const QString reason = QStringLiteral(
        "Unavailable: this radio has no transmit monitor that AetherSDR can "
        "control.");
    if (available) {
        if (m_model) {
            const QSignalBlocker blocker(m_monBtn);
            m_monBtn->setChecked(m_model->sbMonitor());
        }
        m_monBtn->setToolTip(QString());
        m_monBtn->setAccessibleDescription(
            QStringLiteral("Toggle sidetone monitor of transmitted audio"));
        m_monSlider->setToolTip(QString());
        m_monSlider->setAccessibleDescription(
            QStringLiteral("TX sidetone monitor volume"));
    } else {
        const QSignalBlocker blocker(m_monBtn);
        m_monBtn->setChecked(false);
        m_monBtn->setToolTip(reason);
        m_monBtn->setAccessibleDescription(reason);
        m_monSlider->setToolTip(reason);
        m_monSlider->setAccessibleDescription(reason);
    }
    m_monBtn->setEnabled(available);
    m_monSlider->setEnabled(available);
    if (m_monLabel) {
        m_monLabel->setEnabled(available);
    }
}

void PhoneCwApplet::setSelectableMicInputs(bool selectable, const QStringList& inputs)
{
    m_selectableMicInputs = selectable;
    m_micInputSet = selectable ? inputs : QStringList{};
    const bool flexConnectors = selectable && m_micInputSet.isEmpty();
    // +ACC mixes the rear ACCESSORY connector in with the selected input --
    // the same Flex connector family as the MIC/BAL/LINE/ACC entries the combo
    // below collapses to PC, and the same `mic acc` wire text a radio without a
    // command plane drops. It was the one control on this row left live: it
    // toggled, lit green and stayed lit while nothing reached the radio.
    // Unavailable, dimmed, with the reason where a screen reader hears it
    // (theme-style-guide.md, Three-state controls); a tooltip alone is never
    // announced.
    if (m_accBtn) {
        m_accBtn->setEnabled(flexConnectors);
        if (flexConnectors) {
            m_accBtn->setToolTip(QString());
            m_accBtn->setAccessibleDescription(
                QStringLiteral("Enable accessory microphone input"));
        } else {
            const QSignalBlocker blocker(m_accBtn);
            m_accBtn->setChecked(false);
            const QString reason = selectable
                ? QStringLiteral("Unavailable: this radio has no accessory audio input.")
                : QStringLiteral(
                      "Unavailable: this radio has no accessory audio input. It takes "
                      "transmit audio from this computer.");
            m_accBtn->setToolTip(reason);
            m_accBtn->setAccessibleDescription(reason);
        }
    }
    if (!m_micSourceCombo)
        return;
    // Rebuild rather than disable: a greyed-out MIC entry still reads as "this
    // radio has a mic input we could use", which is exactly the wrong thing to
    // tell someone whose transmission is silent because the radio is listening
    // to its network port. PC is the only source we can actually feed.
    const QString wanted = !selectable ? QStringLiteral("PC")
        : (!flexConnectors && m_model) ? m_model->micSelection()
        : m_micSourceCombo->currentText();
    const QStringList items = !selectable ? QStringList{"PC"}
        : flexConnectors ? QStringList{"MIC", "BAL", "LINE", "ACC", "PC"}
        : m_micInputSet;
    QStringList existing;
    for (int i = 0; i < m_micSourceCombo->count(); ++i)
        existing << m_micSourceCombo->itemText(i);
    if (existing == items) {
        return;   // idempotent: capabilitiesChanged fires on every edge
    }
    const bool wasUpdating = m_updatingFromModel;
    m_updatingFromModel = true;   // rebuilding must not look like an operator choice
    m_micSourceCombo->clear();
    m_micSourceCombo->addItems(items);
    const int idx = m_micSourceCombo->findText(wanted);
    m_micSourceCombo->setCurrentIndex(idx >= 0 ? idx : 0);
    m_updatingFromModel = wasUpdating;

    // On a radio with one possible source, SAY so rather than presenting a
    // one-entry dropdown that looks broken.
    // TELL THE MODEL. Rebuilding the combo deliberately suppresses the
    // operator-intent path, which left TransmitModel still reporting "MIC"
    // while the screen showed PC — and radiocert reads the model, so it warned
    // that transmit audio capture was not running on a radio where that is
    // simply not how audio gets there.
    if (!selectable && m_model) {
        m_model->applyMicSelectionState(QStringLiteral("PC"));
    }

    m_micSourceCombo->setEnabled(selectable);
    m_micSourceCombo->setToolTip(
        selectable ? QString()
                   : QStringLiteral(
                         "This radio takes transmit audio from this computer. "
                         "Its own input selection is made on the radio."));
}

void PhoneCwApplet::setMicLevelMeterState(MicMeterSessionState session,
                                          bool available)
{
    const bool stateChanged = session != m_micLevelMeterSession
                              || available != m_micLevelMeterAvailable;
    m_micLevelMeterSession = session;
    m_micLevelMeterAvailable = available;
    if (!m_levelGauge) {
        return;
    }

    const bool connected = session == MicMeterSessionState::Connected;

    // A meter reading belongs to one radio session. MeterModel::clear()
    // resets its cached values on disconnect but emits no mic-meter update, so
    // explicitly discard the prior radio's fill and peak at the lifecycle
    // boundary. An unsupported connected radio gets the same reset before the
    // gauge is hidden. Reset only on a state edge: repeated capability
    // publications while disconnected must not erase live PC-mic telemetry.
    if (stateChanged && (!connected || !available)) {
        resetLevelMeter();
    }
    m_levelGauge->setVisible(!connected || available);
}

void PhoneCwApplet::setDaxVisible(bool visible)
{
    if (!m_daxBtn)
        return;
    m_daxBtn->setVisible(visible);
    if (!visible) {
        const QSignalBlocker blocker(m_daxBtn);
        m_daxBtn->setChecked(false);
    }
}

void PhoneCwApplet::buildPhonePanel()
{
    m_phonePanel = new QWidget;
    auto* vbox = new QVBoxLayout(m_phonePanel);
    vbox->setContentsMargins(4, 2, 4, 2);
    vbox->setSpacing(2);

    // ── Level gauge (mic peak, dBFS: -40 to +10) ────────────────────────
    m_levelGauge = new HGauge(kLevelGaugeFloorDbfs, 10.0f, 0.0f, "Level", "dB",
        {{-40, "-40dB"}, {-30, "-30"}, {-20, "-20"}, {-10, "-10"}, {0, "0"}, {5, "+5"}, {10, "+10"}},
        nullptr, -10.0f);
    m_levelGauge->setObjectName(QStringLiteral("phoneMicLevelGauge"));
    resetLevelMeter();
    m_levelGauge->setAccessibleName("Microphone level gauge");
    m_levelGauge->setAccessibleDescription("Microphone input level in dBFS");
    // Mouse-over readout: exact mic peak in dB. (#3936)
    m_levelGauge->setHoverValueFormatter([](float v) {
        return QStringLiteral("%1 dB").arg(QString::number(v, 'f', 1));
    });
    m_levelGauge->setHoverValuePopupEnabled(true);
    vbox->addWidget(m_levelGauge);

    // ── Compression gauge (dB: -25 to 0, fills right-to-left) ───────────
    m_compGauge = new HGauge(-25.0f, 0.0f, 1.0f, "Compression", "",
        {{-25, "-25dB"}, {-20, "-20"}, {-15, "-15"}, {-10, "-10"}, {-5, "-5"}, {0, "0"}});
    m_compGauge->setReversed(true);
    m_compGauge->setAccessibleName("Compression gauge");
    m_compGauge->setAccessibleDescription("Speech compression amount in dB");
    // Mouse-over readout: the gauge stores compression as a negative offset
    // (-25…0); report it as a positive "amount of compression" in dB. (#3936)
    m_compGauge->setHoverValueFormatter([](float v) {
        return QStringLiteral("%1 dB").arg(QString::number(-v, 'f', 1));
    });
    m_compGauge->setHoverValuePopupEnabled(true);
    vbox->addWidget(m_compGauge);

    // ALC Gain gauge, beside Compression: both show how much the chain changes
    // the audio, while a post-ALC level meter sits near target. Readings stay
    // at or below 0 dB (see kAlcGainGaugeMaxDb), so the yellow (+20) and red
    // (+30) zones are not reached; the reduction side is uncoloured.
    m_alcGainGauge = new HGauge(kAlcGainGaugeMinDb, kAlcGainGaugeMaxDb, 30.0f,
        "ALC Gain", "dB",
        {{-20, "-20dB"}, {-10, "-10"}, {0, "0"}, {10, "+10"}, {20, "+20"},
         {30, "+30"}, {40, "+40"}}, nullptr, 20.0f);
    m_alcGainGauge->setObjectName(QStringLiteral("phoneAlcGainGauge"));
    // The floor, not 0: see resetAlcGain(). A gauge built hidden must not be
    // holding a third-full bar for the moment it is revealed.
    m_alcGainGauge->setValueImmediate(kAlcGainGaugeMinDb);
    m_alcGainGauge->setAccessibleName("ALC gain gauge");
    m_alcGainGauge->setAccessibleDescription(
        "Gain the transmit ALC is applying, in dB; 0 is unity");
    m_alcGainGauge->setHoverValueFormatter([](float v) {
        // Signed, unlike Compression's face: a reduction reads negative.
        return QStringLiteral("%1%2 dB")
            .arg(v > 0.0f ? QStringLiteral("+") : QString())
            .arg(QString::number(v, 'f', 1));
    });
    m_alcGainGauge->setHoverValuePopupEnabled(true);
    // Built hidden. The Phone panel is shared with Flex, Icom and the sim,
    // none of which publish an ALCGAIN meter, and a row they cannot drive is
    // a change to their panel. setHasAlcGainMeter() is what reveals it.
    m_alcGainGauge->setVisible(m_hasAlcGainMeter);
    vbox->addWidget(m_alcGainGauge);

    // ── ALC gauge (post-SW-ALC SSB-peak, dBFS) ──────────────────────────
    // Mirrored in m_cwPanel; both gauges read from MeterModel::alcValueChanged
    // so SSB operators watching mic gain see the same indicator CW
    // operators use to verify clean keying envelope shape.
    m_alcGaugePhone = new HGauge(kAlcGaugeFloorDbfs, 0.0f, -3.0f, "ALC", "dBFS",
        {{-20, "-20"}, {-15, "-15"}, {-10, "-10"}, {-5, "-5"}, {0, "0"}});
    m_alcGaugePhone->setValueImmediate(kAlcGaugeFloorDbfs);
    m_alcGaugePhone->setAccessibleName("ALC gauge (Phone)");
    m_alcGaugePhone->setAccessibleDescription("Automatic level control — post-software-ALC peak (dBFS)");
    m_alcGaugePhone->setHoverValueFormatter(alcHoverFormatter());
    m_alcGaugePhone->setHoverValuePopupEnabled(true);
    vbox->addWidget(m_alcGaugePhone);
    vbox->addSpacing(4);

    // ── Mic profile dropdown ─────────────────────────────────────────────
    m_micProfileCombo = new GuardedComboBox;
    m_micProfileCombo->setFixedHeight(22);
    m_micProfileCombo->setAccessibleName("Microphone profile");
    m_micProfileCombo->setAccessibleDescription("Select microphone processing profile");
    AetherSDR::applyComboStyle(m_micProfileCombo);
    connect(m_micProfileCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) {
        if (!m_updatingFromModel && m_model) {
            QString name = m_micProfileCombo->currentText();
            if (!name.isEmpty())
                m_model->loadMicProfile(name);
        }
    });
    vbox->addWidget(m_micProfileCombo);

    // ── Mic source + level slider + +ACC ─────────────────────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        m_micSourceCombo = new GuardedComboBox;
        m_micSourceCombo->setFixedWidth(55);
        m_micSourceCombo->setFixedHeight(22);
        m_micSourceCombo->setAccessibleName("Microphone source");
        m_micSourceCombo->setAccessibleDescription("Select microphone input source");
        AetherSDR::applyComboStyle(m_micSourceCombo);
        m_micSourceCombo->addItems({"MIC", "BAL", "LINE", "ACC", "PC"});
        // The full list is FlexRadio's connectors; setSelectableMicInputs()
        // narrows it to PC on a radio whose input this client cannot choose.
        connect(m_micSourceCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int) {
            if (!m_updatingFromModel && m_model) {
                m_model->setMicSelection(m_micSourceCombo->currentText());
            }
        });
        row->addWidget(m_micSourceCombo);

        m_micLevelSlider = new GuardedSlider(Qt::Horizontal);
        m_micLevelSlider->setRange(0, 100);
        applyPrimarySliderStyle(m_micLevelSlider);
        m_micLevelSlider->setAccessibleName("Microphone gain");
        m_micLevelSlider->setAccessibleDescription("Microphone input level, 0 to 100");
        row->addWidget(m_micLevelSlider, 1);

        m_micLevelLabel = new QLabel("50");
        ThemeManager::instance().applyStyleSheet(m_micLevelLabel, kLabelStyle);
        m_micLevelLabel->setFixedWidth(22);
        m_micLevelLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        row->addWidget(m_micLevelLabel);

        m_accBtn = new QPushButton("+ACC");
        m_accBtn->setCheckable(true);
        m_accBtn->setFixedHeight(22);
        m_accBtn->setFixedWidth(48);
        m_accBtn->setAccessibleName("Accessory mic input");
        m_accBtn->setAccessibleDescription("Enable accessory microphone input");
        ThemeManager::instance().applyStyleSheet(m_accBtn, QString(kButtonBase) + kGreenActive);
        row->addWidget(m_accBtn);

        connect(m_micLevelSlider, &QSlider::valueChanged, this, [this](int v) {
            m_micLevelLabel->setText(QString::number(v));
            // Don't push to the radio in RADE mode: the slider is acting
            // as client-side RADE gain (PcMicGain), and sending
            // mic_level=N would silently overwrite the user's hardware-mic
            // setting. Ordinary PC mode is resolved by the capability-aware
            // model sync below; only RADE unconditionally owns client gain.
            if (!m_updatingFromModel) {
                if (m_model && !m_radeActive)
                    m_model->setMicLevel(v);
                const bool clientOwnsGain =
                    m_radeActive
                    || (m_selectableMicInputs && m_model && !m_model->hostModulation()
                        && m_model->micSelection() == QLatin1String("PC"));
                if (clientOwnsGain)
                    emit micLevelChanged(v);
            }
        });

        connect(m_accBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_updatingFromModel && m_model)
                m_model->setMicAcc(on);
        });

        vbox->addLayout(row);
    }

    // ── PROC + NOR/DX/DX+ slider + DAX ──────────────────────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        m_procBtn = new QPushButton("PROC");
        markShortcutAction(m_procBtn, "speech_proc_toggle");
        m_procBtn->setCheckable(true);
        m_procBtn->setFixedHeight(22);
        m_procBtn->setFixedWidth(48);
        m_procBtn->setAccessibleName("Speech processor");
        m_procBtn->setAccessibleDescription("Toggle speech processor for compression");
        ThemeManager::instance().applyStyleSheet(m_procBtn, QString(kButtonBase) + kGreenActive);
        row->addWidget(m_procBtn);

        // 3-position slider with NOR / DX / DX+ labels
        auto* procGroup = new QWidget;
        auto* procVbox = new QVBoxLayout(procGroup);
        procVbox->setContentsMargins(0, 0, 0, 0);
        procVbox->setSpacing(0);

        auto* labelsRow = new QHBoxLayout;
        labelsRow->setContentsMargins(0, 0, 0, 0);
        m_procLowLabel = new QLabel("NOR");
        m_procMidLabel = new QLabel("DX");
        m_procHighLabel = new QLabel("DX+");
        m_procLowLabel->setObjectName("procTickLow");
        m_procMidLabel->setObjectName("procTickMid");
        m_procHighLabel->setObjectName("procTickHigh");
        const QString tickLabelStyle =
            QStringLiteral("QLabel { color: {{color.text.primary}}; font-size: 8px; }");
        for (QLabel* tick : {m_procLowLabel, m_procMidLabel, m_procHighLabel}) {
            ThemeManager::instance().applyStyleSheet(tick, tickLabelStyle);
        }
        m_procLowLabel->setAlignment(Qt::AlignLeft | Qt::AlignBottom);
        m_procMidLabel->setAlignment(Qt::AlignCenter | Qt::AlignBottom);
        m_procHighLabel->setAlignment(Qt::AlignRight | Qt::AlignBottom);
        labelsRow->addWidget(m_procLowLabel);
        labelsRow->addWidget(m_procMidLabel);
        labelsRow->addWidget(m_procHighLabel);
        procVbox->addLayout(labelsRow);

        m_procSlider = new GuardedSlider(Qt::Horizontal);
        m_procSlider->setRange(0, 2);
        m_procSlider->setTickInterval(1);
        m_procSlider->setTickPosition(QSlider::NoTicks);
        m_procSlider->setPageStep(1);
        m_procSlider->setFixedHeight(14);
        m_procSlider->setAccessibleName("Processor level");
        m_procSlider->setAccessibleDescription("Speech processor level: Normal, DX, or DX+");
        applyPrimarySliderStyle(m_procSlider);
        procVbox->addWidget(m_procSlider);

        row->addWidget(procGroup, 1);

        // The radio's own COMP number, as its front panel shows it. The
        // presets name themselves in the tick labels, so this stays hidden
        // until a continuous presentation is selected.
        m_procValueLabel = new QLabel("0");
        m_procValueLabel->setFixedWidth(22);
        m_procValueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        m_procValueLabel->setAccessibleName("Compressor level value");
        m_procValueLabel->setVisible(false);
        row->addWidget(m_procValueLabel, 0, Qt::AlignBottom);

        m_daxBtn = new QPushButton("DAX");
        markShortcutAction(m_daxBtn, "dax_toggle");
        m_daxBtn->setCheckable(true);
        m_daxBtn->setFixedHeight(22);
        m_daxBtn->setFixedWidth(48);
        m_daxBtn->setAccessibleName("DAX digital audio");
        m_daxBtn->setAccessibleDescription("Toggle DAX digital audio exchange");
        ThemeManager::instance().applyStyleSheet(m_daxBtn, QString(kButtonBase) + kBlueActive);
        row->addWidget(m_daxBtn);

        connect(m_procBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_updatingFromModel && m_model)
                m_model->setSpeechProcessorEnable(on);
        });

        connect(m_procSlider, &QSlider::valueChanged, this, [this](int pos) {
            m_procValueLabel->setText(QString::number(pos));
            if (!m_updatingFromModel && m_model) {
                m_model->setSpeechProcessorLevel(pos);
            }
        });

        connect(m_daxBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_updatingFromModel && m_model)
                m_model->setDax(on);
        });

        vbox->addLayout(row);
    }

    // ── Source: which compressor runs (Hermes-Lite 2) ───────────────────
    // A status, not a selector: on an HL2 PROC drives AetherTX's compressor,
    // and the radio's own compressor is switched in the TX proc applet. Built
    // hidden; setCompressorSource() shows it while an HL2 is bound.
    {
        m_procSourceRow = new QWidget;
        m_procSourceRow->setObjectName(QStringLiteral("procSourceRow"));
        auto* col = new QVBoxLayout(m_procSourceRow);
        col->setContentsMargins(0, 0, 0, 0);
        col->setSpacing(2);
        auto* row = new QHBoxLayout;
        row->setSpacing(0);
        auto* name = new QLabel(tr("Source"));
        name->setFixedWidth(52);
        row->addWidget(name);
        m_procSource = new QWidget;
        m_procSource->setObjectName(QStringLiteral("procSource"));
        m_procSource->setAccessibleName(tr("Speech processor source"));
        auto* segs = new QHBoxLayout(m_procSource);
        segs->setContentsMargins(0, 0, 0, 0);
        segs->setSpacing(0);
        m_procSourceRadio = new QLabel(tr("Radio"));
        m_procSourceRadio->setObjectName(QStringLiteral("procSourceRadio"));
        m_procSourceAetherTx = new QLabel(tr("AetherTX"));
        m_procSourceAetherTx->setObjectName(QStringLiteral("procSourceAetherTx"));
        for (QLabel* seg : {m_procSourceRadio, m_procSourceAetherTx}) {
            seg->setAlignment(Qt::AlignCenter);
            seg->setFixedHeight(22);
            segs->addWidget(seg, 1);
        }
        row->addWidget(m_procSource, 1);
        col->addLayout(row);
        m_procSourceReason = new QLabel;
        m_procSourceReason->setObjectName(QStringLiteral("procSourceReason"));
        m_procSourceReason->setWordWrap(true);
        for (QLabel* label : {m_procValueLabel, name, m_procSourceReason}) {
            ThemeManager::instance().applyStyleSheet(label, kLabelStyle);
        }
        col->addWidget(m_procSourceReason);
        m_procSourceRow->setVisible(false);
        vbox->addWidget(m_procSourceRow);
        applyCompressorSource();
    }

    // ── MON button + monitor volume slider ───────────────────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        m_monBtn = new QPushButton("MON");
        markShortcutAction(m_monBtn, "tx_monitor_toggle");
        m_monBtn->setCheckable(true);
        m_monBtn->setFixedHeight(22);
        m_monBtn->setFixedWidth(48);
        m_monBtn->setAccessibleName("TX monitor");
        m_monBtn->setAccessibleDescription("Toggle sidetone monitor of transmitted audio");
        ThemeManager::instance().applyStyleSheet(m_monBtn, QString(kButtonBase) + kGreenActive);
        row->addWidget(m_monBtn);

        m_monSlider = new GuardedSlider(Qt::Horizontal);
        m_monSlider->setRange(0, 100);
        applyPrimarySliderStyle(m_monSlider);
        m_monSlider->setAccessibleName("Monitor volume");
        m_monSlider->setAccessibleDescription("TX sidetone monitor volume");
        row->addWidget(m_monSlider, 1);

        m_monLabel = new QLabel("50");
        ThemeManager::instance().applyStyleSheet(m_monLabel, kLabelStyle);
        m_monLabel->setFixedWidth(22);
        m_monLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        row->addWidget(m_monLabel);

        connect(m_monBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_updatingFromModel && m_model)
                m_model->setSbMonitor(on);
        });

        connect(m_monSlider, &QSlider::valueChanged, this, [this](int v) {
            m_monLabel->setText(QString::number(v));
            if (!m_updatingFromModel && m_model)
                m_model->setMonGainSb(v);
        });

        vbox->addLayout(row);
    }
}

void PhoneCwApplet::setSpeechProcessorPresentation(const QString& label, int maximum)
{
    maximum = qBound(2, maximum, 100);
    const bool continuousCompressor = maximum > 2;
    const QString accessibleName = continuousCompressor
        ? tr("Speech compressor") : tr("Speech processor");
    m_procBtn->setText(label.isEmpty()
                           ? (continuousCompressor ? QStringLiteral("COMP")
                                                   : QStringLiteral("PROC"))
                           : label);
    // The four bold glyphs are ambiguous at the legacy button's 48 px width
    // on macOS (the final P renders like F). Give only the continuous IC-9700
    // presentation enough room and a clearer weight; preserve every legacy
    // backend's established PROC geometry and typography exactly.
    m_procBtn->setFixedWidth(continuousCompressor ? 54 : 48);
    m_procBtn->setProperty("continuousCompressor", continuousCompressor);
    m_procBtn->style()->unpolish(m_procBtn);
    m_procBtn->style()->polish(m_procBtn);
    if (m_procBtn->accessibleName() != accessibleName) {
        m_procBtn->setAccessibleName(accessibleName);
        if (QAccessible::isActive()) {
            QAccessibleEvent event(m_procBtn, QAccessible::NameChanged);
            QAccessible::updateAccessibility(&event);
        }
    }
    const QString buttonDescription = continuousCompressor
        ? tr("Toggle the radio speech compressor")
        : tr("Toggle speech processor for compression");
    if (m_procBtn->accessibleDescription() != buttonDescription) {
        m_procBtn->setAccessibleDescription(buttonDescription);
        if (QAccessible::isActive()) {
            QAccessibleEvent event(m_procBtn, QAccessible::DescriptionChanged);
            QAccessible::updateAccessibility(&event);
        }
    }
    const QSignalBlocker blocker(m_procSlider);
    // A tenth of the range per page: one COMP step on the MK2's 0..10, ten
    // percent on the IC-9700's 0..100, one preset on NOR/DX/DX+.
    const int pageStep = std::max(1, maximum / 10);
    m_procSlider->setRange(0, maximum);
    m_procSlider->setPageStep(pageStep);
    m_procSlider->setTickInterval(pageStep);
    m_procLowLabel->setText(maximum == 2 ? QStringLiteral("NOR") : QStringLiteral("0"));
    m_procMidLabel->setText(maximum == 2 ? QStringLiteral("DX")
                                         : QString::number(maximum / 2));
    m_procHighLabel->setText(maximum == 2 ? QStringLiteral("DX+")
                                          : QString::number(maximum));
    const QString sliderDescription = maximum == 2
        ? tr("Speech processor level: Normal, DX, or DX+")
        : (maximum == 100 ? tr("Speech compressor level from 0 to 100 percent")
                          : tr("Speech compressor level from 0 to %1").arg(maximum));
    if (m_procSlider->accessibleDescription() != sliderDescription) {
        m_procSlider->setAccessibleDescription(sliderDescription);
        if (QAccessible::isActive()) {
            QAccessibleEvent event(m_procSlider, QAccessible::DescriptionChanged);
            QAccessible::updateAccessibility(&event);
        }
    }
    if (m_model) {
        m_procSlider->setValue(m_model->speechProcessorLevel());
    }
    // The blocker above swallowed valueChanged, so the readout follows here.
    m_procValueLabel->setText(QString::number(m_procSlider->value()));
    m_procValueLabel->setVisible(continuousCompressor);
}

// ── CW sub-panel ─────────────────────────────────────────────────────────────

// The pitch slider covers the usual CW pitches, so one pixel of drag is about
// one 10 Hz wheel step; the value field keeps the radio's whole range. A radio
// range that does not overlap 200–1200 keeps its own range on the slider.
namespace {

constexpr int kPitchSliderMinHz = 200;
constexpr int kPitchSliderMaxHz = 1200;

struct PitchSliderSpan {
    int minHz;
    int maxHz;
};

PitchSliderSpan pitchSliderSpan(int radioMinHz, int radioMaxHz)
{
    const int lo = std::max(radioMinHz, kPitchSliderMinHz);
    const int hi = std::min(radioMaxHz, kPitchSliderMaxHz);
    return lo < hi ? PitchSliderSpan{lo, hi} : PitchSliderSpan{radioMinHz, radioMaxHz};
}

QString pitchSliderDescription(PitchSliderSpan span, int radioMinHz, int radioMaxHz)
{
    if (span.minHz == radioMinHz && span.maxHz == radioMaxHz) {
        return PhoneCwApplet::tr("CW sidetone pitch in Hz, %1 to %2")
            .arg(radioMinHz).arg(radioMaxHz);
    }
    return PhoneCwApplet::tr("CW sidetone pitch in Hz, %1 to %2. "
                             "The CW pitch frequency field takes %3 to %4.")
        .arg(span.minHz).arg(span.maxHz).arg(radioMinHz).arg(radioMaxHz);
}

} // namespace

void PhoneCwApplet::setCwControlLimits(int minWpm, int maxWpm, int minPitchHz,
                                      int maxPitchHz, int pitchStepHz)
{
    if (minWpm > maxWpm || minPitchHz > maxPitchHz || pitchStepHz < 1) {
        return;
    }
    // Changing sessions must not turn a range clamp into a radio command.
    const QSignalBlocker blocker(m_speedSlider);
    const bool speedRangeChanged = m_speedSlider->minimum() != minWpm
                                   || m_speedSlider->maximum() != maxWpm;
    m_speedSlider->setRange(minWpm, maxWpm);
    auto* speedValidator = qobject_cast<QIntValidator*>(
        const_cast<QValidator*>(m_speedEdit->validator()));
    speedValidator->setRange(minWpm, maxWpm);
    // Capability refreshes can arrive between digits. Intermediate input
    // belongs to the active edit unless the supported range actually changes.
    if (!m_speedEdit->hasFocus()
        || (speedRangeChanged && !m_speedEdit->hasAcceptableInput())) {
        m_speedEdit->setText(QString::number(m_speedSlider->value()));
    }
    m_speedEdit->setAccessibleDescription(
        tr("CW keying speed in words per minute, %1 to %2").arg(minWpm).arg(maxWpm));
    // The radio's range, not the slider's narrower span, decides whether the
    // supported range changed.
    const bool pitchRangeChanged = m_pitchMinHz != minPitchHz
                                   || m_pitchMaxHz != maxPitchHz;
    m_pitchMinHz = minPitchHz;
    m_pitchMaxHz = maxPitchHz;
    m_pitchStepHz = pitchStepHz;
    syncPitchSlider(m_model ? m_model->cwPitch() : m_pitchSlider->value());
    m_pitchSlider->setSingleStep(pitchStepHz);
    m_pitchSlider->setPageStep(pitchStepHz * 10);
    auto* pitchValidator = qobject_cast<QIntValidator*>(
        const_cast<QValidator*>(m_pitchEdit->validator()));
    pitchValidator->setRange(minPitchHz, maxPitchHz);
    // Same rule as speed: a refresh with an unchanged range leaves the
    // active pitch edit alone, even while its first digits are Intermediate.
    if (!m_pitchEdit->hasFocus()
        || (pitchRangeChanged && !m_pitchEdit->hasAcceptableInput())) {
        m_pitchEdit->setText(QString::number(
            m_model ? m_model->cwPitch() : m_pitchSlider->value()));
    }
    m_pitchEdit->setAccessibleDescription(
        tr("CW sidetone pitch in Hz, %1 to %2").arg(minPitchHz).arg(maxPitchHz));
}

void PhoneCwApplet::syncPitchSlider(int pitchHz)
{
    const QSignalBlocker blocker(m_pitchSlider);
    PitchSliderSpan span = pitchSliderSpan(m_pitchMinHz, m_pitchMaxHz);
    // Include the actual pitch so the accessible value and the next wheel
    // or arrow step start there, even outside the usual CW band.
    const int pitch = qBound(m_pitchMinHz, pitchHz, m_pitchMaxHz);
    span.minHz = std::min(span.minHz, pitch);
    span.maxHz = std::max(span.maxHz, pitch);
    // Shrinking under a moving pointer would change the drag scale mid-gesture.
    if (m_pitchSlider->isSliderDown()) {
        span.minHz = std::max(m_pitchMinHz, std::min(span.minHz, m_pitchSlider->minimum()));
        span.maxHz = std::min(m_pitchMaxHz, std::max(span.maxHz, m_pitchSlider->maximum()));
    }
    m_pitchSlider->setRange(span.minHz, span.maxHz);
    m_pitchSlider->setValue(pitch);
    m_pitchSlider->setAccessibleDescription(
        pitchSliderDescription(span, m_pitchMinHz, m_pitchMaxHz));
}

void PhoneCwApplet::commitCwPitch(int value)
{
    if (m_updatingFromModel) {
        return;
    }
    const int bounded = qBound(m_pitchMinHz, value, m_pitchMaxHz);
    const int hz = qBound(m_pitchMinHz,
        m_pitchMinHz + qRound(static_cast<double>(bounded - m_pitchMinHz)
                             / m_pitchStepHz) * m_pitchStepHz,
        m_pitchMaxHz);
    const QSignalBlocker blocker(m_pitchSlider);
    if (m_model) {
        m_model->setCwPitch(hz);
    }
    const int displayedHz = m_model && m_model->confirmsReceiveCwPitch()
        ? m_model->cwPitch() : hz;
    syncPitchSlider(displayedHz);
    m_pitchEdit->setText(QString::number(displayedHz));
}

void PhoneCwApplet::buildCwPanel()
{
    m_cwPanel = new QWidget;
    auto* vbox = new QVBoxLayout(m_cwPanel);
    vbox->setContentsMargins(4, 2, 4, 6);
    vbox->setSpacing(4);

    // ── ALC gauge (post-SW-ALC SSB-peak, dBFS) ──────────────────────────
    // Mirrors the Phone-panel ALC gauge — both read from the same
    // MeterModel::alcValueChanged source.  Range covers normal operating
    // window by default (-20…0 dBFS); capabilities select native percent.
    m_alcGaugeCw = new HGauge(kAlcGaugeFloorDbfs, 0.0f, -3.0f, "ALC", "dBFS",
        {{-20, "-20"}, {-15, "-15"}, {-10, "-10"}, {-5, "-5"}, {0, "0"}});
    m_alcGaugeCw->setValueImmediate(kAlcGaugeFloorDbfs);
    m_alcGaugeCw->setAccessibleName("ALC gauge (CW)");
    m_alcGaugeCw->setAccessibleDescription("Automatic level control — post-software-ALC peak (dBFS)");
    m_alcGaugeCw->setHoverValueFormatter(alcHoverFormatter());
    m_alcGaugeCw->setHoverValuePopupEnabled(true);
    vbox->addWidget(m_alcGaugeCw);
    vbox->addSpacing(2);

    // All left-side labels/buttons share the same width so sliders align.
    static constexpr int kLeftColW = 70;
    static constexpr int kValueW   = 36;
    static constexpr int kGap      = 4;   // pad between label/button and slider

    // ── Delay: label + slider + inset value ─────────────────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        auto* lbl = new QLabel("Delay:");
        AetherSDR::ThemeManager::instance().applyStyleSheet(lbl, "QLabel { color: {{color.text.secondary}}; font-size: 11px; }");
        lbl->setFixedWidth(kLeftColW);
        row->addWidget(lbl);

        row->addSpacing(kGap);

        m_delaySlider = new GuardedSlider(Qt::Horizontal);
        m_delaySlider->setRange(0, 2000);
        m_delaySlider->setSingleStep(10);
        m_delaySlider->setPageStep(100);
        m_delaySlider->setAccessibleName("CW delay");
        m_delaySlider->setAccessibleDescription("CW break-in delay in milliseconds");
        applyPrimarySliderStyle(m_delaySlider);
        row->addWidget(m_delaySlider, 1);

        m_delayEdit = new QLineEdit("500");
        m_delayEdit->setFixedWidth(kValueW);
        m_delayEdit->setAlignment(Qt::AlignCenter);
        m_delayEdit->setValidator(new QIntValidator(0, 2000, m_delayEdit));
        m_delayEdit->installEventFilter(this);   // focus-out restore, #7325
        m_delayEdit->setAccessibleName("CW delay value");
        m_delayEdit->setAccessibleDescription("CW break-in delay in milliseconds, 0 to 2000");
        row->addWidget(m_delayEdit);

        connect(m_delaySlider, &QSlider::valueChanged, this, [this](int v) {
            if (!m_delayEdit->hasFocus())
                m_delayEdit->setText(QString::number(v));
            if (!m_updatingFromModel && m_model)
                m_model->setCwDelay(v);
        });
        connect(m_delayEdit, &QLineEdit::editingFinished, this, [this]() {
            int v = qBound(0, m_delayEdit->text().toInt(), 2000);
            m_delayEdit->setText(QString::number(v));
            m_delaySlider->setValue(v);
        });

        vbox->addLayout(row);
    }

    // ── Speed: label + slider + inset value ─────────────────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        auto* lbl = new QLabel("Speed:");
        AetherSDR::ThemeManager::instance().applyStyleSheet(lbl, "QLabel { color: {{color.text.secondary}}; font-size: 11px; }");
        lbl->setFixedWidth(kLeftColW);
        row->addWidget(lbl);

        row->addSpacing(kGap);

        m_speedSlider = new GuardedSlider(Qt::Horizontal);
        m_speedSlider->setRange(5, 100);
        m_speedSlider->setAccessibleName(tr("CW speed"));
        m_speedSlider->setAccessibleDescription(tr("CW keying speed in words per minute"));
        applyPrimarySliderStyle(m_speedSlider);
        row->addWidget(m_speedSlider, 1);

        m_speedEdit = new QLineEdit("20");
        m_speedEdit->setFixedWidth(kValueW);
        m_speedEdit->setAlignment(Qt::AlignCenter);
        m_speedEdit->setValidator(new QIntValidator(5, 100, m_speedEdit));
        m_speedEdit->installEventFilter(this);   // focus-out restore, #7325
        m_speedEdit->setAccessibleName(tr("CW speed value"));
        m_speedEdit->setAccessibleDescription(tr("CW keying speed in words per minute, 5 to 100"));
        row->addWidget(m_speedEdit);

        connect(m_speedSlider, &QSlider::valueChanged, this, [this](int v) {
            if (!m_speedEdit->hasFocus())
                m_speedEdit->setText(QString::number(v));
            if (!m_updatingFromModel && m_model)
                m_model->setCwSpeed(v);
        });
        connect(m_speedEdit, &QLineEdit::editingFinished, this, [this]() {
            int v = qBound(m_speedSlider->minimum(), m_speedEdit->text().toInt(), m_speedSlider->maximum());
            m_speedEdit->setText(QString::number(v));
            m_speedSlider->setValue(v);
        });

        vbox->addLayout(row);
    }

    // Pitch shares Speed's columns; the keyer toggles have their own row
    // so Qt's font- and style-derived minimum widths fit the viewport.
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        auto* lbl = new QLabel("Pitch:");
        AetherSDR::ThemeManager::instance().applyStyleSheet(lbl,
            "QLabel { color: {{color.text.secondary}}; font-size: 11px; }");
        lbl->setFixedWidth(kLeftColW);
        row->addWidget(lbl);
        row->addSpacing(kGap);

        m_pitchSlider = new GuardedSlider(Qt::Horizontal);
        m_pitchSlider->setSingleStep(m_pitchStepHz);
        m_pitchSlider->setPageStep(m_pitchStepHz * 10);
        syncPitchSlider(600);
        m_pitchSlider->setAccessibleName(tr("CW pitch"));
        connect(m_pitchSlider, &QSlider::sliderReleased, this, [this] {
            syncPitchSlider(m_pitchSlider->value());
        });
        applyPrimarySliderStyle(m_pitchSlider);
        row->addWidget(m_pitchSlider, 1);

        m_pitchEdit = new QLineEdit("600");
        m_pitchEdit->setAlignment(Qt::AlignCenter);
        m_pitchEdit->setFixedWidth(kValueW);
        m_pitchEdit->setAccessibleName(tr("CW pitch frequency"));
        m_pitchEdit->setAccessibleDescription(tr("CW sidetone pitch in Hz, 100 to 6000"));
        m_pitchEdit->setValidator(new QIntValidator(m_pitchMinHz, m_pitchMaxHz, m_pitchEdit));
        m_pitchEdit->installEventFilter(this);   // focus-out restore, #7325
        row->addWidget(m_pitchEdit);

        connect(m_pitchSlider, &QSlider::valueChanged,
                this, &PhoneCwApplet::commitCwPitch);
        connect(m_pitchEdit, &QLineEdit::editingFinished, this, [this] {
            commitCwPitch(m_pitchEdit->text().toInt());
        });

        vbox->addLayout(row);
    }

    // ── Sidetone: toggle button + slider + inset value ──────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        m_sidetoneBtn = new QPushButton("Sidetone");
        m_sidetoneBtn->setCheckable(true);
        m_sidetoneBtn->setFixedHeight(22);
        m_sidetoneBtn->setFixedWidth(kLeftColW);
        m_sidetoneBtn->setAccessibleName("CW sidetone");
        m_sidetoneBtn->setAccessibleDescription("Toggle CW sidetone monitor");
        row->addWidget(m_sidetoneBtn);

        row->addSpacing(kGap);

        m_sidetoneSlider = new GuardedSlider(Qt::Horizontal);
        m_sidetoneSlider->setRange(0, 100);
        m_sidetoneSlider->setAccessibleName("Sidetone volume");
        m_sidetoneSlider->setAccessibleDescription("CW sidetone monitor volume");
        applyPrimarySliderStyle(m_sidetoneSlider);
        row->addWidget(m_sidetoneSlider, 1);

        m_sidetoneEdit = new QLineEdit("50");
        m_sidetoneEdit->setFixedWidth(kValueW);
        m_sidetoneEdit->setAlignment(Qt::AlignCenter);
        m_sidetoneEdit->setValidator(new QIntValidator(0, 100, m_sidetoneEdit));
        m_sidetoneEdit->installEventFilter(this);   // focus-out restore, #7325
        m_sidetoneEdit->setAccessibleName("Sidetone volume value");
        m_sidetoneEdit->setAccessibleDescription("CW sidetone monitor volume, 0 to 100");
        row->addWidget(m_sidetoneEdit);

        connect(m_sidetoneBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_updatingFromModel && m_model)
                m_model->setCwSidetone(on);
            // Drive the local sidetone in lockstep with the radio's.
            emit sidetoneEnabledChanged(on);
        });

        connect(m_sidetoneSlider, &QSlider::valueChanged, this, [this](int v) {
            if (!m_sidetoneEdit->hasFocus())
                m_sidetoneEdit->setText(QString::number(v));
            if (!m_updatingFromModel && m_model)
                m_model->setMonGainCw(v);
            // Same volume for both radio (mon_gain_cw) and local sidetone.
            emit sidetoneVolumeChanged(v);
        });
        connect(m_sidetoneEdit, &QLineEdit::editingFinished, this, [this]() {
            int v = qBound(0, m_sidetoneEdit->text().toInt(), 100);
            m_sidetoneEdit->setText(QString::number(v));
            m_sidetoneSlider->setValue(v);
        });

        vbox->addLayout(row);
    }

    // ── L / R pan slider ─────────────────────────────────────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        // L/R labels sit close to the slider ends, not in the wide left column
        auto* lLbl = new QLabel("L");
        ThemeManager::instance().applyStyleSheet(lLbl, kDimLabelStyle);
        row->addWidget(lLbl);

        // The same centre-out pan as the RX applet and the VFO audio tab:
        // centre mark, double-click recentres, and the drag readout and the
        // accessible value say C, L30 or R30 rather than the raw 0-100 sent
        // as mon_pan_cw (#7260).
        m_cwPanSlider = new CenterMarkSlider(50, Qt::Horizontal);
        m_cwPanSlider->setRange(0, 100);
        m_cwPanSlider->setValue(50);
        m_cwPanSlider->setAccessibleName(tr("CW audio pan"));
        m_cwPanSlider->setAccessibleDescription(tr("CW monitor audio pan, left to right"));
        applyPrimarySliderStyle(m_cwPanSlider);
        row->addWidget(m_cwPanSlider, 1);

        auto* rLbl = new QLabel("R");
        ThemeManager::instance().applyStyleSheet(rLbl, kDimLabelStyle);
        row->addWidget(rLbl);

        connect(m_cwPanSlider, &QSlider::valueChanged, this, [this](int v) {
            if (!m_updatingFromModel && m_model)
                m_model->setMonPanCw(v);
        });

        vbox->addLayout(row);
    }

    // ── Keyer toggles ──────────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        m_breakinBtn = new QPushButton("Breakin");
        m_breakinBtn->setCheckable(true);
        m_breakinBtn->setFixedHeight(22);
        m_breakinBtn->setAccessibleName("CW break-in");
        m_breakinBtn->setAccessibleDescription("Toggle full break-in QSK mode");
        m_breakinBtn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        row->addWidget(m_breakinBtn, 1);

        m_iambicBtn = new QPushButton("Iambic");
        m_iambicBtn->setCheckable(true);
        m_iambicBtn->setFixedHeight(22);
        m_iambicBtn->setAccessibleName("Iambic keyer");
        m_iambicBtn->setAccessibleDescription("Toggle iambic paddle keyer mode");
        m_iambicBtn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        row->addWidget(m_iambicBtn, 1);

        // Opt-in: re-send the set break-in delay after every CW speed change so
        // SmartSDR's speed-linked QSK-floor walk can't drop an inline amp into
        // hot-switching (#5288). Off by default; persisted client-side.
        m_holdDelayBtn = new QPushButton("Hold Delay");
        m_holdDelayBtn->setCheckable(true);
        m_holdDelayBtn->setFixedHeight(22);
        m_holdDelayBtn->setAccessibleName("Hold break-in delay");
        // Scope the claim: this rides behind the speed commands THIS client
        // sends. A speed change made at the radio's front panel or by another
        // client arrives as status, and Principle II keeps us off that path, so
        // the delay still walks there. #5519's triage asked for the limit to be
        // stated so "Hold Delay" is not read as an absolute guarantee to an amp.
        m_holdDelayBtn->setAccessibleDescription(
            "Re-send the break-in delay you set after each CW speed change made "
            "here, so the radio's speed-linked QSK floor does not hot-switch an "
            "inline amplifier. Speed changes made at the radio or by another "
            "client are not covered.");
        m_holdDelayBtn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        row->addWidget(m_holdDelayBtn, 1);

        // Both blue toggles share one style call site — the hardcoded-colour
        // ratchet (tools/audit_colours.py) counts call sites, so a per-button
        // line would trip it even while reusing the same constants.
        for (auto* blueToggle : { m_iambicBtn, m_holdDelayBtn }) {
            ThemeManager::instance().applyStyleSheet(blueToggle, QString(kButtonBase) + kBlueActive);
        }

        connect(m_breakinBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_updatingFromModel && m_model)
                m_model->setCwBreakIn(on);
        });

        connect(m_iambicBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_updatingFromModel && m_model)
                m_model->setCwIambic(on);
        });

        connect(m_holdDelayBtn, &QPushButton::toggled, this, [this](bool on) {
            if (m_updatingFromModel)
                return;
            // Client-side preference, not radio state — persist it here and
            // hand the flag to the model (Constitution III: the radio has no
            // concept to store).
            AppSettings::instance().setValue("CwHoldBreakInDelay",
                                             on ? "True" : "False");
            AppSettings::instance().save();
            if (m_model)
                m_model->setHoldBreakInDelay(on);
            updateHoldDelayAffordance();
        });

        vbox->addLayout(row);
    }

    // ── APF: toggle button + level slider + inset value ─────────────────
    // The audio peaking filter was reachable only from the slice flag's DSP
    // tab, which is two clicks away and closes on focus loss.  CW operators
    // ride it constantly, so it belongs on the always-visible CW face next to
    // the other keying controls (#4879).  Same SliceModel as the DSP-tab pair,
    // so the two surfaces mirror each other with no bridging.
    {
        // The row lives in its own container so the capability gate can hide it
        // whole — see setHasAudioPeakingFilter().
        m_apfRow = new QWidget;
        m_apfRow->setObjectName(QStringLiteral("cwApfRow"));
        auto* row = new QHBoxLayout(m_apfRow);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(4);

        m_apfBtn = new QPushButton("APF");
        m_apfBtn->setCheckable(true);
        m_apfBtn->setFixedHeight(22);
        m_apfBtn->setFixedWidth(kLeftColW);
        // A stable id for the automation bridge, which addresses controls by
        // objectName before accessible name — see the note on makeDsp() in
        // VfoWidget.cpp.  The DSP-tab twin is "dspAPFBtn".
        m_apfBtn->setObjectName(QStringLiteral("cwApfBtn"));
        m_apfBtn->setAccessibleName("CW audio peaking filter");
        m_apfBtn->setAccessibleDescription(
            "Toggle the CW audio peaking filter on the active slice");
        m_apfBtn->setToolTip("CW audio peaking filter — narrows the audio "
                             "passband around the CW pitch frequency to improve S/N.");
        row->addWidget(m_apfBtn);

        row->addSpacing(kGap);

        m_apfSlider = new GuardedSlider(Qt::Horizontal);
        m_apfSlider->setObjectName(QStringLiteral("cwApfSlider"));
        m_apfSlider->setRange(0, 100);
        m_apfSlider->setValue(50);
        m_apfSlider->setAccessibleName("APF bandwidth");
        m_apfSlider->setAccessibleDescription("CW audio peaking filter bandwidth");
        m_apfSlider->setToolTip("Adjusts APF bandwidth. Higher values narrow the "
                                "peak for better CW selectivity. Enabled when APF is on.");
        applyPrimarySliderStyle(m_apfSlider);
        row->addWidget(m_apfSlider, 1);

        m_apfEdit = new QLineEdit("50");
        m_apfEdit->setFixedWidth(kValueW);
        m_apfEdit->setAlignment(Qt::AlignCenter);
        m_apfEdit->setValidator(new QIntValidator(0, 100, m_apfEdit));
        m_apfEdit->installEventFilter(this);   // focus-out restore, #7325
        m_apfEdit->setAccessibleName("APF bandwidth value");
        m_apfEdit->setAccessibleDescription("CW audio peaking filter bandwidth, 0 to 100");
        row->addWidget(m_apfEdit);

        // m_hasAudioPeakingFilter is checked on the OUTBOUND edge too, not
        // just in the sync. Hiding and disabling the row stops a person
        // driving it, but the automation bridge and any programmatic
        // setChecked() still reach the signal — and a verb this radio's
        // firmware cannot execute must not leave the client on any path.
        connect(m_apfBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_updatingFromModel && m_hasAudioPeakingFilter && m_slice)
                m_slice->setApf(on);
        });
        connect(m_apfSlider, &QSlider::valueChanged, this, [this](int v) {
            if (!m_apfEdit->hasFocus())
                m_apfEdit->setText(QString::number(v));
            if (!m_updatingFromModel && m_hasAudioPeakingFilter && m_slice)
                m_slice->setApfLevel(v);
        });
        connect(m_apfEdit, &QLineEdit::editingFinished, this, [this]() {
            const int v = qBound(0, m_apfEdit->text().toInt(), 100);
            m_apfEdit->setText(QString::number(v));
            m_apfSlider->setValue(v);
        });

        vbox->addWidget(m_apfRow);
    }

    // One setStyleSheet() site per style for the whole CW face, since
    // tools/audit_colours.py ratchets on call sites. The two pan labels keep
    // kDimLabelStyle; m_iambicBtn is styled with m_holdDelayBtn in
    // buildCwPanel()'s kBlueActive loop.
    for (QPushButton* btn : {m_sidetoneBtn, m_breakinBtn, m_apfBtn})
        ThemeManager::instance().applyStyleSheet(btn, QString(kButtonBase) + kGreenActive);
    for (QLineEdit* edit : {m_delayEdit, m_speedEdit, m_pitchEdit, m_sidetoneEdit, m_apfEdit})
        ThemeManager::instance().applyStyleSheet(edit, kInsetEditStyle);

    // No slice is bound until AppletPanel::setSlice runs, so start the row
    // inert rather than showing controls that would silently go nowhere.
    syncApfFromSlice();
}

// ── Mode switching ───────────────────────────────────────────────────────────

void PhoneCwApplet::setTransmitControlsAvailable(bool available)
{
    if (m_transmitControlsAvailable == available) { return; }
    m_transmitControlsAvailable = available;
    // Pitch and APF are receive controls too, so their CW face remains usable.
    const QList<QWidget*> controls{m_phonePanel, m_delaySlider, m_delayEdit,
        m_speedSlider, m_speedEdit, m_sidetoneBtn, m_sidetoneSlider,
        m_sidetoneEdit, m_cwPanSlider, m_breakinBtn, m_iambicBtn, m_holdDelayBtn};
    for (QWidget* control : controls) {
        if (!available) {
            control->setProperty("transmitAvailableTooltip", control->toolTip());
            control->setProperty("transmitAvailableDescription", control->accessibleDescription());
        }
        control->setEnabled(available);
        control->setToolTip(available
            ? control->property("transmitAvailableTooltip").toString()
            : tr("Transmit controls are unavailable on this receive-only radio"));
        control->setAccessibleDescription(available
            ? control->property("transmitAvailableDescription").toString()
            : tr("Transmit controls are unavailable on this receive-only radio"));
    }
}

void PhoneCwApplet::setMode(const QString& mode)
{
    // A Flex reports bare "CW"; an Icom spells the same mode CWU, and CWL is
    // the reverse-side one. All three drive this applet. (The HL2 reported
    // CWU as well until Hl2Backend::setSliceMode began collapsing it onto CW;
    // Icom still does, so nothing is removed here.)
    bool isCw = isCwMode(mode);
    m_stack->setCurrentIndex(isCw ? 1 : 0);
}

// ── Model binding ────────────────────────────────────────────────────────────

void PhoneCwApplet::setTransmitModel(TransmitModel* model)
{
    m_model = model;
    if (!m_model) return;

    // "Hold break-in delay" is a client-side opt-in (default off): seed the
    // model and the button from AppSettings once, at bind time. syncCwFromModel
    // reflects it thereafter; the button's own toggled handler writes it back.
    {
        const bool hold = AppSettings::instance()
                              .value("CwHoldBreakInDelay", "False")
                              .toString() == "True";
        m_model->setHoldBreakInDelay(hold);
        const QSignalBlocker b(m_holdDelayBtn);
        m_holdDelayBtn->setChecked(hold);
        updateHoldDelayAffordance();
    }

    // Phone signals
    connect(m_model, &TransmitModel::micStateChanged,
            this, &PhoneCwApplet::syncPhoneFromModel);
    connect(m_model, &TransmitModel::stateChanged,
            this, &PhoneCwApplet::applyLevelMeterReceiveGate);
    connect(m_model, &TransmitModel::moxChanged,
            this, [this](bool) { applyLevelMeterReceiveGate(); });

    connect(m_model, &TransmitModel::micProfileListChanged, this, [this]() {
        m_updatingFromModel = true;
        const QSignalBlocker blocker(m_micProfileCombo);
        const QString current = m_micProfileCombo->currentText();
        m_micProfileCombo->clear();
        m_micProfileCombo->addItems(m_model->micProfileList());
        int idx = m_micProfileCombo->findText(m_model->activeMicProfile());
        if (idx >= 0) m_micProfileCombo->setCurrentIndex(idx);
        else if (!current.isEmpty()) {
            idx = m_micProfileCombo->findText(current);
            if (idx >= 0) m_micProfileCombo->setCurrentIndex(idx);
        }
        m_updatingFromModel = false;
    });

    // Host-modulating backend: PC is the only possible source, so show it and
    // take the choice away rather than offering jacks that do not exist.
    connect(m_model, &TransmitModel::hostModulationChanged, this, [this](bool on) {
        if (!m_micSourceCombo) return;
        m_updatingFromModel = true;
        const QSignalBlocker blocker(m_micSourceCombo);
        if (on && m_selectableMicInputs && !m_micInputSet.isEmpty()) {
            const int idx = m_micSourceCombo->findText(m_model->micSelection());
            m_micSourceCombo->setCurrentIndex(idx >= 0 ? idx : 0);
            m_micSourceCombo->setEnabled(true);
            m_micSourceCombo->setToolTip(QString());
            m_updatingFromModel = false;
            return;
        }
        if (on) {
            m_micSourceCombo->clear();
            m_micSourceCombo->addItem(QStringLiteral("PC"));
            m_micSourceCombo->setCurrentIndex(0);
        }
        m_micSourceCombo->setEnabled(!on);
        m_micSourceCombo->setToolTip(
            on ? tr("This radio is modulated by AetherSDR, so the PC microphone "
                    "is the only input. The other sources are FlexRadio jacks.")
               : QString());
        m_updatingFromModel = false;
    });

    connect(m_model, &TransmitModel::micInputListChanged, this, [this]() {
        m_updatingFromModel = true;
        const QSignalBlocker blocker(m_micSourceCombo);
        const QString current = m_model->micSelection();
        if (m_selectableMicInputs && !m_micInputSet.isEmpty()) {
            const int idx = m_micSourceCombo->findText(current);
            if (idx >= 0) m_micSourceCombo->setCurrentIndex(idx);
            m_updatingFromModel = false;
            return;
        }
        m_micSourceCombo->clear();
        m_micSourceCombo->addItems(m_model->micInputList());
        int idx = m_micSourceCombo->findText(current);
        if (idx >= 0) m_micSourceCombo->setCurrentIndex(idx);
        m_updatingFromModel = false;
    });

    // CW signals — phoneStateChanged covers CW field updates too
    connect(m_model, &TransmitModel::phoneStateChanged,
            this, &PhoneCwApplet::syncCwFromModel);
    // holdBreakInDelay is a UI-only opt-in and rides its own signal, not
    // phoneStateChanged — keep the button mirroring the model whatever moves it.
    connect(m_model, &TransmitModel::holdBreakInDelayChanged, this,
            [this](bool on) {
        const QSignalBlocker b(m_holdDelayBtn);
        m_holdDelayBtn->setChecked(on);
        updateHoldDelayAffordance();
    });
    // Arming is what actually decides whether the toggle is protecting anything,
    // and it moves independently of the checked state — on the operator's first
    // delay, and on every disconnect. Mirror it too, or the button keeps showing
    // the state it had when it was last toggled.
    connect(m_model, &TransmitModel::holdBreakInDelayArmedChanged, this,
            [this](bool) { updateHoldDelayAffordance(); });

    syncPhoneFromModel();
    syncCwFromModel();
}

// ── Slice binding ────────────────────────────────────────────────────────────

void PhoneCwApplet::setSlice(SliceModel* slice)
{
    // Disconnect before re-binding.  This is the whole slice→applet edge, and
    // the applet owns every connection on it, so a blanket disconnect is exact.
    if (m_slice)
        disconnect(m_slice, nullptr, this, nullptr);

    m_slice = slice;

    if (m_slice) {
        connect(m_slice, &SliceModel::receiveDspRequested, this, [this] {
            if (m_slice && m_slice->receiveControlsConfirmed()) { syncApfFromSlice(); }
        }, Qt::QueuedConnection);
        connect(m_slice, &SliceModel::modeChanged,
                this, &PhoneCwApplet::setMode);
        // Radio-side echo drives the UI; the button below only requests
        // (Principle II).  Both edges land here, so an APF change made from
        // the DSP tab, another Multi-Flex client, or the front panel shows up
        // on this face too.
        connect(m_slice, &SliceModel::apfChanged,
                this, &PhoneCwApplet::syncApfFromSlice);
        connect(m_slice, &SliceModel::apfLevelChanged,
                this, &PhoneCwApplet::syncApfFromSlice);
        setMode(m_slice->mode());
    }

    syncApfFromSlice();
}

void PhoneCwApplet::setHasAudioPeakingFilter(bool has)
{
    // APF's ONLY effect is `slice set <n> apf=`. That is a Flex firmware verb,
    // not "any radio-side DSP" — Icom declares hasRadioSideDsp for NR/NB/notch
    // and has no APF register, which is why this row is behind
    // hasAudioPeakingFilter rather than hasRadioSideDsp.
    //
    // Rides capabilitiesChanged, which repeats on every edge, so bail on no-op.
    if (m_hasAudioPeakingFilter == has)
        return;
    m_hasAudioPeakingFilter = has;
    syncApfFromSlice();
}

void PhoneCwApplet::syncApfFromSlice()
{
    if (!m_apfBtn) return;

    // Hidden, not merely disabled, on a radio with no audio peaking filter —
    // matching VfoWidget::applyRadioSideDspVisibility(), which hides rather
    // than greys the DSP grid's buttons. A disabled control still claims the
    // feature exists here and is simply unavailable right now, which is the
    // wrong thing to tell someone on an Icom.
    if (m_apfRow)
        m_apfRow->setVisible(m_hasAudioPeakingFilter);

    const bool bound = m_hasAudioPeakingFilter && !m_slice.isNull();
    const bool on    = bound && m_slice->apfOn();
    const int  level = bound ? m_slice->apfLevel() : 50;

    m_updatingFromModel = true;
    m_apfBtn->setEnabled(bound);
    m_apfBtn->setChecked(on);
    // The level row follows the filter's engagement, radio echo included — a
    // slider that talks to a disengaged filter reads as "APF is broken" (#4658).
    m_apfSlider->setEnabled(bound && on);
    m_apfEdit->setEnabled(bound && on);
    m_apfSlider->setValue(level);
    if (!m_apfEdit->hasFocus() || (m_slice && m_slice->receiveControlsConfirmed()))
        m_apfEdit->setText(QString::number(level));
    m_updatingFromModel = false;
}

// ── Phone sync ───────────────────────────────────────────────────────────────

void PhoneCwApplet::syncPhoneFromModel()
{
    if (!m_model) return;
    m_updatingFromModel = true;

    {
        const QSignalBlocker blocker(m_micSourceCombo);
        int idx = m_micSourceCombo->findText(m_model->micSelection());
        if (idx >= 0) m_micSourceCombo->setCurrentIndex(idx);
    }

    // A genuine selectable PC input is Flex client audio and therefore owns
    // PcMicGain.  On Icom/HL2 the single "PC" label is synthetic: the backend
    // owns and reports the level (on the HL2 its per-radio PC mic gain), so
    // adopt that radio value.
    const bool clientOwnsGain =
        m_radeActive
        || (m_selectableMicInputs && !m_model->hostModulation()
            && m_model->micSelection() == QLatin1String("PC"));
    const QSignalBlocker micLevelBlocker(m_micLevelSlider);
    if (clientOwnsGain) {
        int pcGain = AppSettings::instance().value("PcMicGain", 100).toInt();
        m_micLevelSlider->setValue(pcGain);
        m_micLevelLabel->setText(QString::number(pcGain));
    } else {
        m_micLevelSlider->setValue(m_model->micLevel());
        m_micLevelLabel->setText(QString::number(m_model->micLevel()));
    }
    // Held, not merely set once: setSelectableMicInputs(false) unlights +ACC,
    // and a refresh must not light a dimmed control back up from a model value
    // that belongs to a radio whose inputs this client cannot select.
    m_accBtn->setChecked(m_selectableMicInputs && m_model->micAcc());
    m_procBtn->setChecked(m_model->speechProcessorEnable());

    {
        int level = m_model->speechProcessorLevel();
        int pos = qBound(m_procSlider->minimum(), level, m_procSlider->maximum());
        m_procSlider->setValue(pos);
    }

    { const QSignalBlocker b(m_daxBtn); m_daxBtn->setChecked(m_model->daxOn()); }
    m_monBtn->setChecked(m_monitorAvailable && m_model->sbMonitor());
    m_monSlider->setValue(m_model->monGainSb());
    m_monLabel->setText(QString::number(m_model->monGainSb()));

    {
        const QSignalBlocker blocker(m_micProfileCombo);
        int idx = m_micProfileCombo->findText(m_model->activeMicProfile());
        if (idx >= 0) m_micProfileCombo->setCurrentIndex(idx);
    }

    m_updatingFromModel = false;
}

// ── CW sync ──────────────────────────────────────────────────────────────────

// "Hold Delay" has three states, not two: off, on-and-holding-a-delay, and
// on-but-holding-nothing. The third is reachable every session — the preference
// is persisted in AppSettings, the held delay is cleared by
// TransmitModel::resetState() on every disconnect — and on a feature whose whole
// job is keeping an amplifier's relay out of QSK, a checked button that is
// silently inert is the wrong thing to show (#5288 review, blocker 1).
//
// Styled by property selector so the ratchet stays flat; the tooltip and the
// accessible description carry the same distinction for non-visual use.
void PhoneCwApplet::updateHoldDelayAffordance()
{
    if (!m_holdDelayBtn || !m_transmitControlsAvailable) return;
    const bool on    = m_model && m_model->holdBreakInDelay();
    const bool armed = m_model && m_model->holdBreakInDelayArmed();
    const bool unarmed = on && !armed;

    if (m_holdDelayBtn->property("holdUnarmed").toBool() != unarmed) {
        m_holdDelayBtn->setProperty("holdUnarmed", unarmed);
        // A dynamic property does not restyle an already-polished widget.
        m_holdDelayBtn->style()->unpolish(m_holdDelayBtn);
        m_holdDelayBtn->style()->polish(m_holdDelayBtn);
    }

    m_holdDelayBtn->setToolTip(
        !on ? tr("Off: the radio's speed-linked QSK floor may move the break-in "
                 "delay when you change CW speed.")
        : unarmed ? tr("On, but holding nothing yet — set a break-in delay and it "
                       "will be re-sent after each CW speed change you make here. "
                       "The held value is cleared when the radio disconnects.")
        : tr("Holding %1 ms: re-sent after each CW speed change made here. Speed "
             "changes made at the radio or by another client are not covered.")
             .arg(m_model->cwDelay()));
}

void PhoneCwApplet::syncCwFromModel()
{
    if (!m_model) return;
    m_updatingFromModel = true;

    m_delaySlider->setValue(m_model->cwDelay());
    // hasFocus() guards prevent clobbering a value the user is mid-edit;
    // the slider setValue above drives the non-focus setText via valueChanged.
    if (!m_delayEdit->hasFocus())
        m_delayEdit->setText(QString::number(m_model->cwDelay()));

    m_speedSlider->setValue(m_model->cwSpeed());
    if (!m_speedEdit->hasFocus())
        m_speedEdit->setText(QString::number(m_model->cwSpeed()));

    m_sidetoneBtn->setChecked(m_model->cwSidetone());
    m_sidetoneSlider->setValue(m_model->monGainCw());
    if (!m_sidetoneEdit->hasFocus())
        m_sidetoneEdit->setText(QString::number(m_model->monGainCw()));

    m_cwPanSlider->setValue(m_model->monPanCw());

    m_breakinBtn->setChecked(m_model->cwBreakIn());
    m_iambicBtn->setChecked(m_model->cwIambic());
    m_holdDelayBtn->setChecked(m_model->holdBreakInDelay());
    updateHoldDelayAffordance();

    syncPitchSlider(m_model->cwPitch());
    if (!m_pitchEdit->hasFocus() || m_model->confirmsReceiveCwPitch())
        m_pitchEdit->setText(QString::number(m_model->cwPitch()));

    m_updatingFromModel = false;
}

// ── RADE state ───────────────────────────────────────────────────────────────

void PhoneCwApplet::setRadeActive(bool on)
{
    if (m_radeActive == on) return;
    m_radeActive = on;
    // Refresh slider to show PcMicGain when RADE is active (client-authoritative)
    // or the radio's mic_level when reverting to a hardware mic path.
    syncPhoneFromModel();
    applyLevelMeterReceiveGate();
    if (!on) {
        m_levelGauge->setValue(-150.0f);
        m_levelGauge->setPeakValue(-150.0f);
    }
}

// ── Meter updates ────────────────────────────────────────────────────────────

void PhoneCwApplet::updateMeters(float micLevel, float compLevel,
                                  float micPeak, float compPeak)
{
    Q_UNUSED(compLevel);
    Q_UNUSED(compPeak);

    // Suppress every mic level source while receiving when the user disables
    // the level meter during receive.
    if (m_model && !m_model->metInRx() && !m_model->isTransmitting()) {
        applyLevelMeterReceiveGate();
        return;
    }

    m_levelGauge->setValue(micLevel);
    m_levelGauge->setPeakValue(micPeak);
    // Compression gauge is now driven exclusively by updateCompression()
}

void PhoneCwApplet::applyLevelMeterReceiveGate()
{
    if (m_model && !m_model->metInRx() && !m_model->isTransmitting()) {
        m_levelGauge->setValue(-150.0f);
        m_levelGauge->setPeakValue(-150.0f);
    }
}

void PhoneCwApplet::resetLevelMeter()
{
    m_levelGauge->setValueImmediate(kLevelGaugeFloorDbfs);
    m_levelGauge->clearPeak();
}

void PhoneCwApplet::setCompressionMaximumDb(float maximum)
{
    if (!std::isfinite(maximum) || maximum <= 0.0f || maximum == m_compressionMaximumDb) {
        return;
    }
    m_compressionMaximumDb = maximum;
    QVector<HGauge::Tick> ticks;
    for (float value = maximum; value > 0.0f; value -= 5.0f) {
        ticks.append({-value, value == maximum
            ? QStringLiteral("-%1dB").arg(value) : QString::number(-value)});
    }
    ticks.append({0.0f, QStringLiteral("0")});
    m_compGauge->setRange(-maximum, 0.0f, 1.0f, ticks);
}

void PhoneCwApplet::updateCompression(float compPeak)
{
    // MeterModel exposes a positive physical amount; the face fills in reverse.
    const float compressionDb = qBound(0.0f, compPeak, m_compressionMaximumDb);
    m_compGauge->setValue(-compressionDb);
}

void PhoneCwApplet::updateAlcGain(float gainDb)
{
    if (!m_alcGainGauge) {
        return;
    }
    // No clamp here: HGauge clamps to its own range, so a reduction deeper
    // than the -20 dB floor renders as an empty bar.
    m_alcGainGauge->setValue(gainDb);
}

void PhoneCwApplet::resetAlcGain()
{
    if (!m_alcGainGauge) {
        return;
    }
    // THE FACE FLOOR, NOT ZERO, and the distinction is the whole point of
    // hasAlcGainValue(). This face runs -20..+40, so HGauge renders 0 dB as a
    // bar one third full -- and 0 dB is also a real reading, "the ALC is
    // holding at unity". Driving to 0 on unkey, on disconnect and as the first
    // thing shown after a TX-slice change therefore painted a confident
    // measurement in the one state where nothing has been measured. resetAlc()
    // beside it drives to its own floor for the same reason; an empty bar is
    // the only rendering of "no reading" this widget has.
    m_alcGainGauge->setValueImmediate(kAlcGainGaugeMinDb);
    m_alcGainGauge->clearPeak();
}

void PhoneCwApplet::setHasAlcGainMeter(bool has)
{
    if (m_hasAlcGainMeter == has) {
        return;
    }
    m_hasAlcGainMeter = has;
    if (!m_alcGainGauge) {
        return;
    }
    // Discard the departing radio's last gain before hiding, for the same
    // reason setMicLevelMeterState() resets the Level gauge at the lifecycle
    // boundary: a reading kept behind a hidden widget comes back as the next
    // radio's when the gauge is shown again.
    if (!has) {
        resetAlcGain();
    }
    m_alcGainGauge->setVisible(has);
}

void PhoneCwApplet::setCompressorSource(TxFunctionOwner owner, bool shown)
{
    if (owner == m_procSourceOwner && shown == m_procSourceShown) {
        return;
    }
    m_procSourceOwner = owner;
    m_procSourceShown = shown;
    applyCompressorSource();
}

void PhoneCwApplet::setAetherTxCompression(bool compressor, bool aetherVoice)
{
    if (compressor == m_aetherTxCompressor && aetherVoice == m_aetherTxAetherVoice) {
        return;
    }
    m_aetherTxCompressor = compressor;
    m_aetherTxAetherVoice = aetherVoice;
    applyCompressorSource();
}

void PhoneCwApplet::applyCompressorSource()
{
    if (!m_procSourceRow) {
        return;
    }
    m_procSourceRow->setVisible(m_procSourceShown);
    // The lit segment carries the word; Off lights neither and says so below.
    const auto style = [](QLabel* seg, bool lit) {
        ThemeManager::instance().applyStyleSheet(seg, lit
            ? QStringLiteral("QLabel { background: {{color.accent}}; color: {{color.canon.onAccent}};"
                             " border: 1px solid {{color.accent}}; font-size: 11px; font-weight: bold; }")
            : QStringLiteral("QLabel { background: {{color.background.1}}; color: {{color.control.inactive}};"
                             " border: 1px solid {{color.border.subtle}}; font-size: 11px; }"));
    };
    style(m_procSourceRadio, m_procSourceOwner == TxFunctionOwner::Radio);
    style(m_procSourceAetherTx, m_procSourceOwner == TxFunctionOwner::AetherTx);
    QString description;
    QString reason;
    switch (m_procSourceOwner) {
    case TxFunctionOwner::Radio:
        description = tr("Radio: the Hermes-Lite 2 compresses");
        break;
    case TxFunctionOwner::AetherTx:
        if (m_aetherTxAetherVoice && m_aetherTxCompressor) {
            description = tr("AetherTX: its Compressor and AetherVoice stages are on");
            reason = tr("In use by AetherTX: its Compressor and AetherVoice are on.");
        } else if (m_aetherTxAetherVoice) {
            description = tr("AetherTX: its AetherVoice stage is on");
            reason = tr("In use by AetherTX: its AetherVoice is on.");
        } else {
            description = tr("AetherTX: its Compressor stage is on");
            reason = tr("In use by AetherTX: its Compressor is on.");
        }
        break;
    case TxFunctionOwner::Off:
    default:
        description = tr("Off");
        reason = tr("Off: no compressor in use.");
        break;
    }
    if (m_procSource->accessibleDescription() != description) {
        m_procSource->setAccessibleDescription(description);
        QAccessibleEvent event(m_procSource, QAccessible::DescriptionChanged);
        QAccessible::updateAccessibility(&event);
    }
    if (m_procSourceReason->text() != reason) {
        m_procSourceReason->setText(reason);
        m_procSourceReason->setAccessibleName(reason);
        QAccessibleEvent event(m_procSourceReason, QAccessible::NameChanged);
        QAccessible::updateAccessibility(&event);
    }
    m_procSourceReason->setVisible(!reason.isEmpty());
}

void PhoneCwApplet::setAlcMeterUnit(const QString& unit)
{
    if (unit == m_alcMeterUnit) {
        return;
    }
    if (unit != QLatin1String("Percent") && unit != QLatin1String("dBFS")) {
        return;
    }
    m_alcMeterUnit = unit;
    const bool percent = unit == QLatin1String("Percent");
    const QVector<HGauge::Tick> ticks = percent
        ? QVector<HGauge::Tick>{{0, "0"}, {25, "25"}, {50, "50"}, {75, "75"}, {100, "100"}}
        : QVector<HGauge::Tick>{{-20, "-20"}, {-15, "-15"}, {-10, "-10"}, {-5, "-5"}, {0, "0"}};
    for (HGauge* gauge : {m_alcGaugePhone, m_alcGaugeCw}) {
        if (!gauge) {
            continue;
        }
        gauge->setUnit(percent ? QStringLiteral("%") : QStringLiteral("dBFS"));
        gauge->setRange(percent ? 0.0f : -20.0f, percent ? 100.0f : 0.0f,
                        percent ? 85.0f : -3.0f, ticks);
        gauge->setAccessibleDescription(percent
            ? tr("Automatic level control — radio-reported percent")
            : tr("Automatic level control — post-software-ALC peak (dBFS)"));
        gauge->setHoverValueFormatter(percent
            ? std::function<QString(float)>([](float value) {
                return QStringLiteral("%1 %").arg(QString::number(value, 'f', 1));
              }) : alcHoverFormatter());
    }
    // A unit change invalidates the old animation coordinates immediately.
    const float floor = percent ? 0.0f : kAlcGaugeFloorDbfs;
    for (HGauge* gauge : {m_alcGaugePhone, m_alcGaugeCw}) {
        if (gauge) {
            gauge->setValueImmediate(floor);
            gauge->clearPeak();
        }
    }
}

void PhoneCwApplet::resetAlc()
{
    const float floor = m_alcMeterUnit == QLatin1String("Percent") ? 0.0f : -20.0f;
    for (HGauge* gauge : {m_alcGaugePhone, m_alcGaugeCw}) {
        if (gauge) {
            gauge->setValue(floor);
            gauge->clearPeak();
        }
    }
}

void PhoneCwApplet::updateAlc(float alc)
{
    // Single source (MeterModel::alcValueChanged) → both panel mirrors.
    // HGauge clamps to the capability-selected native range: percent for
    // Icom and the existing dBFS range for host ALC.
    if (m_alcGaugePhone) m_alcGaugePhone->setValue(alc);
    if (m_alcGaugeCw)    m_alcGaugeCw->setValue(alc);
}

bool PhoneCwApplet::eventFilter(QObject* obj, QEvent* ev)
{
    if (ev->type() == QEvent::FocusOut
        && (obj == m_speedEdit || obj == m_pitchEdit || obj == m_delayEdit
            || obj == m_sidetoneEdit || obj == m_apfEdit)) {
        // QLineEdit emits no editingFinished for Intermediate text ("2" under
        // a 5 WPM floor, "6" under 100 Hz, an empty field, or an over-range
        // number with no more digits than the maximum, such as "3000" in the
        // 0-2000 delay), so nothing commits and the field would keep showing
        // what was typed (#7325). Put the current
        // value back once the edit has finished its own focus-out: restoring
        // here would make the text acceptable in time for editingFinished,
        // and the pitch path would send a cw pitch command for no change.
        // Leaving for the edit's own context menu, or for another window,
        // keeps a half-typed value, as before.
        const Qt::FocusReason reason = static_cast<QFocusEvent*>(ev)->reason();
        if (reason != Qt::PopupFocusReason && reason != Qt::ActiveWindowFocusReason) {
            auto* edit = static_cast<QLineEdit*>(obj);
            QTimer::singleShot(0, edit, [this, edit] {
                if (edit->hasFocus() || edit->hasAcceptableInput()) {
                    return;
                }
                // Each edit's slider follows the radio even while the edit
                // has focus; pitch reads the model, as setCwControlLimits does.
                int value = 0;
                if (edit == m_pitchEdit) {
                    value = m_model ? m_model->cwPitch() : m_pitchSlider->value();
                } else if (edit == m_speedEdit) {
                    value = m_speedSlider->value();
                } else if (edit == m_delayEdit) {
                    value = m_delaySlider->value();
                } else if (edit == m_sidetoneEdit) {
                    value = m_sidetoneSlider->value();
                } else {
                    value = m_apfSlider->value();
                }
                edit->setText(QString::number(value));
            });
        }
    }
    return QWidget::eventFilter(obj, ev);
}

} // namespace AetherSDR
