#include "SpectrumOverlayMenu.h"
#include "GlassColorDialog.h"
#include "PanMenuGlass.h"
#include "FrontEndOverloadIndicator.h"
#include "core/TxKeyingMarker.h"
#include "ActivePlanBand.h"
#include "AntennaChoiceGate.h"
#include "StationAntennaMenu.h"
#include "DeclaredBandMenuPolicy.h"
#include "DisplaySettings.h"
#include "DspParamPopup.h"
#include "MemoryBrowsePanel.h"
#include "SpectrumWidget.h"
#include "SpectrumOverlayWheelGuard.h"
#include "AutoBlackMode.h"
#include "WaterfallScrollback.h"
#include "GuardedSlider.h"
#include "FftTraceDecomb.h"
#include "FftTraceSmoothing.h"
#include "ComboStyle.h"
#include "Theme.h"
#include "core/GpuSelector.h"
#include "models/SliceModel.h"
#include "models/BandPlanManager.h"
#include "models/BandDefs.h"
#include "models/BandSettings.h"
#include "core/KiwiSdrManager.h"

#include <QPushButton>
#include <QComboBox>
#include <QStandardItemModel>
#include <QAbstractItemView>
#include <QToolTip>
#include <QSlider>
#include <QLabel>
#include <QAccessible>
#include <QAccessibleEvent>
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QSignalBlocker>
#include <QEvent>
#include <QScopedValueRollback>
#include <QFrame>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyle>
#include <QFontMetrics>
#include <QColorDialog>
#include <QRegularExpression>
#include <QColorDialog>

#include <algorithm>
#include <cmath>
#include <optional>
#include <QPointer>

#include "core/ThemeManager.h"

namespace AetherSDR {

// A station port in the RX ANT combo: its pick in this role, and as item data
// a key no radio token takes ("station:<id>:<token>").
static constexpr int kStationAntennaRole = Qt::UserRole + 1;

static QString stationAntennaComboKey(const QString& id, const QString& token)
{
    return QStringLiteral("station:%1:%2").arg(id, token);
}

static constexpr int BTN_W = 68;
static constexpr int BTN_H = 22;
static constexpr int WF_RATE_SLIDER_MIN = 1;
static constexpr int WF_RATE_SLIDER_MAX = 100;
// The control is a 1..100 waterfall-rate value. The tooltip describes percent
// semantics, but the label intentionally shows only the number.
//
// Firmware 4.2.18 behavior is counterintuitive from the field name: the tested
// UI direction is value 1 slowest and value 100 fastest, and that value is sent
// directly as line_duration. Do not invert this mapping based on the protocol
// field name alone.
static constexpr int WF_LINE_DURATION_MIN_MS = 1;
static constexpr int WF_LINE_DURATION_MAX_MS = 100;

SliceModel* antennaTargetSliceForPan(RadioModel* radioModel,
                                     SliceModel* currentSlice,
                                     const QString& panId)
{
    if (currentSlice && (panId.isEmpty() || currentSlice->panId() == panId)) {
        return currentSlice;
    }

    if (radioModel && !panId.isEmpty()) {
        for (SliceModel* candidate : radioModel->slices()) {
            if (candidate && candidate->panId() == panId) {
                return candidate;
            }
        }
    }

    return currentSlice;
}

static QString scrollbackMinutesText(int minutes)
{
    return SpectrumOverlayMenu::tr("%1 min").arg(minutes);
}

// FFT Smooth / De-comb value label: 0 is "Off", anything else the number.
static QString offOrValueText(int value)
{
    return value == 0 ? SpectrumOverlayMenu::tr("Off") : QString::number(value);
}

static QString rateSliderLabelText(int sliderValue)
{
    return QString::number(sliderValue);
}

// THE AUTO CHECKBOX'S STANDING HELP TEXT, hoisted out of the constructor so the
// one place that temporarily replaces it can put it back.
// setAutoRfGainRefusalDescription writes a refusal over this tooltip; clearing
// that refusal to an EMPTY tooltip would not be the pre-refusal state either,
// so the clear restores this literal rather than QString().
static QString autoRfGainHelpToolTip()
{
    return QStringLiteral(
        "Automatic RF Gain — reduces gain when the radio's converter clips.\n"
        "The slider becomes the CEILING: this can only take gain away, never add.\n"
        "On by default; switching it off is remembered per radio.\n"
        "Does nothing while transmitting.");
}

static constexpr int kKiwiSdrWaterfallRateMax = 4;

static QString kiwiWaterfallDbText(int db)
{
    return QStringLiteral("%1 dBm").arg(db);
}

static int reserveValueLabelText(QLabel* label, const QString& text,
                                 int minimumWidth)
{
    if (!label) {
        return minimumWidth;
    }

    constexpr int kHorizontalPadding = 6;
    const QFontMetrics metrics(label->font());
    const int width = std::max(minimumWidth,
                               metrics.horizontalAdvance(text)
                                   + kHorizontalPadding);
    label->setFixedWidth(width);
    return width;
}

static QString kiwiWaterfallRateText(int rate)
{
    return rate <= 0 ? QStringLiteral("Auto") : QString::number(rate);
}

static constexpr int lineDurationToRateSliderValue(int lineDuration)
{
    return std::clamp(lineDuration,
                      WF_LINE_DURATION_MIN_MS,
                      WF_LINE_DURATION_MAX_MS);
}

static constexpr int rateSliderValueToLineDuration(int sliderValue)
{
    return std::clamp(sliderValue,
                      WF_RATE_SLIDER_MIN,
                      WF_RATE_SLIDER_MAX);
}

static_assert(rateSliderValueToLineDuration(1) == 1);
static_assert(rateSliderValueToLineDuration(100) == 100);
static_assert(lineDurationToRateSliderValue(1) == 1);
static_assert(lineDurationToRateSliderValue(100) == 100);

class WaterfallRateSlider : public GuardedSlider {
public:
    explicit WaterfallRateSlider(QWidget* parent = nullptr)
        : GuardedSlider(Qt::Horizontal, parent)
    {
    }

protected:
    void mousePressEvent(QMouseEvent* ev) override
    {
        if (ControlsLock::isLocked()) {
            ev->ignore();
            return;
        }
        if (ev->button() == Qt::LeftButton) {
            setSliderDown(true);
            setValue(valueFromPosition(ev->position().x()));
            showDragValuePopup(ev->globalPosition().toPoint());
            ev->accept();
            return;
        }
        GuardedSlider::mousePressEvent(ev);
    }

    void mouseMoveEvent(QMouseEvent* ev) override
    {
        if (ControlsLock::isLocked()) {
            ev->ignore();
            return;
        }
        if (isSliderDown() && ev->buttons().testFlag(Qt::LeftButton)) {
            setValue(valueFromPosition(ev->position().x()));
            showDragValuePopup(ev->globalPosition().toPoint());
            ev->accept();
            return;
        }
        GuardedSlider::mouseMoveEvent(ev);
    }

    void mouseReleaseEvent(QMouseEvent* ev) override
    {
        if (isSliderDown() && ev->button() == Qt::LeftButton) {
            setValue(valueFromPosition(ev->position().x()));
            setSliderDown(false);
            showDragValuePopup(ev->globalPosition().toPoint());
            if (m_dragValuePopup)
                m_dragValuePopup->linger();
            ev->accept();
            return;
        }
        GuardedSlider::mouseReleaseEvent(ev);
    }

private:
    int valueFromPosition(qreal x) const
    {
        const int span = maximum() - minimum();
        if (span <= 0) {
            return minimum();
        }
        const qreal ratio = std::clamp(x / static_cast<qreal>(std::max(1, width() - 1)),
                                       static_cast<qreal>(0.0),
                                       static_cast<qreal>(1.0));
        return minimum() + static_cast<int>(std::round(ratio * span));
    }
};

static bool isLoopSelectableRxAntenna(const QString& token)
{
    const QString upper = token.trimmed().toUpper();
    return upper == QStringLiteral("ANT1") || upper == QStringLiteral("ANT2");
}

// Band button size (slightly smaller for the grid)
static constexpr int BAND_BTN_W = 48;
static constexpr int BAND_BTN_H = 26;

// Every overlay panel's frame, scoped to the widget's own objectName rather
// than a bare "QWidget { … }" selector. A Qt type selector matches subclasses
// AND descendants, so an unscoped panel sheet paints its own frame onto every
// bare container inside it, and reaches Qt's tooltip QLabel for the panel's
// descendants (#4440, #4444). Takes the widget and sets both the object name
// and the style in one call so the two can't drift apart (a typo in one used
// to silently un-style the panel with no compile error). Routed through
// ThemeManager so the border stays theme-aware instead of pinning the dark
// theme's #304050 literal.
//
// Panels are siblings of the menu and children of the spectrum, so a mouse
// event a panel or its descendants ignore (a right press on a label or button,
// a double-click on empty space) would otherwise propagate to the spectrum's
// tuning handlers (#6802). WA_NoMousePropagation stops it at the panel. Every
// QWidget panel is built and rebuilt through this helper; MemoryBrowsePanel,
// which styles itself, sets the attribute at its creation site.
static void applyPanelStyle(QWidget* panel, const QString& objectName)
{
    panel->setObjectName(objectName);
    panel->setAttribute(Qt::WA_NoMousePropagation);
    panmenu::skin(
        panel,
        QStringLiteral("QWidget#%1 { background: rgba(15, 15, 26, 220); "
                       "border: 1px solid {{color.background.2}}; border-radius: 3px; }")
            .arg(objectName),
        QStringLiteral("QWidget#%1 { background: transparent; border: none; }").arg(objectName));
}

// Transparent, object-name-scoped style for bare containers inside a panel
// (label+control rows, the Display scroll area/viewport/content). Scoped
// because an unscoped "QWidget { … }" cascades onto children and their tooltip
// labels. QWidget# even for the QScrollArea: the name already pins one widget.
// `childRules` styles the row's children through this one call (already scoped).
static void applyTransparentStyle(QWidget* widget, const QString& objectName,
                                  const QString& childRules = {},
                                  const QString& glassChildRules = {})
{
    widget->setObjectName(objectName);
    const QString own =
        QStringLiteral("QWidget#%1 { background: transparent; border: none; }").arg(objectName);
    panmenu::skin(widget, own + childRules, own + glassChildRules);
}

static const QString kLabelStyle =
    "QLabel { background: transparent; border: none; "
    "color: #8aa8c0; font-size: 10px; font-weight: bold; }";

static const QString kMenuBtnNormal =
    "QPushButton { background: rgba(20, 30, 45, 240); "
    "border: 1px solid rgba(255, 255, 255, 40); border-radius: 2px; "
    "color: #c8d8e8; font-size: 11px; font-weight: bold; }"
    "QPushButton:hover { background: rgba(0, 112, 192, 180); "
    "border: 1px solid #0090e0; }";

static const QString kMenuBtnActive =
    "QPushButton { background: rgba(0, 112, 192, 180); "
    "border: 1px solid #0090e0; border-radius: 2px; "
    "color: #ffffff; font-size: 11px; font-weight: bold; }";

static const QString kBandBtnStyle =
    "QPushButton { background: rgba(30, 40, 55, 220); "
    "border: 1px solid #304050; border-radius: 3px; "
    "color: #c8d8e8; font-size: 11px; font-weight: bold; }"
    "QPushButton:hover { background: rgba(0, 112, 192, 180); "
    "border: 1px solid #0090e0; }"
    "QPushButton:checked { background: {{color.background.2}}; "
    "color: {{color.text.primary}}; border: 2px solid {{color.text.primary}}; }";

static const QString kXvtrBtnStyle =
    "QPushButton { background: rgba(30, 40, 55, 220); "
    "border: 1px solid #304050; border-radius: 3px; "
    "color: #00d0ff; font-size: 11px; font-weight: bold; }"
    "QPushButton:hover { background: rgba(0, 112, 192, 180); "
    "border: 1px solid #0090e0; }"
    "QPushButton:checked { background: {{color.background.2}}; "
    "color: {{color.text.primary}}; border: 2px solid {{color.text.primary}}; }";

static inline QString colorPickerBtnStyle(const QString& colorHex)
{
    return QStringLiteral("QPushButton { background: %1; border: 1px solid #506070; "
                          "border-radius: 2px; }").arg(colorHex);
}

static QPushButton* makeMenuBtn(const QString& text, QWidget* parent)
{
    auto* btn = new QPushButton(text, parent);
    btn->setFixedSize(BTN_W, BTN_H);
    panmenu::skin(btn, kMenuBtnNormal, panmenu::keySheet(11));
    return btn;
}

// Band button grid uses shared BandDefs + special entries.
// Index into this array for the grid layout below.
struct BandGridEntry {
    const char* label;
    const char* bandName;  // key for BandSettings (e.g. "20m")
    double freqMhz;
    const char* mode;
};

static constexpr BandGridEntry BAND_GRID[] = {
    {"160",  "160m",  1.900,  "LSB"},   // 0
    {"80",   "80m",   3.800,  "LSB"},   // 1
    {"60",   "60m",   5.357,  "USB"},   // 2
    {"40",   "40m",   7.200,  "LSB"},   // 3
    {"30",   "30m",  10.125,  "DIGU"},  // 4
    {"20",   "20m",  14.225,  "USB"},   // 5
    {"17",   "17m",  18.130,  "USB"},   // 6
    {"15",   "15m",  21.300,  "USB"},   // 7
    {"12",   "12m",  24.950,  "USB"},   // 8
    {"10",   "10m",  28.400,  "USB"},   // 9
    {"6",    "6m",   50.150,  "USB"},   // 10
    {"WWV",  "WWV",  10.000,  "AM"},    // 11
    {"GEN",  "GEN",   0.500,  "AM"},    // 12
    {"2200", "2200m", 0.1375, "CW"},    // 13
    {"630",  "630m",  0.475,  "CW"},    // 14
    {"XVTR", "",      0.0,    ""},      // 15
    // Built-in transverter bands — appended at the end so HF/utility
    // indices stay stable.  Surfaced conditionally via the radio's
    // ModelCapabilities (#695).
    {"4",    "4m",   70.200,  "USB"},   // 16 — FLEX-6500 (Region 1) + FLEX-6700
    {"2",    "2m",  144.200,  "USB"},   // 17 — FLEX-6700
};

// Indices into BAND_GRID for the built-in transverter bands.  Used by
// the conditional VHF row in setXvtrBands().
constexpr int kBandIdxXvtr = 15;
constexpr int kBandIdx4m = 16;
constexpr int kBandIdx2m = 17;

SpectrumOverlayMenu::SpectrumOverlayMenu(QWidget* parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_TransparentForMouseEvents, false);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAutoFillBackground(false);

    // Toggle button (arrow)
    m_toggleBtn = new QPushButton(this);
    m_toggleBtn->setFixedSize(BTN_W, BTN_H);
    panmenu::skin(m_toggleBtn, "QPushButton { background: rgba(20, 30, 45, 240); "
        "border: 1px solid rgba(255, 255, 255, 40); border-radius: 2px; "
        "color: {{color.text.primary}}; font-size: 13px; font-weight: bold; }"
        "QPushButton:hover { background: rgba(0, 112, 192, 180); "
        "border: 1px solid {{color.accent.dim}}; }", panmenu::keySheet(13));
    connect(m_toggleBtn, &QPushButton::clicked, this, &SpectrumOverlayMenu::toggle);

    // Menu buttons — Band, ANT, DSP handled specially (sub-panels)
    // `objName` is the automation bridge's handle on each row. Without it the
    // sub-panels behind these buttons (Display, Band, ANT, DAX, Memory) are
    // unreachable from a test: their contents are addressable but nothing can
    // open them, so every control inside reads as "not visible".
    struct BtnDef {
        QString text;
        const char* objName;
        const char* a11y;
        int specialIdx;
        void (SpectrumOverlayMenu::*sig)();
    };
    // QT_TR_NOOP marks each name for lupdate here and tr() translates it at the
    // use site below — tr() on a non-literal extracts nothing.
    const BtnDef defs[] = {
        // 0 — handled separately (signal has panId arg)
        {"+RX",     "panMenuAddRxBtn",    QT_TR_NOOP("Add receive slice"),   -1, nullptr},
        {"+TNF",    "panMenuAddTnfBtn",   QT_TR_NOOP("Add tracking notch filter"), -1,
         &SpectrumOverlayMenu::addTnfClicked},                       // 1
        {"Band",    "panMenuBandBtn",     QT_TR_NOOP("Band panel"),           0, nullptr},
        {"ANT",     "panMenuAntBtn",      QT_TR_NOOP("Antenna panel"),        1, nullptr},
        {"Display", "panMenuDisplayBtn",  QT_TR_NOOP("Display panel"),        4, nullptr},
        {"Memory",  "panMenuMemoryBtn",   QT_TR_NOOP("Memory panel"),         5, nullptr},
        // Add Memory lives at the top of MemoryBrowsePanel, outside the scrolling rows.
        {"DAX",     "panMenuDaxBtn",      QT_TR_NOOP("DAX panel"),            3, nullptr},
    };

    for (const auto& def : defs) {
        auto* btn = makeMenuBtn(def.text, this);
        btn->setObjectName(QString::fromLatin1(def.objName));
        btn->setAccessibleName(tr(def.a11y));
        if (def.specialIdx == 0)
            connect(btn, &QPushButton::clicked, this, &SpectrumOverlayMenu::toggleBandPanel);
        else if (def.specialIdx == 1)
            connect(btn, &QPushButton::clicked, this, &SpectrumOverlayMenu::toggleAntPanel);
        else if (def.specialIdx == 3)
            connect(btn, &QPushButton::clicked, this, &SpectrumOverlayMenu::toggleDaxPanel);
        else if (def.specialIdx == 4)
            connect(btn, &QPushButton::clicked, this, &SpectrumOverlayMenu::toggleDisplayPanel);
        else if (def.specialIdx == 5)
            connect(btn, &QPushButton::clicked, this, &SpectrumOverlayMenu::toggleMemoryPanel);
        else if (def.text == "+RX")
            connect(btn, &QPushButton::clicked, this, [this]() { emit addRxClicked(m_panId); });
        else if (def.sig)
            connect(btn, &QPushButton::clicked, this, def.sig);
        m_menuBtns.append(btn);
    }

    // Menu button tooltips
    if (m_menuBtns.size() >= 7) {
        m_menuBtns[kBtnAddRx]->setToolTip("Add a new receive slice on this panadapter.");
        m_menuBtns[kBtnAddTnf]->setToolTip("Add a tracking notch filter at the current frequency.");
        m_menuBtns[kBtnBand]->setToolTip("Open band selector.");
        m_menuBtns[kBtnAnt]->setToolTip("Open antenna and RF gain controls.");
        m_menuBtns[kBtnDisplay]->setToolTip("Open panadapter and waterfall display settings.");
        m_menuBtns[kBtnMemoryBrowse]->setToolTip("Browse saved memories for quick recall.");
        m_menuBtns[kBtnDax]->setToolTip("Open DAX audio routing channel selector.");
    }

    buildBandPanel();
    buildAntPanel();
    buildDaxPanel();
    buildDisplayPanel();
    buildMemoryPanel();

    m_wheelGuard = new SpectrumOverlayWheelGuard(this);
    m_wheelGuard->setDisplayScrollArea(m_displayScroll);
    m_wheelGuard->guardTree(
        this, SpectrumOverlayWheelGuard::BoundaryMode::Consume);
    m_wheelGuard->guardTree(
        m_bandPanel, SpectrumOverlayWheelGuard::BoundaryMode::Consume);
    m_wheelGuard->guardTree(
        m_antPanel, SpectrumOverlayWheelGuard::BoundaryMode::Consume);
    m_wheelGuard->guardTree(
        m_daxPanel, SpectrumOverlayWheelGuard::BoundaryMode::Consume);
    m_wheelGuard->guardTree(
        m_displayPanel,
        SpectrumOverlayWheelGuard::BoundaryMode::ScrollDisplay);
    m_wheelGuard->guardTree(
        m_memoryPanel, SpectrumOverlayWheelGuard::BoundaryMode::Consume);

    // An open Display or Memory panel must follow the panadapter height
    // as it resizes so its last row stays reachable by scrolling.
    if (parentWidget()) {
        parentWidget()->installEventFilter(this);
    }

    updateLayout();

    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this] {
        m_card.reset();
        for (QWidget* root : {static_cast<QWidget*>(this), m_bandPanel, m_xvtrPanel, m_antPanel,
                              m_daxPanel, m_displayPanel}) {
            panmenu::reskin(root);
        }
        update();
    });

    // Inspector coverage — every button + sub-panel inside the overlay
    // menu paints via applyStyleSheet, so child widgets are tracked
    // individually.  Declare the same token set on the overlay menu
    // itself so an Inspect-mode click on the menu's empty area (or its
    // toggle arrow / row dividers) still surfaces a useful hit-list
    // rather than falling through to the SpectrumWidget catch-all.
    AetherSDR::ThemeManager::instance().declareWidgetTokens(this, QStringList{
        "color.background.0", "color.background.1",
        "color.text.primary", "color.text.label",
        "color.accent", "color.accent.bright", "color.accent.dim",
        "color.border.subtle", "color.border.strong",
    });
}

void SpectrumOverlayMenu::paintEvent(QPaintEvent* event)
{
    // One pane behind the whole strip; flat themes show only its buttons.
    if (!m_card.paint(this)) {
        QWidget::paintEvent(event);
    }
}

void SpectrumOverlayMenu::raiseAll()
{
    raise();
    if (m_bandPanel)    m_bandPanel->raise();
    if (m_xvtrPanel)    m_xvtrPanel->raise();
    if (m_antPanel)     m_antPanel->raise();
    if (m_daxPanel)     m_daxPanel->raise();
    if (m_displayPanel) m_displayPanel->raise();
    if (m_memoryPanel)  m_memoryPanel->raise();
}

void SpectrumOverlayMenu::setMemories(const QMap<int, MemoryEntry>& memories, bool writable)
{
    if (m_memoryPanel) {
        m_memoryPanel->setMemories(memories);
        m_memoryPanel->setWritable(writable);
    }
}

// ── Band sub-panel ────────────────────────────────────────────────────────────

void SpectrumOverlayMenu::buildBandPanel()
{
    m_bandPanel = new panmenu::GlassPanel(parentWidget());
    applyPanelStyle(m_bandPanel, QStringLiteral("bandPanel"));
    m_bandPanel->hide();

    auto* grid = new QGridLayout(m_bandPanel);
    grid->setContentsMargins(2, 2, 2, 2);
    grid->setSpacing(2);

    m_bandButtons.clear();
    m_bandBtnFreqs.clear();
    m_lastHighlightedBand.clear();

    constexpr int layout[][3] = {
        {0, 1, 2},      // 160, 80, 60
        {3, 4, 5},      // 40, 30, 20
        {6, 7, 8},      // 17, 15, 12
        {9, 10, -1},    // 10, 6
        {11, 12, -1},   // WWV, GEN
        {13, 14, 15},   // 2200, 630, XVTR
    };

    for (int row = 0; row < 6; ++row) {
        for (int col = 0; col < 3; ++col) {
            int idx = layout[row][col];
            if (idx < 0) continue;

            auto* btn = new QPushButton(BAND_GRID[idx].label, m_bandPanel);
            btn->setFixedSize(BAND_BTN_W, BAND_BTN_H);
            panmenu::skin(btn, kBandBtnStyle, panmenu::bandKeySheet());

            QString bandName = QString::fromLatin1(BAND_GRID[idx].bandName);
            double freq = BAND_GRID[idx].freqMhz;
            QString mode = QString::fromLatin1(BAND_GRID[idx].mode);
            if (idx == 15) {
                // XVTR button → open Radio Setup XVTR tab (#571)
                connect(btn, &QPushButton::clicked, this, [this]() {
                    hideAllSubPanels();
                    emit xvtrSetupRequested();
                });
            } else if (bandName.isEmpty()) {
                btn->setEnabled(false);
            } else {
                btn->setCheckable(true);
                connect(btn, &QPushButton::clicked, this, [this, bandName, freq, mode]() {
                    hideAllSubPanels();
                    emit bandSelected(bandName, freq, mode);
                });
                m_bandBtnFreqs.append({btn, freq});
                m_bandButtons.append({btn, bandName});
            }

            grid->addWidget(btn, row, col);
        }
    }

    applyTuningRangeToBandButtons();
    updateActiveBandHighlight();
    m_bandPanel->adjustSize();
}

// ── ANT sub-panel ─────────────────────────────────────────────────────────────

void SpectrumOverlayMenu::buildAntPanel()
{
    m_antPanel = new panmenu::GlassPanel(parentWidget());
    applyPanelStyle(m_antPanel, QStringLiteral("antPanel"));
    m_antPanel->hide();

    auto* vbox = new QVBoxLayout(m_antPanel);
    vbox->setContentsMargins(6, 6, 6, 6);
    vbox->setSpacing(4);

    constexpr int kLabelW = 48;
    constexpr int kValueW = 20;

    // RX ANT row
    auto* antRow = new QHBoxLayout;
    antRow->setSpacing(4);
    auto* antLabel = new QLabel("RX ANT:");
    panmenu::skin(antLabel, kLabelStyle, panmenu::labelSheet(10, true));
    antLabel->setFixedWidth(kLabelW);
    antRow->addWidget(antLabel);
    m_rxAntCmb = new GuardedComboBox;
    m_rxAntCmb->setObjectName(QStringLiteral("panRxAntennaCombo"));
    panmenu::skinCombo(m_rxAntCmb);
    // A refresh skipped while the list is open is replayed when it closes.
    m_rxAntCmb->view()->installEventFilter(this);
    antRow->addWidget(m_rxAntCmb, 1);
    vbox->addLayout(antRow);

    connect(m_rxAntCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int index) {
        if (m_updatingFromModel || index < 0)
            return;
        if (const auto pick = stationAntennaPickFrom(
                m_rxAntCmb->itemData(index, kStationAntennaRole))) {
            if (m_radioModel) {
                // The pick re-enters refreshAntennaCombo() through
                // stationAntennasChanged, inside this combo's own index
                // signal: held off here, it runs queued below.
                const QString refusal = [this, &pick] {
                    const QScopedValueRollback<bool> inPick(m_rxAntennaPickInProgress, true);
                    return m_radioModel->selectStationAntenna(pick->id, pick->token, false);
                }();
                // Only a pick that was taken ends the slice's Kiwi receiver.
                if (refusal.isEmpty()) {
                    if (SliceModel* target =
                            antennaTargetSliceForPan(m_radioModel, m_slice, m_panId)) {
                        emit flexRxAntennaSelected(target->sliceId());
                    }
                } else {
                    showStationAntennaRefusal(m_rxAntCmb, refusal);
                }
            }
            // The switch's echo, not the pick, decides what the combo shows.
            QMetaObject::invokeMethod(this, [this] { refreshAntennaCombo(); },
                                      Qt::QueuedConnection);
            return;
        }
        QString ant = m_rxAntCmb->itemData(index).toString();
        if (ant.isEmpty())
            ant = m_rxAntCmb->itemText(index);
        if (ant.isEmpty())
            return;
        const QString profileId = m_kiwiSdrManager
            ? m_kiwiSdrManager->profileIdForVirtualAntennaToken(ant)
            : QString();
        SliceModel* targetSlice =
            antennaTargetSliceForPan(m_radioModel, m_slice, m_panId);
        if (!profileId.isEmpty()) {
            if (targetSlice) {
                emit kiwiRxAntennaSelected(targetSlice->sliceId(), profileId);
            }
            updateLoopButtonVisibility();
            return;
        }
        // A radio port the radio never published (the invented ANT1/ANT2
        // placeholder, refreshAntennaCombo()) with no Kiwi receiver on offer:
        // refuse visibly and put the combo back, rather than moving the label
        // while nothing moves (AntennaChoiceGate.h).
        {
            const bool connected = m_radioModel && m_radioModel->isConnected();
            const bool published =
                (targetSlice && !targetSlice->rxAntennaList().isEmpty())
                || (m_radioModel && !m_radioModel->antennaList().isEmpty());
            const bool virtualAntennas = m_kiwiSdrManager
                && !m_kiwiSdrManager->virtualAntennaTokens().isEmpty();
            if (rxAntennaChoiceRefused(connected, published, virtualAntennas, false)) {
                emit antennaChoiceRefused(false);
                // Queued: this runs inside the combo's own index signal, and
                // the refresh clears and refills that combo.
                QMetaObject::invokeMethod(this, [this] { refreshAntennaCombo(); },
                                          Qt::QueuedConnection);
                return;
            }
        }
        const QPointer<SpectrumOverlayMenu> alive(this);
        const QPointer<RadioModel> radio(m_radioModel);
        if (!radio) { return; }
        const QPointer<PanadapterModel> pan(radio->panadapter(m_panId));
        const QPointer<SliceModel> originalSlice(targetSlice);
        const RadioControlSession session = radio->controlSession();
        if (targetSlice) {
            emit flexRxAntennaSelected(targetSlice->sliceId());
        }
        if (!alive || !radio || radio->controlSession() != session) { return; }
        const std::optional<PanControl> control = radio->backendCapabilities().panControl;
        if (!m_panId.isEmpty() && control && control->supports(PanControlField::ReceiveAntenna)) {
            // Flex assigns receive antenna on the panadapter.  SliceModel's
            // command targets a different object and was never equivalent.
            // The empty-id check is not decoration: a pan applet exists before
            // the radio hands back its id, and without it a click landing in
            // that window puts `display pan set  rxant=ANT1` — no id, double
            // space — on the wire. Same defect the clone path hit in #4881.
            radio->requestPanControl(pan,
                {PanControlField::ReceiveAntenna, ant});
        } else if (originalSlice && radio->slice(originalSlice->sliceId()) == originalSlice) {
            originalSlice->setRxAntenna(ant);
        }
        if (alive) { updateLoopButtonVisibility(); }
    });

    // Loop row — SmartSDR exposes this directly below RX ANT on models
    // with RX loop hardware (FLEX-6500 LoopA, FLEX-6700 LoopA/LoopB).
    const QString loopBtnStyle =
        "QPushButton { background: #1a2a3a; border: 1px solid #304050; "
        "border-radius: 2px; color: #c8d8e8; font-size: 10px; font-weight: bold; }"
        "QPushButton:checked { background: #0070c0; color: #ffffff; "
        "border: 1px solid #0090e0; }"
        "QPushButton:hover { border: 1px solid #0090e0; }";
    m_loopRow = new QWidget(m_antPanel);
    applyTransparentStyle(m_loopRow, QStringLiteral("loopRow"));
    auto* loopRow = new QHBoxLayout(m_loopRow);
    loopRow->setContentsMargins(0, 0, 0, 0);
    loopRow->setSpacing(4);
    auto* loopLabel = new QLabel("Loop:");
    panmenu::skin(loopLabel, kLabelStyle, panmenu::labelSheet(10, true));
    loopLabel->setFixedWidth(kLabelW);
    loopRow->addWidget(loopLabel);
    m_loopABtn = new QPushButton("LoopA");
    m_loopABtn->setCheckable(true);
    m_loopABtn->setMinimumHeight(22);
    panmenu::skin(m_loopABtn, loopBtnStyle, panmenu::keySheet(10));
    loopRow->addWidget(m_loopABtn, 1);
    m_loopBBtn = new QPushButton("LoopB");
    m_loopBBtn->setCheckable(true);
    m_loopBBtn->setMinimumHeight(22);
    panmenu::skin(m_loopBBtn, loopBtnStyle, panmenu::keySheet(10));
    loopRow->addWidget(m_loopBBtn, 1);
    vbox->addWidget(m_loopRow);

    connect(m_loopABtn, &QPushButton::toggled, this, [this](bool on) {
        if (m_updatingFromModel)
            return;
        if (on && !isLoopSelectableRxAntenna(currentRxAntennaToken())) {
            QSignalBlocker blocker(m_loopABtn);
            m_loopABtn->setChecked(false);
            return;
        }
        if (on && m_loopBBtn && m_loopBBtn->isChecked()) {
            QSignalBlocker blocker(m_loopBBtn);
            m_loopBBtn->setChecked(false);
            emit loopBToggled(false);
        }
        emit loopAToggled(on);
    });
    connect(m_loopBBtn, &QPushButton::toggled, this, [this](bool on) {
        if (m_updatingFromModel)
            return;
        if (on && !isLoopSelectableRxAntenna(currentRxAntennaToken())) {
            QSignalBlocker blocker(m_loopBBtn);
            m_loopBBtn->setChecked(false);
            return;
        }
        if (on && m_loopABtn && m_loopABtn->isChecked()) {
            QSignalBlocker blocker(m_loopABtn);
            m_loopABtn->setChecked(false);
            emit loopAToggled(false);
        }
        emit loopBToggled(on);
    });

    // RF Gain row
    auto* gainRow = new QHBoxLayout;
    gainRow->setSpacing(4);
    auto* gainLabel = new QLabel("RF Gain:");
    panmenu::skin(gainLabel, kLabelStyle, panmenu::labelSheet(10, true));
    gainLabel->setFixedWidth(kLabelW);
    gainRow->addWidget(gainLabel);
    m_rfGainSlider = new GuardedSlider(Qt::Horizontal);
    m_rfGainSlider->setObjectName(QStringLiteral("antennaRfGainSlider"));
    m_rfGainSlider->setAccessibleName(QStringLiteral("RF gain"));
    m_rfGainSlider->setRange(-8, 32);
    m_rfGainSlider->setSingleStep(8);
    m_rfGainSlider->setPageStep(8);
    m_rfGainSlider->setTickInterval(8);
    m_rfGainSlider->setTickPosition(QSlider::TicksBelow);
    panmenu::skinSlider(m_rfGainSlider);
    m_rfGainSlider->setToolTip("RF Gain: −8 to +32 dB (8 dB steps)\n"
                               "Step size is determined by radio hardware.");
    gainRow->addWidget(m_rfGainSlider, 1);
    m_rfGainLabel = new QLabel("0 dB");
    panmenu::skin(m_rfGainLabel, kLabelStyle, panmenu::labelSheet(10, true));
    m_rfGainLabel->setFixedWidth(36);
    m_rfGainLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    gainRow->addWidget(m_rfGainLabel);
    // Automatic receive gain, beside the slider it drives: when ticked the slider
    // becomes the ceiling and shows the effective gain read-only (see
    // applyAutoRfGainToSlider). Hidden until a backend offers IAutoRfGainControl.
    m_autoRfGainCheck = new QCheckBox(QStringLiteral("Auto"));
    m_autoRfGainCheck->setObjectName(QStringLiteral("antennaAutoRfGainCheck"));
    m_autoRfGainCheck->setAccessibleName(QStringLiteral("Automatic RF gain"));
    // Flat themes leave this box to the theme: its ancestors are scoped
    // `QWidget#name` (see applyTransparentStyle), so no label rule reaches it.
    panmenu::skin(m_autoRfGainCheck, {}, panmenu::checkSheet(10));
    m_autoRfGainCheck->setToolTip(autoRfGainHelpToolTip());
    m_autoRfGainCheck->setVisible(false);
    gainRow->addWidget(m_autoRfGainCheck);
    vbox->addLayout(gainRow);

    // THE VISIBILITY HALF OF RFC #5535, which the ruling made a condition of
    // shipping the loop above at all -- armed by default or not. Its own row
    // rather than squeezed
    // into gainRow: the line has to fit "Clipping hard  -6 dB" without
    // elliding, because a truncated warning is the failure this exists to
    // prevent. Hidden with the checkbox -- a family that cannot observe its
    // converter shows neither.
    m_frontEndIndicator = new FrontEndOverloadIndicator(this);
    m_frontEndIndicator->setObjectName(QStringLiteral("antennaFrontEndIndicator"));
    m_frontEndIndicator->setVisible(false);
    vbox->addWidget(m_frontEndIndicator);

    connect(m_autoRfGainCheck, &QCheckBox::toggled, this, [this](bool on) {
        if (m_updatingFromModel)
            return;
        applyAutoRfGainToSlider(on);
        emit autoRfGainChanged(on);
    });

    connect(m_rfGainSlider, &QSlider::valueChanged, this, [this](int v) {
        // Snap to nearest multiple of step size
        int step = m_rfGainSlider->singleStep();
        if (step < 1) step = 1;
        int snapped = qRound(static_cast<double>(v) / step) * step;
        if (snapped != v) {
            QSignalBlocker sb(m_rfGainSlider);
            m_rfGainSlider->setValue(snapped);
        }
        m_rfGainLabel->setText(QString("%1%2").arg(snapped).arg(m_rfGainUnitSuffix));
        // Only emit when the snapped value actually differs from the last
        // emitted one. Mouse drags within a single step fire valueChanged
        // with many unsnapped values that all round to the same snapped
        // value — without this guard we'd spam rfgain commands to the
        // radio on every drag tick (#1498).
        if (!m_updatingFromModel && snapped != m_lastEmittedRfGain) {
            m_lastEmittedRfGain = snapped;
            emit rfGainChanged(snapped);
            if ((!m_radioModel || m_panId.isEmpty()) && m_slice)
                m_slice->setRfGain(static_cast<float>(snapped));
        }
    });

    // Discrete front-end stages — the preamp and the attenuator, one row each,
    // in the same label + control shape as RX ANT and RF Gain above. Both rows
    // are hidden entirely on a radio that publishes no positions for them,
    // which is every family except Icom today.
    //
    // The BUTTON CARRIES ONLY THE POSITION ("P.AMP2", "20 dB", "OFF"); what
    // control it is belongs to the label. Putting both in the button gave
    // "PRE: P.AMP2" in a 56 px cell inside a fixed 180 px panel, which clipped
    // to "PRE: P.A" — a control naming a state the operator cannot read.
    const QString kFrontEndBtnStyle =
        "QPushButton { background: {{color.background.1}}; "
        "border: 1px solid {{color.background.2}}; border-radius: 3px; "
        "color: {{color.text.secondary}}; font-size: 11px; padding: 1px 4px; }"
        "QPushButton:enabled:hover { border-color: {{color.accent.bright}}; }"
        "QPushButton:disabled { color: {{color.text.disabled}}; }"
        "QPushButton:checked { background: {{color.accent.dim}}; "
        "border-color: {{color.accent.bright}}; color: {{color.text.primary}}; }";

    // CLICK ADVANCES ONE POSITION, and the button does not own the result: it
    // emits the request and repaints from whatever the radio reports back. A
    // checkable QPushButton would otherwise show the position the operator
    // asked for even when the radio refused it — which an IC-705 does for
    // P.AMP2 and for the attenuator above 50 MHz.
    const auto makeFrontEndRow = [&](const QString& labelText, const QString& objectName,
                                     const QString& a11yName,
                                     QPushButton** btnOut) -> QWidget* {
        auto* rowWidget = new QWidget;
        // Real container so each row can hide independently; kept transparent and
        // scoped to its own name (see applyTransparentStyle) so it paints no box.
        applyTransparentStyle(rowWidget, objectName + QStringLiteral("Row"));
        auto* row = new QHBoxLayout(rowWidget);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(4);
        auto* label = new QLabel(labelText);
        panmenu::skin(label, kLabelStyle, panmenu::labelSheet(10, true));
        label->setFixedWidth(kLabelW);
        row->addWidget(label);
        auto* btn = new QPushButton(QStringLiteral("OFF"));
        btn->setObjectName(objectName);
        btn->setAccessibleName(a11yName);
        btn->setCheckable(true);
        btn->setFixedHeight(22);
        panmenu::skin(btn, kFrontEndBtnStyle,
                      panmenu::keySheet(11, panmenu::Lit::Blue, QStringLiteral("1px 4px")));
        row->addWidget(btn, 1);
        rowWidget->setVisible(false);
        vbox->addWidget(rowWidget);
        *btnOut = btn;
        return rowWidget;
    };

    m_preampRow = makeFrontEndRow(QStringLiteral("Preamp:"),
                                  QStringLiteral("panPreampBtn"),
                                  tr("Receive preamp"), &m_preampBtn);
    m_attenuatorRow = makeFrontEndRow(QStringLiteral("Atten:"),
                                      QStringLiteral("panAttenuatorBtn"),
                                      tr("Receive attenuator"), &m_attenuatorBtn);

    // A click emits one step, then refreshFrontEndButtons() repaints from the
    // model; it is the sole owner of what the button shows. Some radios (IC-705)
    // never echo the new value, and the emit is synchronous, so nothing may
    // restore the pre-click state afterwards. A refused step is corrected by the
    // radio's next unsolicited report.
    const auto cycle = [this](const QStringList& labels, int current, auto&& emitStep) {
        if (labels.size() < 2)
            return;
        emitStep((current + 1) % labels.size());
        refreshFrontEndButtons();
    };
    connect(m_preampBtn, &QPushButton::clicked, this, [this, cycle] {
        cycle(m_preampLabels, m_preampStep,
              [this](int step) { emit preampStepChanged(step); });
    });
    connect(m_attenuatorBtn, &QPushButton::clicked, this, [this, cycle] {
        cycle(m_attenuatorLabels, m_attenuatorStep,
              [this](int step) { emit attenuatorStepChanged(step); });
    });

    // WNB row: toggle button + level slider
    auto* wnbRow = new QHBoxLayout;
    wnbRow->setSpacing(4);
    m_wnbBtn = new QPushButton("WNB");
    m_wnbBtn->setObjectName(QStringLiteral("panWnbBtn"));
    m_wnbBtn->setCheckable(true);
    m_wnbBtn->setFixedSize(48, 22);
    panmenu::skin(m_wnbBtn, primaryToggleButtonStyleTemplate(ToggleTribe::Success),
                  panmenu::keySheet(11, panmenu::Lit::Green));
    wnbRow->addWidget(m_wnbBtn);
    m_wnbSlider = new GuardedSlider(Qt::Horizontal);
    m_wnbSlider->setObjectName(QStringLiteral("panWnbLevel"));
    m_wnbSlider->setRange(0, 100);
    m_wnbSlider->setValue(50);
    panmenu::skinSlider(m_wnbSlider);
    wnbRow->addWidget(m_wnbSlider, 1);
    m_wnbLabel = new QLabel("50");
    panmenu::skin(m_wnbLabel, kLabelStyle, panmenu::labelSheet(10, true));
    m_wnbLabel->setFixedWidth(kValueW);
    m_wnbLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    wnbRow->addWidget(m_wnbLabel);
    // Wrapped in a container rather than added as a bare layout, so the whole
    // row can be hidden as one unit when the radio has no wideband noise
    // blanker. Hiding the button alone would strand its level slider.
    m_wnbRow = new QWidget;
    m_wnbRow->setObjectName(QStringLiteral("panWnbRow"));
    panmenu::skin(m_wnbRow, {}, QStringLiteral("QWidget#panWnbRow { background: transparent; }"));
    wnbRow->setContentsMargins(0, 0, 0, 0);
    m_wnbRow->setLayout(wnbRow);
    vbox->addWidget(m_wnbRow);

    connect(m_wnbBtn, &QPushButton::toggled, this, &SpectrumOverlayMenu::wnbToggled);
    connect(m_wnbSlider, &QSlider::valueChanged, this, [this](int v) {
        m_wnbLabel->setText(QString::number(v));
        emit wnbLevelChanged(v);
    });

    const QString sweepBtnStyle =
        "QPushButton { background: rgba(38, 34, 24, 235); "
        "border: 1px solid #705820; border-radius: 2px; "
        "color: #ffd070; font-size: 10px; font-weight: bold; padding: 1px 4px; }"
        "QPushButton:hover { background: rgba(120, 80, 20, 210); "
        "border: 1px solid #ffc040; color: #ffffff; }"
        "QPushButton:disabled { color: #706858; border-color: #403828; }";
    auto* sweepRow = new QHBoxLayout;
    sweepRow->setSpacing(4);
    m_swrStartBtn = new QPushButton("Start Sweep");
    markTxKeying(m_swrStartBtn);   // runs the sweep → keys TX (#3646)
    m_swrStartBtn->setMinimumHeight(22);
    panmenu::skin(m_swrStartBtn, sweepBtnStyle, panmenu::amberKeySheet(10));
    m_swrClearBtn = new QPushButton("Clear Sweep");
    m_swrClearBtn->setMinimumHeight(22);
    panmenu::skin(m_swrClearBtn, sweepBtnStyle, panmenu::amberKeySheet(10));
    sweepRow->addWidget(m_swrStartBtn, 1);
    sweepRow->addWidget(m_swrClearBtn, 1);
    vbox->addLayout(sweepRow);

    m_swrSaveBtn = new QPushButton("Save CSV");
    m_swrSaveBtn->setMinimumHeight(22);
    panmenu::skin(m_swrSaveBtn, sweepBtnStyle, panmenu::amberKeySheet(10));
    vbox->addWidget(m_swrSaveBtn);

    // Optional manual sweep range. Off by default → full-band sweep (unchanged
    // behaviour). When ticked, the From/To fields bound the sweep so operators
    // can confine it to their licence sub-band or a slice of interest. The
    // values are clamped to the in-region band edges receiver-side, so this can
    // only ever narrow the sweep. (#2241)
    m_swrRangeCheck = new QCheckBox("Limit range");
    panmenu::skin(m_swrRangeCheck,
        "QCheckBox { color: #ffd070; font-size: 10px; font-weight: bold; }",
        panmenu::checkSheet(10, true));
    vbox->addWidget(m_swrRangeCheck);

    auto* rangeRow = new QHBoxLayout;
    rangeRow->setSpacing(4);
    const QString spinStyle =
        "QDoubleSpinBox { background: rgba(38, 34, 24, 235); "
        "border: 1px solid #705820; border-radius: 2px; "
        "color: #ffd070; font-size: 10px; padding: 0 2px; }"
        "QDoubleSpinBox:disabled { color: #706858; border-color: #403828; }";
    auto makeFreqSpin = [&]() {
        auto* spin = new QDoubleSpinBox;
        spin->setRange(0.0, 60.0);
        spin->setDecimals(3);
        spin->setSingleStep(0.001);
        spin->setSuffix(" MHz");
        panmenu::skin(spin, spinStyle, panmenu::amberFieldSheet(10));
        spin->setEnabled(false);
        return spin;
    };
    const QString freqRangeLabelStyle = "QLabel { color: #b0a080; font-size: 10px; }";
    auto* fromLabel = new QLabel("From");
    panmenu::skin(fromLabel, freqRangeLabelStyle, panmenu::amberLabelSheet(10));
    auto* toLabel = new QLabel("To");
    panmenu::skin(toLabel, freqRangeLabelStyle, panmenu::amberLabelSheet(10));
    m_swrLowSpin = makeFreqSpin();
    m_swrHighSpin = makeFreqSpin();
    rangeRow->addWidget(fromLabel);
    rangeRow->addWidget(m_swrLowSpin, 1);
    rangeRow->addWidget(toLabel);
    rangeRow->addWidget(m_swrHighSpin, 1);
    vbox->addLayout(rangeRow);

    // Seed the From/To fields with the current band's edges so they start at a
    // sensible in-band range the operator can narrow.
    auto seedSwrRangeFromBand = [this]() {
        if (!m_slice)
            return;
        const QString band = BandSettings::bandForFrequency(m_slice->frequency());
        const BandDef& def = BandSettings::bandDef(band);
        if (def.lowMhz <= 0.0 || def.highMhz <= def.lowMhz)
            return;
        m_swrLowSpin->setValue(def.lowMhz);
        m_swrHighSpin->setValue(def.highMhz);
    };
    connect(m_swrRangeCheck, &QCheckBox::toggled, this,
            [this, seedSwrRangeFromBand](bool on) {
        m_swrLowSpin->setEnabled(on);
        m_swrHighSpin->setEnabled(on);
        if (!on || !m_slice)
            return;
        // (Re)seed when the fields are empty or no longer lie within the active
        // band — e.g. the operator changed band since the last seed — so the
        // range always opens from a sensible in-band starting point. A range
        // the operator narrowed *within* the current band is preserved.
        const QString band = BandSettings::bandForFrequency(m_slice->frequency());
        const BandDef& def = BandSettings::bandDef(band);
        const bool empty = m_swrLowSpin->value() <= 0.0 || m_swrHighSpin->value() <= 0.0;
        const bool inBand = def.lowMhz > 0.0
            && m_swrLowSpin->value() >= def.lowMhz
            && m_swrHighSpin->value() <= def.highMhz;
        if (empty || !inBand)
            seedSwrRangeFromBand();
    });

    connect(m_swrStartBtn, &QPushButton::clicked, this, [this]() {
        const int sliceId = m_slice ? m_slice->sliceId() : -1;
        const bool limit = m_swrRangeCheck->isChecked();
        const double low = limit ? m_swrLowSpin->value() : 0.0;
        const double high = limit ? m_swrHighSpin->value() : 0.0;
        hideAllSubPanels();
        emit swrSweepStartRequested(sliceId, 1, low, high);
    });
    connect(m_swrClearBtn, &QPushButton::clicked, this, [this]() {
        hideAllSubPanels();
        emit swrSweepClearRequested();
    });
    connect(m_swrSaveBtn, &QPushButton::clicked, this, [this]() {
        hideAllSubPanels();
        emit swrSweepSaveCsvRequested();
    });

    // ANT panel tooltips
    m_rxAntCmb->setToolTip("Select the receive antenna port for this panadapter.");
    m_loopABtn->setToolTip("Toggle the LoopA receive loop/preselector path for this panadapter.");
    m_loopBBtn->setToolTip("Toggle the LoopB receive loop/preselector path for this panadapter.");
    m_rfGainSlider->setToolTip("Adjusts receiver IF gain. Lower values reduce strong-signal overload.");
    setWnbAvailability(true, true);
    m_swrStartBtn->setToolTip("Run a low-power tune sweep across the current TX band and plot SWR on the panadapter.");
    m_swrClearBtn->setToolTip("Clear the displayed SWR sweep trace.");
    m_swrSaveBtn->setToolTip("Export the most recent SWR sweep (frequency + SWR) to a CSV file.");
    m_swrRangeCheck->setToolTip("Limit the sweep to a manual frequency range instead of the whole band. Clamped to your in-region band edges.");
    m_swrLowSpin->setToolTip("Sweep start frequency (clamped to the band).");
    m_swrHighSpin->setToolTip("Sweep stop frequency (clamped to the band).");

    m_antPanel->setFixedWidth(180);
    updateLoopButtonVisibility();
    m_antPanel->adjustSize();
}

void SpectrumOverlayMenu::setAntennaList(const QStringList& ants)
{
    m_antList = ants;
    refreshAntennaCombo();
}

void SpectrumOverlayMenu::setKiwiSdrManager(KiwiSdrManager* manager)
{
    if (m_kiwiSdrManager) {
        disconnect(m_kiwiSdrManager, nullptr, this, nullptr);
    }
    m_kiwiSdrManager = manager;
    if (m_kiwiSdrManager) {
        connect(m_kiwiSdrManager, &KiwiSdrManager::profilesChanged,
                this, &SpectrumOverlayMenu::refreshAntennaCombo);
        connect(m_kiwiSdrManager, &KiwiSdrManager::sliceAssignmentChanged,
                this, [this](int sliceId, const QString&) {
            if (!m_slice || m_slice->sliceId() == sliceId) {
                refreshAntennaCombo();
            }
        });
    }
    refreshAntennaCombo();
}

void SpectrumOverlayMenu::setPanId(const QString& id)
{
    if (m_panId == id)
        return;
    m_panId = id;
    wirePanadapterRxAntenna();
    refreshAntennaCombo();
}

void SpectrumOverlayMenu::setPanSlotIndex(int idx)
{
    if (m_panSlotIndex == idx) {
        return;
    }
    m_panSlotIndex = idx;

    // Restore this slot's saved collapsed/expanded state (client-side UI
    // preference — same per-slot persistence pattern as VfoWidget's
    // SliceFlagCollapsed_<sliceId>, keyed here by the client-assigned pan
    // slot rather than a radio-side id).
    if (m_panSlotIndex < 0) {
        return;
    }
    const bool savedExpanded =
        DisplaySettings::panMenuExpanded(m_panSlotIndex);
    if (savedExpanded != m_expanded) {
        m_expanded = savedExpanded;
        if (!m_expanded) {
            hideAllSubPanels();
        }
        updateLayout();
    }
}

void SpectrumOverlayMenu::setRadioModel(RadioModel* model)
{
    if (m_radioModel) {
        disconnect(m_radioModel, &RadioModel::antennaAliasesChanged,
                   this, &SpectrumOverlayMenu::refreshAntennaCombo);
        disconnect(m_radioModel, &RadioModel::panNoiseFloorRangeAvailabilityChanged,
                   this, &SpectrumOverlayMenu::syncNoiseFloorRange);
        disconnect(m_radioModel, &RadioModel::stationAntennasChanged,
                   this, &SpectrumOverlayMenu::refreshAntennaCombo);
    }
    if (m_panRxAntennaConnection) {
        disconnect(m_panRxAntennaConnection);
        m_panRxAntennaConnection = {};
    }
    if (m_panLoopConnection) {
        disconnect(m_panLoopConnection);
        m_panLoopConnection = {};
    }
    m_panadapter = nullptr;
    m_radioModel = model;
    if (m_radioModel) {
        connect(m_radioModel, &RadioModel::antennaAliasesChanged,
                this, &SpectrumOverlayMenu::refreshAntennaCombo);
        connect(m_radioModel, &RadioModel::panNoiseFloorRangeAvailabilityChanged,
                this, &SpectrumOverlayMenu::syncNoiseFloorRange);
        connect(m_radioModel, &RadioModel::stationAntennasChanged,
                this, &SpectrumOverlayMenu::refreshAntennaCombo);
    }
    wirePanadapterRxAntenna();
    refreshAntennaCombo();
}

void SpectrumOverlayMenu::wirePanadapterRxAntenna()
{
    if (m_panRxAntennaConnection) {
        disconnect(m_panRxAntennaConnection);
        m_panRxAntennaConnection = {};
    }
    if (m_panLoopConnection) {
        disconnect(m_panLoopConnection);
        m_panLoopConnection = {};
    }
    if (m_panNoiseFloorRangeConnection) {
        disconnect(m_panNoiseFloorRangeConnection);
        m_panNoiseFloorRangeConnection = {};
    }
    m_panadapter = nullptr;
    syncNoiseFloorRange();

    if (!m_radioModel || m_panId.isEmpty())
        return;

    m_panadapter = m_radioModel->panadapter(m_panId);
    if (!m_panadapter)
        return;

    m_panNoiseFloorRangeConnection =
        connect(m_panadapter, &PanadapterModel::noiseFloorRangeChanged,
                this, &SpectrumOverlayMenu::syncNoiseFloorRange);
    syncNoiseFloorRange();

    m_panRxAntennaConnection =
        connect(m_panadapter, &PanadapterModel::rxAntennaChanged,
                this, [this](const QString& ant) {
        m_updatingFromModel = true;
        setRxAntennaComboToken(ant);
        m_updatingFromModel = false;
        updateLoopButtonVisibility();
    });
    m_panLoopConnection =
        connect(m_panadapter, &PanadapterModel::loopChanged,
                this, &SpectrumOverlayMenu::setLoopState);
    setLoopState(m_panadapter->loopA(), m_panadapter->loopB());
}

void SpectrumOverlayMenu::syncNoiseFloorRange()
{
    if (!m_floorRangeSlider) {
        return;
    }
    const std::optional<double> db = m_panadapter ? m_panadapter->noiseFloorRange()
                                                   : std::nullopt;
    QString reason = m_radioModel ? m_radioModel->panNoiseFloorRangeUnavailableReason()
                                  : tr("Connect to a radio to use Noise Floor Range.");
    if (reason.isEmpty() && !db) {
        reason = tr("Waiting for the radio to report this panadapter's noise floor range.");
    }
    if (db) {
        const QSignalBlocker blocker(m_floorRangeSlider);
        m_floorRangeSlider->setValue(qRound(*db / kNoiseFloorRangeStepDb));
        m_floorRangeLabel->setText(QString::number(*db, 'f', 1));
    } else {
        m_floorRangeLabel->setText(QStringLiteral("-"));
    }
    m_floorRangeSlider->setEnabled(reason.isEmpty());
    const QString description = reason.isEmpty()
        ? tr("How far the measured noise floor may move, in dB, before the radio "
             "repositions this panadapter. A larger range steadies the display at "
             "high zoom. Applies while FFT Floor is on Auto.")
        : reason;
    m_floorRangeSlider->setToolTip(description);
    m_floorRangeSlider->setAccessibleDescription(description);
}

void SpectrumOverlayMenu::requestNoiseFloorRange()
{
    if (!m_radioModel || !m_panadapter || !m_floorRangeSlider) {
        return;
    }
    const double db = m_floorRangeSlider->value() * kNoiseFloorRangeStepDb;
    if (m_panadapter->noiseFloorRange() == db) {
        return;
    }
    if (m_radioModel->requestPanControl(m_panadapter, {PanControlField::NoiseFloorRange, db})
        != ReceiveDispatch::Dispatched) {
        syncNoiseFloorRange();   // refused: show the radio's value again
    }
}

QString SpectrumOverlayMenu::currentRxAntennaToken() const
{
    SliceModel* targetSlice =
        antennaTargetSliceForPan(m_radioModel, m_slice, m_panId);
    if (m_kiwiSdrManager && targetSlice) {
        const QString profileId =
            m_kiwiSdrManager->assignedProfileForSlice(targetSlice->sliceId());
        if (!profileId.isEmpty()) {
            return m_kiwiSdrManager->virtualAntennaToken(profileId);
        }
    }
    if (m_panadapter && !m_panadapter->rxAntenna().isEmpty())
        return m_panadapter->rxAntenna();
    if (targetSlice)
        return targetSlice->rxAntenna();
    return m_rxAntCmb ? m_rxAntCmb->currentData().toString() : QString();
}

// The combo key of the first station device that reports an RX position.
static QString reportedStationRxKey(const QVector<StationAntennaView>& stations)
{
    const auto reported = std::find_if(stations.cbegin(), stations.cend(),
        [](const StationAntennaView& view) { return !view.rxCurrent.isEmpty(); });
    return reported == stations.cend() ? QString()
        : stationAntennaComboKey(reported->id, reported->rxCurrent);
}

void SpectrumOverlayMenu::refreshAntennaCombo()
{
    if (!m_rxAntCmb)
        return;
    // Not under an open list (the switch's state changes often), nor inside
    // the combo's own index signal: remembered, and replayed when the list
    // closes (eventFilter) or by the pick's queued refresh.
    if (m_rxAntennaPickInProgress || (m_rxAntCmb->view() && m_rxAntCmb->view()->isVisible())) {
        m_antennaComboRefreshPending = true;
        return;
    }
    m_antennaComboRefreshPending = false;
    QString cur = currentRxAntennaToken();
    QStringList options;
    auto append = [&options](const QString& token) {
        if (!token.isEmpty() && !options.contains(token)) {
            options.append(token);
        }
    };

    SliceModel* targetSlice =
        antennaTargetSliceForPan(m_radioModel, m_slice, m_panId);
    const QVector<StationAntennaView> stations =
        m_radioModel ? m_radioModel->stationAntennaViews() : QVector<StationAntennaView>{};
    const bool published = (targetSlice && !targetSlice->rxAntennaList().isEmpty())
        || (m_radioModel && !m_radioModel->antennaList().isEmpty());
    // A station switch with no radio port beside it is the whole list.
    const bool stationOnly = !stations.isEmpty() && !published;
    const bool kiwiShown = m_kiwiSdrManager
        && !m_kiwiSdrManager->profileIdForVirtualAntennaToken(cur).isEmpty();
    if (!stationOnly) {
        if (targetSlice) {
            for (const QString& token : targetSlice->rxAntennaList()) {
                append(token);
            }
        }
        const bool publishedReceiveOnly = targetSlice && !targetSlice->rxAntennaList().isEmpty()
            && m_radioModel && m_radioModel->isConnected()
            && !m_radioModel->backendCapabilities().canTransmit;
        if (!publishedReceiveOnly) {
            for (const QString& token : m_antList) {
                append(token);
            }
            if (m_radioModel) {
                for (const QString& token : m_radioModel->rxAntennaMenuTokens()) {
                    append(token);
                }
            }
            append(cur);
            if (options.isEmpty()) {
                append(QStringLiteral("ANT1"));
                append(QStringLiteral("ANT2"));
            }
        }
        // At most one radio RX port (the HL2's "ANT"): that port is always in
        // use, so the switch's position is the current row, as in the RX ANT
        // field (stationAntennaField). Nothing reported keeps the radio's.
        if (!kiwiShown && targetSlice && m_radioModel
            && radioAntennaCount(*m_radioModel, *targetSlice, false) <= 1) {
            const QString key = reportedStationRxKey(stations);
            if (!key.isEmpty()) {
                cur = key;
            }
        }
    } else if (!kiwiShown) {
        cur = reportedStationRxKey(stations);
    }
    if (m_kiwiSdrManager) {
        for (const QString& token : m_kiwiSdrManager->virtualAntennaTokens()) {
            append(token);
        }
    }
    QSignalBlocker sb(m_rxAntCmb);
    m_rxAntCmb->clear();
    for (const QString& ant : options) {
        m_rxAntCmb->addItem(antennaComboLabel(ant, options), ant);
    }
    // A combo has no submenu: each device is a disabled heading row titled as
    // a station switch, its ports indented under it. A port that cannot be
    // picked now is disabled with its reason, and so is every port of a
    // device that cannot be used at all.
    auto* items = qobject_cast<QStandardItemModel*>(m_rxAntCmb->model());
    for (const StationAntennaView& view : stations) {
        if (view.rx.isEmpty() && view.unavailable.isEmpty()) {
            continue;
        }
        m_rxAntCmb->addItem(stationAntennaMenuTitle(view.heading));
        int row = m_rxAntCmb->count() - 1;
        m_rxAntCmb->setItemData(row,
            stationAntennaToolTip(view.unavailable.isEmpty() ? view.note : view.unavailable),
            Qt::ToolTipRole);
        if (items) {
            items->item(row)->setEnabled(false);
        }
        for (const StationAntennaChoice& choice : view.rx) {
            const bool enabled = choice.enabled && view.unavailable.isEmpty();
            m_rxAntCmb->addItem(QStringLiteral("  ") + choice.label,
                                stationAntennaComboKey(view.id, choice.token));
            row = m_rxAntCmb->count() - 1;
            m_rxAntCmb->setItemData(row, stationAntennaActionData(view.id, choice.token),
                                    kStationAntennaRole);
            m_rxAntCmb->setItemData(row,
                stationAntennaToolTip(enabled ? choice.hint
                        : !view.unavailable.isEmpty() ? view.unavailable : choice.reason),
                Qt::ToolTipRole);
            if (items && !enabled) {
                items->item(row)->setEnabled(false);
            }
        }
    }
    setRxAntennaComboToken(cur);
    updateLoopButtonVisibility();
}

void SpectrumOverlayMenu::setRxAntennaComboToken(const QString& token)
{
    if (!m_rxAntCmb)
        return;
    for (int i = 0; i < m_rxAntCmb->count(); ++i) {
        if (m_rxAntCmb->itemData(i).toString() == token) {
            m_rxAntCmb->setCurrentIndex(i);
            updateLoopButtonVisibility();
            return;
        }
    }
    updateLoopButtonVisibility();
}

QString SpectrumOverlayMenu::antennaComboLabel(const QString& token,
                                               const QStringList& options) const
{
    if (m_kiwiSdrManager) {
        const QString profileId =
            m_kiwiSdrManager->profileIdForVirtualAntennaToken(token);
        if (!profileId.isEmpty()) {
            return m_kiwiSdrManager->displayName(profileId);
        }
    }
    if (!m_radioModel) {
        return token;
    }
    return m_radioModel->antennaDisplayName(
        token, m_radioModel->antennaAliasNeedsDisambiguation(token, options));
}

void SpectrumOverlayMenu::setSlice(SliceModel* slice)
{
    if (m_slice)
        m_slice->disconnect(this);
    m_slice = slice;
    m_lastHighlightedBand.clear();
    refreshAntennaCombo();
    updateActiveBandHighlight();
    if (!m_slice) return;

    connect(m_slice, &SliceModel::frequencyChanged, this, [this](double /*freqMhz*/) {
        updateActiveBandHighlight();
    });

    connect(m_slice, &SliceModel::rxAntennaChanged, this, [this](const QString& ant) {
        if (m_panadapter && !m_panadapter->rxAntenna().isEmpty())
            return;
        // A station switch may own the current row: let the refresh decide.
        if (m_radioModel && !m_radioModel->stationAntennaViews().isEmpty()) {
            refreshAntennaCombo();
            return;
        }
        m_updatingFromModel = true;
        setRxAntennaComboToken(ant);
        m_updatingFromModel = false;
        updateLoopButtonVisibility();
    });

    connect(m_slice, &SliceModel::rfGainChanged, this, [this](float gain) {
        if (m_panadapter)
            return;
        m_updatingFromModel = true;
        QSignalBlocker sb(m_rfGainSlider);
        m_rfGainSlider->setValue(static_cast<int>(gain));
        m_rfGainLabel->setText(
            QString("%1%2").arg(static_cast<int>(gain)).arg(m_rfGainUnitSuffix));
        m_updatingFromModel = false;
    });

    // DSP toggle/level wiring lived here when the overlay carried a DSP
    // sub-panel.  Slice DSP now lives on VfoWidget (radio-side) and the
    // AetherDSP applet (client-side) — those widgets own their own slice
    // bindings.

    syncAntPanel();
    syncDaxPanel();
}

void SpectrumOverlayMenu::setBandPlanManager(BandPlanManager* manager)
{
    if (m_bandPlanManager == manager) {
        return;
    }
    if (m_bandPlanManager) {
        disconnect(m_bandPlanManager, nullptr, this, nullptr);
    }
    m_bandPlanManager = manager;
    if (m_bandPlanManager) {
        connect(m_bandPlanManager, &BandPlanManager::planChanged,
                this, [this]() {
            m_lastHighlightedBand.clear();
            updateActiveBandHighlight();
        });
    }
    m_lastHighlightedBand.clear();
    updateActiveBandHighlight();
}

void SpectrumOverlayMenu::syncAntPanel()
{
    if (!m_slice && !m_panadapter) return;
    m_updatingFromModel = true;
    setRxAntennaComboToken(currentRxAntennaToken());
    const int gain = m_panadapter ? m_panadapter->rfGain()
                                  : static_cast<int>(m_slice->rfGain());
    {
        QSignalBlocker sb(m_rfGainSlider);
        m_rfGainSlider->setValue(gain);
    }
    // THE UNIT, not a hardcoded " dB". This is the site that undid the other
    // three: setRfGainRange had already published "%" and setRfGain had
    // rendered it, and then syncAntPanel — which runs on every antenna and
    // slice sync — repainted the same number with a decibel suffix the radio
    // never claimed.
    m_rfGainLabel->setText(QString("%1%2").arg(gain).arg(m_rfGainUnitSuffix));
    m_updatingFromModel = false;
    updateLoopButtonVisibility();
}

// ── DAX sub-panel ─────────────────────────────────────────────────────────────

void SpectrumOverlayMenu::buildDaxPanel()
{
    m_daxPanel = new panmenu::GlassPanel(parentWidget());
    applyPanelStyle(m_daxPanel, QStringLiteral("daxPanel"));
    m_daxPanel->hide();

    auto* vb = new QVBoxLayout(m_daxPanel);
    vb->setContentsMargins(6, 6, 6, 6);
    vb->setSpacing(4);

    auto* iqRow = new QHBoxLayout;
    iqRow->setSpacing(4);
    auto* iqLbl = new QLabel("IQ Ch");
    panmenu::skin(iqLbl, kLabelStyle, panmenu::labelSheet(10, true));
    iqRow->addWidget(iqLbl);
    m_daxIqCmb = new GuardedComboBox;
    m_daxIqCmb->setObjectName(QStringLiteral("panDaxIqChannel"));
    m_daxIqCmb->addItems({"None", "1", "2", "3", "4"});
    panmenu::skinCombo(m_daxIqCmb);
    iqRow->addWidget(m_daxIqCmb, 1);
    vb->addLayout(iqRow);

    connect(m_daxIqCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
        if (!m_updatingFromModel)
            emit daxIqChannelChanged(idx);
    });

    // WFM software demodulator toggle. WFM demodulates this pan's DAX IQ stream
    // on the PC (mode-independent, raw IQ) for the menu's slice — so it lives
    // here, right below the IQ-channel selector it depends on. (#3853)
    m_wfmBtn = new QPushButton("WFM");
    m_wfmBtn->setCheckable(true);
    m_wfmBtn->setToolTip(
        tr("Software FM demodulator (DAX IQ → Hi-Fi Cable). Demodulates this "
           "pan's DAX IQ stream for the active slice; mode-independent."));
    panmenu::skin(m_wfmBtn,
        "QPushButton { background: #444; color: #ccc; border: 1px solid #666;"
        " border-radius: 3px; font-size: 11px; font-weight: bold; padding: 2px 8px; }"
        "QPushButton:checked { background: #2a7; color: #fff; border-color: #2a7; }"
        "QPushButton:hover { background: #555; }",
        panmenu::keySheet(11, panmenu::Lit::Green, QStringLiteral("2px 8px")));
    connect(m_wfmBtn, &QPushButton::toggled, this, [this](bool on) {
        if (m_updatingFromModel) return;
        if (!m_slice) {
            // No slice to demod — un-stick the toggle without emitting.
            QSignalBlocker sb(m_wfmBtn);
            m_wfmBtn->setChecked(false);
            return;
        }
        emit wfmToggleRequested(on, m_slice->sliceId());
    });
    vb->addWidget(m_wfmBtn);

    m_daxPanel->setFixedWidth(140);
    m_daxPanel->adjustSize();
}

void SpectrumOverlayMenu::setWfmActive(bool on, int sliceId)
{
    if (!m_wfmBtn || !m_slice || m_slice->sliceId() != sliceId) return;
    QSignalBlocker sb(m_wfmBtn);
    m_wfmBtn->setChecked(on);
}

void SpectrumOverlayMenu::syncDaxPanel()
{
    // DAX IQ combo is synced via syncDaxIqChannel() from PanadapterModel.
    // Regular DAX channel is managed by the VFO widget.
}

void SpectrumOverlayMenu::syncDaxIqChannel(int channel)
{
    if (!m_daxIqCmb) return;
    QSignalBlocker sb(m_daxIqCmb);
    int idx = qBound(0, channel, m_daxIqCmb->count() - 1);
    m_daxIqCmb->setCurrentIndex(idx);
}

void SpectrumOverlayMenu::toggleDaxPanel()
{
    bool wasVisible = m_daxPanelVisible;
    hideAllSubPanels();
    if (!wasVisible) {
        syncDaxPanel();
        m_daxPanelVisible = true;
        int btnCenterY = m_menuBtns[kBtnDax]->y() + m_menuBtns[kBtnDax]->height() / 2;
        int panelY = y() + btnCenterY - m_daxPanel->sizeHint().height() / 2;
        m_daxPanel->move(x() + width(), std::max(m_topLimit, panelY));
        m_daxPanel->raise();
        m_daxPanel->show();
        panmenu::skin(m_menuBtns[kBtnDax], kMenuBtnActive, panmenu::openKeySheet(11));
    }
}

void SpectrumOverlayMenu::buildMemoryPanel()
{
    m_memoryPanel = new MemoryBrowsePanel(parentWidget());
    // Not styled through applyPanelStyle(), so it sets the same boundary.
    m_memoryPanel->setAttribute(Qt::WA_NoMousePropagation);
    m_memoryPanel->hide();
    connect(m_memoryPanel, &MemoryBrowsePanel::memoryActivated, this,
            [this](int memoryIndex) {
        hideAllSubPanels();
        emit memoryActivated(memoryIndex, m_panId);
    });
    connect(m_memoryPanel, &MemoryBrowsePanel::quickAddRequested, this, [this]() {
        hideAllSubPanels();
        emit quickAddMemoryRequested(m_panId);
    });
}

void SpectrumOverlayMenu::toggleMemoryPanel()
{
    const bool wasVisible = m_memoryPanelVisible;
    hideAllSubPanels();
    if (!wasVisible && m_memoryPanel) {
        m_memoryPanelVisible = true;
        layoutMemoryPanel();
        m_memoryPanel->raise();
        m_memoryPanel->show();
        panmenu::skin(m_menuBtns[kBtnMemoryBrowse], kMenuBtnActive, panmenu::openKeySheet(11));
        m_memoryPanel->focusClosestToFrequency(m_slice ? m_slice->frequency() : -1.0);
    }
}

void SpectrumOverlayMenu::layoutMemoryPanel()
{
    if (!m_memoryPanel) {
        return;
    }

    constexpr int kPreferredHeight = 460;
    const QWidget* host = m_memoryPanel->parentWidget();
    const int hostHeight = host ? host->height() : m_topLimit + kPreferredHeight;
    const int panelHeight = std::min(kPreferredHeight, std::max(0, hostHeight - m_topLimit));
    // Pin only the current available height so layout minimum hints cannot
    // expand the table beyond the host and hide its scrollbar.
    m_memoryPanel->setFixedHeight(panelHeight);
    const int panelY = std::clamp(y(), m_topLimit,
                                 std::max(m_topLimit, hostHeight - panelHeight));
    m_memoryPanel->move(x() + width(), panelY);
}

// ── Sub-panel toggle helpers ──────────────────────────────────────────────────

void SpectrumOverlayMenu::hideAllSubPanels()
{
    m_bandPanelVisible = false;
    if (m_bandPanel) m_bandPanel->hide();
    m_xvtrPanelVisible = false;
    if (m_xvtrPanel) m_xvtrPanel->hide();
    m_antPanelVisible = false;
    if (m_antPanel) m_antPanel->hide();
    m_daxPanelVisible = false;
    if (m_daxPanel) m_daxPanel->hide();
    m_displayPanelVisible = false;
    if (m_displayPanel) m_displayPanel->hide();
    m_memoryPanelVisible = false;
    if (m_memoryPanel) m_memoryPanel->hide();
    for (int idx : {kBtnBand, kBtnAnt, kBtnDisplay,
                    kBtnMemoryBrowse, kBtnDax}) {
        if (idx >= 0 && idx < m_menuBtns.size())
            panmenu::skin(m_menuBtns[idx], kMenuBtnNormal, panmenu::keySheet(11));
    }
}

void SpectrumOverlayMenu::showBandPanelAt(const QPoint& pos)
{
    if (!m_bandPanel)
        return;

    updateActiveBandHighlight();
    m_bandPanelVisible = true;
    m_bandPanel->move(pos);
    m_bandPanel->raise();
    m_bandPanel->show();
    panmenu::skin(m_menuBtns[kBtnBand], kMenuBtnActive, panmenu::openKeySheet(11));
}

void SpectrumOverlayMenu::toggleBandPanel()
{
    const bool wasVisible = m_bandPanel && m_bandPanel->isVisible();
    hideAllSubPanels();
    if (!wasVisible)
        showBandPanelAt(QPoint(x() + width(), y()));
}

void SpectrumOverlayMenu::toggleAntPanel()
{
    bool wasVisible = m_antPanelVisible;
    hideAllSubPanels();
    if (!wasVisible) {
        syncAntPanel();
        m_antPanelVisible = true;
        int antBtnCenterY = m_menuBtns[kBtnAnt]->y() + m_menuBtns[kBtnAnt]->height() / 2;
        int panelY = y() + antBtnCenterY - m_antPanel->sizeHint().height() / 2;
        m_antPanel->move(x() + width(), std::max(m_topLimit, panelY));
        m_antPanel->raise();
        m_antPanel->show();
        panmenu::skin(m_menuBtns[kBtnAnt], kMenuBtnActive, panmenu::openKeySheet(11));
    }
}

// ── Main menu toggle and layout ───────────────────────────────────────────────

void SpectrumOverlayMenu::toggle()
{
    m_expanded = !m_expanded;
    if (!m_expanded)
        hideAllSubPanels();
    updateLayout();

    // Persist per-slot so each panadapter remembers its own collapsed state
    // across restarts (see setPanSlotIndex()).
    if (m_panSlotIndex >= 0) {
        DisplaySettings::setPanMenuExpanded(m_panSlotIndex, m_expanded);
    }
}

void SpectrumOverlayMenu::updateLayout()
{
    constexpr int pad = 2;
    constexpr int gap = 2;

    m_toggleBtn->setText(m_expanded ? QStringLiteral("\u2190") : QStringLiteral("\u2192"));
    m_toggleBtn->move(pad, pad);

    int y = pad + BTN_H + gap;
    int shownBtns = 0;
    for (int idx = 0; idx < m_menuBtns.size(); ++idx) {
        auto* btn = m_menuBtns[idx];
        // A button the radio cannot back stays hidden even when expanded, and
        // the ones below it close the gap — a blank slot would read as a
        // rendering fault rather than an absent feature.
        //
        // EVERY capability-hidden button has to be named here. This loop runs
        // on every expand/collapse and sets each button's visibility outright,
        // so a hide applied anywhere else is undone by the next toggle — which
        // is how the DAX button (hidden by setDaxStreamsAvailable() on a radio
        // with no DAX plane) came back on a Hermes-Lite 2 the first time the
        // operator collapsed and reopened the menu, offering WFM on a stream
        // nothing feeds.
        const bool available =
            (idx == kBtnAddTnf) ? m_notchesSupported
            : (idx == kBtnDax)  ? m_daxStreamsAvailable
                                : true;
        btn->setVisible(m_expanded && available);
        if (m_expanded && available) {
            btn->move(pad, y);
            y += BTN_H + gap;
            ++shownBtns;
        }
    }

    int totalH = m_expanded ? (pad + BTN_H + gap + shownBtns * (BTN_H + gap))
                            : (pad + BTN_H + pad);
    setFixedSize(pad + BTN_W + pad, totalH);
}

// ── Display sub-panel ─────────────────────────────────────────────────────────

void SpectrumOverlayMenu::buildDisplayPanel()
{
    m_displayPanel = new panmenu::GlassPanel(parentWidget());
    applyPanelStyle(m_displayPanel, QStringLiteral("displayPanel"));
    m_displayPanel->hide();

    // #3969: the panel's ~24 rows exceed a short window's height, so the grid
    // lives on a content widget inside a scroll area (same pattern as
    // RadioSetupDialog::wrapTabInScrollArea) and toggleDisplayPanel() clamps
    // the shown height. The scroll area, its viewport and the content widget
    // each declare themselves transparent so the panel's own background shows
    // through the scroll machinery — a QScrollArea viewport otherwise fills
    // itself with the palette's base colour and hides it.
    auto* panelLayout = new QVBoxLayout(m_displayPanel);
    panelLayout->setContentsMargins(1, 1, 1, 1);  // keep the 1px panel border visible
    m_displayScroll = new QScrollArea;
    applyTransparentStyle(m_displayScroll, QStringLiteral("displayPanelScroll"));
    m_displayScroll->verticalScrollBar()->setObjectName(
        QStringLiteral("displayPanelScrollBar"));
    panmenu::skin(m_displayScroll->verticalScrollBar(), {}, panmenu::scrollBarSheet());
    m_displayScroll->setWidgetResizable(true);
    m_displayScroll->setFrameShape(QFrame::NoFrame);
    m_displayScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_displayScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    applyTransparentStyle(m_displayScroll->viewport(),
                          QStringLiteral("displayPanelViewport"));
    auto* displayContent = new QWidget;
    applyTransparentStyle(displayContent, QStringLiteral("displayPanelContent"));
    m_displayScroll->setWidget(displayContent);
    panelLayout->addWidget(m_displayScroll);

    auto* grid = new QGridLayout(displayContent);
    grid->setContentsMargins(8, 6, 8, 6);
    grid->setSpacing(4);
    grid->setColumnStretch(1, 1);

    auto labelStyle = QStringLiteral("QLabel { color: #8090a0; font-size: 10px; border: none; }");
    auto valStyle   = QStringLiteral("QLabel { color: #c8d8e8; font-size: 10px; border: none;"
                                      " min-width: 24px; }");
    auto btnStyle = QStringLiteral(
        "QPushButton { background: #1a2a3a; color: #c8d8e8; border: 1px solid #205070;"
        " border-radius: 3px; font-size: 10px; font-weight: bold; padding: 2px 6px; }"
        "QPushButton:hover { background: #204060; }"
        "QPushButton:checked { background: #006040; color: #00ff88; border-color: #00a060; }");
    const QString glassBtn =
        panmenu::keySheet(10, panmenu::Lit::Green, QStringLiteral("2px 6px"));

    int row = 0;
    // Grid columns: 0=label, 1=button (optional), 2=slider, 3=value
    const QString widestValueText = QStringLiteral("-260 dBm");
    int valueColumnWidth = 28;
    auto reserveValueColumnLabel = [&](QLabel* label) {
        valueColumnWidth = std::max(valueColumnWidth,
                                    reserveValueLabelText(label, widestValueText,
                                                          valueColumnWidth));
        grid->setColumnMinimumWidth(3, valueColumnWidth);
    };

    // Helper: label col 0, slider col 1-2, value col 3
    auto makeRow = [&](const QString& text, int lo, int hi, int def,
                       QSlider*& slider, QLabel*& valLbl,
                       QLabel** titleLbl = nullptr) {
        auto* lbl = new QLabel(text);
        panmenu::skin(lbl, labelStyle, panmenu::labelSheet(10));
        if (titleLbl) {
            *titleLbl = lbl;
        }
        grid->addWidget(lbl, row, 0);

        slider = new GuardedSlider(Qt::Horizontal);
        slider->setRange(lo, hi);
        slider->setValue(def);
        panmenu::skinSlider(slider);
        grid->addWidget(slider, row, 1, 1, 2);

        valLbl = new QLabel(QString::number(def));
        panmenu::skin(valLbl, valStyle, panmenu::valueSheet(10));
        reserveValueColumnLabel(valLbl);
        valLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        grid->addWidget(valLbl, row, 3);
        ++row;
    };

    // Helper: label col 0, button col 1, slider col 2, value col 3
    auto makeRowWithBtn = [&](const QString& text, int lo, int hi, int def,
                              QSlider*& slider, QLabel*& valLbl,
                              QPushButton*& btn, const QString& btnText,
                              QLabel** titleLbl = nullptr) {
        auto* lbl = new QLabel(text);
        panmenu::skin(lbl, labelStyle, panmenu::labelSheet(10));
        if (titleLbl) {
            *titleLbl = lbl;
        }
        grid->addWidget(lbl, row, 0);

        btn = new QPushButton(btnText);
        btn->setCheckable(true);
        btn->setFixedSize(36, 18);
        panmenu::skin(btn, btnStyle, glassBtn);
        grid->addWidget(btn, row, 1);

        slider = new GuardedSlider(Qt::Horizontal);
        slider->setRange(lo, hi);
        slider->setValue(def);
        panmenu::skinSlider(slider);
        grid->addWidget(slider, row, 2);

        valLbl = new QLabel(QString::number(def));
        panmenu::skin(valLbl, valStyle, panmenu::valueSheet(10));
        reserveValueColumnLabel(valLbl);
        valLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        grid->addWidget(valLbl, row, 3);
        ++row;
    };

    // Helper: section header — small-caps label + thin divider, spans all 4
    // columns. Splits the panel into Panadapter / Waterfall / Background /
    // Appearance / 3D View / System groups so users can scan for the control
    // they want instead of reading a flat 24-row list top to bottom.
    bool firstHeader = true;
    auto makeHeader = [&](const QString& text) {
        if (!firstHeader) {
            grid->setRowMinimumHeight(row, 8);  // breathing room above each new group
            ++row;
        }
        firstHeader = false;

        auto* hdr = new QLabel(text);
        panmenu::skin(hdr,
            "QLabel { color: {{color.accent}}; font-size: 9px; font-weight: bold; border: none; }",
            panmenu::headingSheet(9));
        grid->addWidget(hdr, row, 0, 1, 4);
        ++row;

        auto* line = new QFrame;
        line->setFrameShape(QFrame::HLine);
        panmenu::skin(line,
            "QFrame { background: {{color.border.strong}}; max-height: 1px; border: none; }",
            panmenu::ruleSheet());
        grid->addWidget(line, row, 0, 1, 4);
        ++row;
    };

    // ── Toggle button row ─────────────────────────────────────────────────
    makeHeader("PANADAPTER");
    {
        auto* toggleRow = new QWidget;
        applyTransparentStyle(toggleRow, QStringLiteral("displayPanelToggleRow"));
        auto* toggleLayout = new QHBoxLayout(toggleRow);
        toggleLayout->setContentsMargins(0, 2, 0, 2);
        toggleLayout->setSpacing(3);

        // Use the shared btnStyle so Heat Map / Grid / Wt Avg get the same
        // 1 px frame (blue unchecked, green checked) as the FFT Floor "Auto"
        // button and the other row-end action buttons. The toggleRow container
        // declares itself borderless above for the same reason the Ant panel's
        // front-end rows do — a real widget inside a panel is a surface a
        // cascading panel frame can land on. #4440 scoped this panel, so
        // nothing cascades here today and the rule is defensive.
        auto makeToggle = [&](const QString& text, QPushButton*& btn, bool checked = false) {
            btn = new QPushButton(text);
            btn->setCheckable(true);
            btn->setChecked(checked);
            panmenu::skin(btn, btnStyle, glassBtn);
            btn->setFixedHeight(20);
            toggleLayout->addWidget(btn);
        };

        makeToggle("Heat Map", m_heatMapBtn);
        makeToggle("Grid", m_showGridBtn, true);
        makeToggle("Wt Avg", m_weightedAvgBtn);
        m_heatMapBtn->setObjectName("displayHeatMapBtn");
        m_showGridBtn->setObjectName("displayShowGridBtn");
        m_weightedAvgBtn->setObjectName("displayWeightedAvgBtn");
        // Link Rates: while on, moving FFT FPS or WtrFall Rate on this pan sets
        // every open pan to the same rate (#6799). One flag per radio, shown in
        // every pan's panel; turning it on changes no rate by itself.
        makeToggle(tr("Link Rates"), m_linkRatesBtn);
        m_linkRatesBtn->setObjectName("displayLinkRatesBtn");
        m_linkRatesBtn->setToolTip(tr(
            "Link display rates across pans: while on, moving FFT FPS or WtrFall "
            "Rate on any panadapter sets every open panadapter to that rate. "
            "Turning it on changes no rate by itself."));
        m_linkRatesBtn->setAccessibleName(tr("Link display rates across pans"));
        m_linkRatesBtn->setAccessibleDescription(tr(
            "When checked, FFT FPS and waterfall rate changes apply to every open "
            "panadapter."));

        grid->addWidget(toggleRow, row, 0, 1, 4);
        ++row;

        connect(m_heatMapBtn, &QPushButton::toggled, this, [this](bool on) {
            emit fftHeatMapChanged(on);
        });
        connect(m_showGridBtn, &QPushButton::toggled, this, [this](bool on) {
            emit showGridChanged(on);
        });
        connect(m_weightedAvgBtn, &QPushButton::toggled, this, [this](bool on) {
            emit fftWeightedAverageChanged(on);
        });
        connect(m_linkRatesBtn, &QPushButton::toggled, this, [this](bool on) {
            emit linkPanDisplayRatesChanged(on);
        });
    }

    // Scope mode, for a radio whose panadapter is its own scope (Icom). First in
    // the group because it changes what every spectrum gesture does. An
    // Icom-only cluster: built for that family alone (setRadioFamily), and
    // dimmed with a reason on an Icom whose model or firmware has no choice.
    {
        m_scopeModeRow = new QWidget;
        // The label and the buttons rebuilt per radio share the row's one
        // stylesheet, scoped to it, with the panel's label and button looks.
        const auto scoped = [](QString sheet) {
            const QString row = QStringLiteral("QWidget#displayScopeModeRow ");
            return sheet.replace(QStringLiteral("QLabel"), row + QStringLiteral("QLabel"))
                .replace(QStringLiteral("QPushButton"), row + QStringLiteral("QPushButton"));
        };
        applyTransparentStyle(m_scopeModeRow, QStringLiteral("displayScopeModeRow"),
                              scoped(labelStyle) + scoped(btnStyle),
                              scoped(panmenu::labelSheet(10)) + scoped(glassBtn));
        m_scopeModeLayout = new QHBoxLayout(m_scopeModeRow);
        m_scopeModeLayout->setContentsMargins(0, 2, 0, 2);
        m_scopeModeLayout->setSpacing(3);
        m_scopeModeLayout->addWidget(new QLabel(tr("Scope:")));
        m_scopeModeRow->setToolTip(tr(
            "How the radio's scope window follows the VFO.\n"
            "Center: the window is centered on the VFO; dragging retunes.\n"
            "Scroll-F: the window stays put; click to tune, drag to scroll.\n"
            "  A drag stops before the VFO leaves the screen.\n"
            "Fixed: as Scroll-F, but the window can be dragged away from\n"
            "  the VFO; AetherSDR follows the VFO when you tune off-screen.\n"
            "Scroll-F and Fixed rewrite the radio's stored Fixed Edges\n"
            "preset 4; presets 1-3 are left as you set them."));
        rebuildScopeModeButtons();
        grid->addWidget(m_scopeModeRow, row, 0, 1, 4);
        ++row;
    }

    // ── Sliders ───────────────────────────────────────────────────────────

    // AVG
    makeRow("FFT AVG:", 0, 100, 0, m_avgSlider, m_avgLabel);
    m_avgSlider->setObjectName("displayFftAvgSlider");
    connect(m_avgSlider, &QSlider::valueChanged, this, [this](int v) {
        m_avgLabel->setText(QString::number(v));
        emit fftAverageChanged(v);
    });

    // FPS — 60 ceiling: the per-pixel trace path made per-frame prep cost
    // width-flat (~120 µs), so the display, not the client, is the limit.
    // The radio clamps what it will actually deliver.
    makeRow("FFT FPS:", 5, 60, 25, m_fpsSlider, m_fpsLabel);
    m_fpsSlider->setObjectName("displayFftFpsSlider");
    connect(m_fpsSlider, &QSlider::valueChanged, this, [this](int v) {
        m_fpsLabel->setText(QString::number(v));
        emit fftFpsChanged(v);
    });

    // Smooth — display-only smoothing across frequency, in linear power (the
    // panadapter's counterpart of the AetherRX/TX EQ's Smoothing). The value
    // is the half-width in pixels; the client applies it to every radio.
    makeRow("FFT Smooth:", 0, AetherSDR::kFftSmoothingMaxHalfWidthPx, 0,
            m_smoothSlider, m_smoothLabel);
    m_smoothSlider->setObjectName("displayFftSmoothSlider");
    m_smoothSlider->setAccessibleName(tr("FFT smoothing"));
    m_smoothSlider->setToolTip(
        tr("Smooths the spectrum trace across frequency, averaging each point "
           "with its neighbors up to this many pixels either side.\n"
           "Averages in linear power, so the floor reads its true average "
           "power, about 1-1.5 dB above the unsmoothed trace's middle. "
           "Waterfall and noise-floor readings are not affected. 0 = off."));
    m_smoothSlider->setAccessibleDescription(
        tr("Averages the spectrum trace across this many pixels either side. "
           "Zero is off. The waterfall is not affected."));
    m_smoothLabel->setText(offOrValueText(0));
    connect(m_smoothSlider, &QSlider::valueChanged, this, [this](int v) {
        m_smoothLabel->setText(offOrValueText(v));
        emit fftSmoothingChanged(v);
    });

    // De-comb — replaces the trace with its cepstral true envelope, a smooth
    // curve over the comb a zoomed-in pan draws across SSB voice (the
    // speaker's pitch harmonics), keeping the signal's outline and peak level.
    // The value is the widest harmonic spacing removed, in Hz; 0 is off.
    makeRow("De-comb Hz:", 0, AetherSDR::kFftDecombMaxHz, 0,
            m_decombHzSlider, m_decombHzLabel);
    m_decombHzSlider->setObjectName("displayFftDecombHzSlider");
    m_decombHzSlider->setSingleStep(10);
    m_decombHzSlider->setPageStep(50);
    m_decombHzSlider->setAccessibleName(tr("FFT de-comb width in hertz"));
    m_decombHzSlider->setToolTip(
        tr("Removes the comb of voice harmonics a zoomed-in panadapter draws "
           "across an SSB signal, drawing a smooth curve over the harmonic peaks "
           "so the signal keeps its outline and peak level.\n"
           "The value is the widest harmonic spacing removed, in Hz. Voices are "
           "about 100-250 Hz; 300 covers most. 0 = off.\n"
           "Rounds a signal's steep edges by about half this width. "
           "The noise floor and the waterfall are not changed."));
    m_decombHzSlider->setAccessibleDescription(
        tr("Removes the comb of voice harmonics from the spectrum trace, up to "
           "this spacing in hertz. Zero is off. The waterfall is not changed."));
    m_decombHzLabel->setText(offOrValueText(0));
    connect(m_decombHzSlider, &QSlider::valueChanged, this, [this](int v) {
        m_decombHzLabel->setText(offOrValueText(v));
        emit fftDecombHzChanged(v);
    });

    // Line Width
    {
        auto* lbl = new QLabel("FFT Line:");
        panmenu::skin(lbl, labelStyle, panmenu::labelSheet(10));
        grid->addWidget(lbl, row, 0);

        // Trace line color — independent of the fill color (#4239). Mirrors the
        // "FFT Fill" row's color-button-in-column-1 layout for symmetry.
        m_lineColorBtn = new QPushButton;
        m_lineColorBtn->setObjectName("displayFftLineColorBtn");
        m_lineColorBtn->setFixedSize(18, 18);
        panmenu::skin(m_lineColorBtn, colorPickerBtnStyle(m_lineColor.name()), panmenu::swatchSheet(m_lineColor.name()));
        m_lineColorBtn->setToolTip("Choose trace line color");
        grid->addWidget(m_lineColorBtn, row, 1);

        auto* lineWidthSlider = new GuardedSlider(Qt::Horizontal);
        lineWidthSlider->setRange(0, 10);
        lineWidthSlider->setValue(2);
        lineWidthSlider->setSingleStep(1);
        lineWidthSlider->setPageStep(1);
        lineWidthSlider->setObjectName("displayFftLineWidthSlider");
        // Drag popup mirrors the adjacent value label's units (line width in
        // px, not the raw 0-10 slider steps).
        lineWidthSlider->setDragValueFormatter([](int v) {
            return v == 0 ? QStringLiteral("Off") : QString::number(v * 0.5f, 'f', 1);
        });
        m_lineWidthSlider = lineWidthSlider;
        panmenu::skinSlider(m_lineWidthSlider);
        grid->addWidget(m_lineWidthSlider, row, 2);

        m_lineWidthLabel = new QLabel("1.0");
        panmenu::skin(m_lineWidthLabel, valStyle, panmenu::valueSheet(10));
        reserveValueColumnLabel(m_lineWidthLabel);
        m_lineWidthLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        grid->addWidget(m_lineWidthLabel, row, 3);
        ++row;

        connect(m_lineWidthSlider, &QSlider::valueChanged, this, [this](int v) {
            float w = v * 0.5f;
            m_lineWidthLabel->setText(v == 0 ? "Off" : QString::number(w, 'f', 1));
            emit fftLineWidthChanged(w);
        });
        connect(m_lineColorBtn, &QPushButton::clicked, this, [this] {
            QColor c = QColorDialog::getColor(m_lineColor, this, "FFT Line Color",
                                               QColorDialog::DontUseNativeDialog);
            if (c.isValid()) {
                m_lineColor = c;
                panmenu::skin(m_lineColorBtn, colorPickerBtnStyle(c.name()), panmenu::swatchSheet(c.name()));
                emit fftLineColorChanged(c);
            }
        });
    }

    // Fill: color picker button + slider
    {
        auto* lbl = new QLabel("FFT Fill:");
        panmenu::skin(lbl, labelStyle, panmenu::labelSheet(10));
        grid->addWidget(lbl, row, 0);

        m_fillColorBtn = new QPushButton;
        m_fillColorBtn->setObjectName("displayFftFillColorBtn");
        m_fillColorBtn->setFixedSize(18, 18);
        panmenu::skin(m_fillColorBtn, colorPickerBtnStyle(m_fillColor.name()), panmenu::swatchSheet(m_fillColor.name()));
        m_fillColorBtn->setToolTip("Choose fill color");
        grid->addWidget(m_fillColorBtn, row, 1);

        m_fillSlider = new GuardedSlider(Qt::Horizontal);
        m_fillSlider->setRange(0, 100);
        m_fillSlider->setValue(70);
        m_fillSlider->setObjectName("displayFftFillSlider");
        panmenu::skinSlider(m_fillSlider);
        grid->addWidget(m_fillSlider, row, 2);

        m_fillLabel = new QLabel("70");
        panmenu::skin(m_fillLabel, valStyle, panmenu::valueSheet(10));
        reserveValueColumnLabel(m_fillLabel);
        m_fillLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        grid->addWidget(m_fillLabel, row, 3);
        ++row;

        connect(m_fillSlider, &QSlider::valueChanged, this, [this](int v) {
            m_fillLabel->setText(QString::number(v));
            emit fftFillAlphaChanged(v / 100.0f);
        });
        connect(m_fillColorBtn, &QPushButton::clicked, this, [this] {
            QColor c = QColorDialog::getColor(m_fillColor, this, "FFT Fill Color",
                                               QColorDialog::DontUseNativeDialog);
            if (c.isValid()) {
                m_fillColor = c;
                panmenu::skin(m_fillColorBtn, colorPickerBtnStyle(c.name()), panmenu::swatchSheet(c.name()));
                emit fftFillColorChanged(c);
            }
        });
    }

    // ── Noise Floor reference line ────────────────────────────────────────
    makeRowWithBtn("FFT Floor:", 1, 99, 75, m_floorSlider, m_floorLabel,
                   m_floorEnableBtn, "Auto");
    m_floorSlider->setObjectName("displayNoiseFloorSlider");
    m_floorEnableBtn->setObjectName("displayNoiseFloorEnableBtn");
    m_floorSlider->setEnabled(false);
    connect(m_floorEnableBtn, &QPushButton::toggled, this, [this](bool on) {
        m_floorSlider->setEnabled(on);
        emit noiseFloorEnableChanged(on);
    });
    connect(m_floorSlider, &QSlider::valueChanged, this, [this](int v) {
        m_floorLabel->setText(QString::number(v));
        emit noiseFloorPositionChanged(v);
    });

    // Radio-owned: the slider shows what the pan reported and sends a request.
    const int rangeSteps = qRound(kNoiseFloorRangeMaximumDb / kNoiseFloorRangeStepDb);
    makeRow("NF Range:", 0, rangeSteps, 3, m_floorRangeSlider, m_floorRangeLabel);
    m_floorRangeSlider->setObjectName("displayNoiseFloorRangeSlider");
    m_floorRangeSlider->setAccessibleName(tr("Noise floor range"));
    m_floorRangeSlider->setPageStep(2);
    static_cast<GuardedSlider*>(m_floorRangeSlider)->setDragValueFormatter([](int v) {
        return QStringLiteral("%1 dB").arg(v * kNoiseFloorRangeStepDb, 0, 'f', 1);
    });
    m_floorRangeLabel->setText(QStringLiteral("-"));
    connect(m_floorRangeSlider, &QSlider::valueChanged, this, [this](int v) {
        m_floorRangeLabel->setText(QString::number(v * kNoiseFloorRangeStepDb, 'f', 1));
        if (!m_floorRangeSlider->isSliderDown()) {
            requestNoiseFloorRange();
        }
    });
    connect(m_floorRangeSlider, &QSlider::sliderReleased,
            this, &SpectrumOverlayMenu::requestNoiseFloorRange);
    syncNoiseFloorRange();

    makeHeader("WATERFALL");

    // NB Blank + Off/On
    makeRowWithBtn("NB Blank:", 5, 95, 15, m_wfBlankerThreshSlider, m_wfBlankerThreshLabel,
                   m_wfBlankerBtn, "Off");
    m_wfBlankerThreshSlider->setObjectName("displayWfBlankerThreshSlider");
    m_wfBlankerBtn->setObjectName("displayWfBlankerBtn");
    m_wfBlankerBtn->setToolTip("Suppress impulse noise stripes in waterfall");
    connect(m_wfBlankerBtn, &QPushButton::toggled, this, [this](bool on) {
        m_wfBlankerBtn->setText(on ? "On" : "Off");
        emit wfBlankerEnabledChanged(on);
    });
    connect(m_wfBlankerThreshSlider, &QSlider::valueChanged, this, [this](int v) {
        float t = 1.0f + v / 100.0f;
        m_wfBlankerThreshLabel->setText(QString::number(t, 'f', 2));
        emit wfBlankerThresholdChanged(t);
    });

    // Scrollback + Off/On
    makeRowWithBtn(tr("Scrollback:"), WaterfallScrollback::kMinMinutes,
                   WaterfallScrollback::kMaxMinutes,
                   WaterfallScrollback::kDefaultMinutes, m_wfScrollbackSlider,
                   m_wfScrollbackLabel, m_wfScrollbackBtn, tr("On"));
    m_wfScrollbackSlider->setObjectName("displayWfScrollbackSlider");
    m_wfScrollbackSlider->setAccessibleName(tr("Waterfall scrollback length"));
    m_wfScrollbackSlider->setPageStep(5);
    static_cast<GuardedSlider*>(m_wfScrollbackSlider)->setDragValueFormatter(
        scrollbackMinutesText);
    m_wfScrollbackBtn->setObjectName("displayWfScrollbackBtn");
    m_wfScrollbackBtn->setAccessibleName(tr("Waterfall scrollback"));
    m_wfScrollbackBtn->setToolTip(
        tr("On: keep waterfall history to scroll back through. Off: keep only "
           "what is on screen, in 16-bit, so level and color changes apply to "
           "every visible row."));
    connect(m_wfScrollbackBtn, &QPushButton::toggled, this, [this](bool on) {
        showWfScrollbackState(on);
        emit wfScrollbackEnabledChanged(on);
    });
    connect(m_wfScrollbackSlider, &QSlider::valueChanged, this, [this](int v) {
        m_wfScrollbackLabel->setText(scrollbackMinutesText(v));
        if (!m_wfScrollbackSlider->isSliderDown()) {
            emit wfScrollbackMinutesChanged(v);
        }
    });
    connect(m_wfScrollbackSlider, &QSlider::sliderReleased, this, [this] {
        emit wfScrollbackMinutesChanged(m_wfScrollbackSlider->value());
    });
    syncWaterfallScrollback(true, WaterfallScrollback::kDefaultMinutes);

    // Black + Auto.  Single slider with two roles depending on AUTO state:
    //   AUTO off → manual black-level (0..100), value persists in
    //              m_blackManualValue and emits wfBlackLevelChanged.
    //   AUTO on  → noise-floor offset (0..100, 50 = noise floor), value
    //              persists in m_blackAutoOffsetValue and emits
    //              wfAutoBlackOffsetChanged.
    makeRowWithBtn("Black Level:", 0, 100, 50, m_blackSlider, m_blackLabel,
                   m_autoBlackBtn, "SW", &m_blackTitleLabel);
    m_blackSlider->setObjectName("displayBlackLevelSlider");
    m_autoBlackBtn->setObjectName("displayAutoBlackBtn");
    connect(m_blackSlider, &QSlider::valueChanged, this, [this](int v) {
        m_blackLabel->setText(m_kiwiWaterfallControlMode
            ? kiwiWaterfallDbText(v)
            : QString::number(v));
        if (m_kiwiWaterfallControlMode) {
            clearKiwiWaterfallAutoButtonState();
            emit kiwiWaterfallMinChanged(v);
            return;
        }
        if (m_autoBlackMode != 0) {      // Auto-C / Auto-R → bias the offset
            m_blackAutoOffsetValue = v;
            emit wfAutoBlackOffsetChanged(v);
        } else {                         // Off → manual black level
            m_blackManualValue = v;
            emit wfBlackLevelChanged(v);
        }
    });
    // One click advances the mode: Off → SW → HW → Off, or Off → SW → Off on a
    // radio that computes no black level of its own (AutoBlackMode::modeCount).
    // In Kiwi mode the same button requests the computed auto floor/ceiling scale.
    connect(m_autoBlackBtn, &QPushButton::clicked, this, [this]() {
        if (m_kiwiWaterfallControlMode) {
            if (m_autoBlackBtn) {
                QSignalBlocker blocker(m_autoBlackBtn);
                m_autoBlackBtn->setChecked(true);
            }
            emit kiwiWaterfallAutoRequested();
            return;
        }

        // From what the operator can SEE, not from a masked intent: showing SW
        // and advancing to HW-as-SW again would look like a dead button. A click
        // is a real choice on this radio, so it overwrites the stored intent —
        // the one case where losing a stashed HW is correct.
        applyAutoBlackMode(
            AutoBlackMode::nextOnClick(m_autoBlackMode,
                                       m_radioSideAutoBlackAvailable),
            /*emitSignals=*/true);
    });
    applyAutoBlackMode(m_autoBlackMode, /*emitSignals=*/false);  // initial label/slider role

    // Gain
    makeRow("WtrFall Gain:", 0, 100, 50, m_gainSlider, m_gainLabel,
            &m_gainTitleLabel);
    m_gainSlider->setObjectName("displayWfGainSlider");
    connect(m_gainSlider, &QSlider::valueChanged, this, [this](int v) {
        m_gainLabel->setText(m_kiwiWaterfallControlMode
            ? kiwiWaterfallDbText(v)
            : QString::number(v));
        if (m_kiwiWaterfallControlMode) {
            clearKiwiWaterfallAutoButtonState();
            emit kiwiWaterfallMaxChanged(v);
            return;
        }
        emit wfColorGainChanged(v);
    });

    // Rate
    {
        auto* lbl = new QLabel("WtrFall Rate:");
        panmenu::skin(lbl, labelStyle, panmenu::labelSheet(10));
        grid->addWidget(lbl, row, 0);

        m_rateSlider = new WaterfallRateSlider;
        m_rateSlider->setRange(WF_RATE_SLIDER_MIN, WF_RATE_SLIDER_MAX);
        m_rateSlider->setValue(lineDurationToRateSliderValue(100));
        m_rateSlider->setObjectName("displayWfRateSlider");
        panmenu::skinSlider(m_rateSlider);
        grid->addWidget(m_rateSlider, row, 1, 1, 2);

        m_rateLabel = new QLabel(rateSliderLabelText(m_rateSlider->value()));
        panmenu::skin(m_rateLabel, valStyle, panmenu::valueSheet(10));
        reserveValueColumnLabel(m_rateLabel);
        m_rateLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        grid->addWidget(m_rateLabel, row, 3);
        ++row;
    }
    m_rateSlider->setLayoutDirection(Qt::LeftToRight);
    m_rateSlider->setInvertedAppearance(false);
    m_rateSlider->setInvertedControls(false);
    connect(m_rateSlider, &QSlider::valueChanged, this, [this](int v) {
        if (m_kiwiWaterfallControlMode) {
            m_rateLabel->setText(kiwiWaterfallRateText(v));
            emit kiwiWaterfallRateChanged(v);
            return;
        }
        const int lineDurationMs = rateSliderValueToLineDuration(v);
        m_rateLabel->setText(rateSliderLabelText(v));
        emit wfLineDurationChanged(lineDurationMs);
    });

    makeHeader("BACKGROUND");

    // ── Background row: Choose / Clear / Off, opacity + colour swatch below ─
    // Layout:  "Background:"   [Choose...]  [Clear]  [Off]
    //          "BG Opacity:"   [slider]
    //          "Color:"        [color swatch]
    // The colour swatch picks the solid fill that paints BENEATH the
    // background image — fade the BG Opacity slider to see this colour
    // bleed through.  Z-order in the spectrum area, bottom to top:
    //     [fill colour]  →  [bg image w/ opacity]  →  [FFT trace]
    {
        auto* lbl = new QLabel("Background:");
        panmenu::skin(lbl, labelStyle, panmenu::labelSheet(10));
        grid->addWidget(lbl, row, 0);

        auto* bgBtn = new QPushButton("Choose...");
        bgBtn->setObjectName("displayBgChooseBtn");
        bgBtn->setFixedHeight(18);
        panmenu::skin(bgBtn, btnStyle, glassBtn);
        connect(bgBtn, &QPushButton::clicked, this, [this] {
            emit backgroundImageRequested();
        });
        grid->addWidget(bgBtn, row, 1);

        auto* clearBtn = new QPushButton("Clear");
        clearBtn->setObjectName("displayBgClearBtn");
        clearBtn->setFixedHeight(18);
        panmenu::skin(clearBtn, btnStyle, glassBtn);
        clearBtn->setToolTip("Revert to the default background.");
        connect(clearBtn, &QPushButton::clicked, this, [this] {
            emit backgroundImageCleared();
        });
        grid->addWidget(clearBtn, row, 2);

        auto* offBtn = new QPushButton("Off");
        offBtn->setObjectName("displayBgOffBtn");
        offBtn->setFixedHeight(18);
        panmenu::skin(offBtn, btnStyle, glassBtn);
        offBtn->setToolTip("Turn the background off entirely (no image, just the fill colour).");
        connect(offBtn, &QPushButton::clicked, this, [this] {
            emit backgroundImageDisabled();
        });
        grid->addWidget(offBtn, row, 3);
        ++row;

        auto* waveBtn = new QPushButton(tr("Silk Wave"));
        waveBtn->setObjectName("displayBgSilkWaveBtn");
        waveBtn->setFixedHeight(18);
        panmenu::skin(waveBtn, btnStyle, glassBtn);
        waveBtn->setToolTip(tr("Use the built-in Canon Light Silk Wave background."));
        connect(waveBtn, &QPushButton::clicked,
                this, &SpectrumOverlayMenu::silkWaveBackgroundRequested);
        grid->addWidget(waveBtn, row, 1, 1, 3);
        ++row;
    }

    // BG Opacity
    {
        auto* lbl = new QLabel("BG Opacity:");
        panmenu::skin(lbl, labelStyle, panmenu::labelSheet(10));
        grid->addWidget(lbl, row, 0);
        m_bgOpacitySlider = new GuardedSlider(Qt::Horizontal);
        m_bgOpacitySlider->setRange(0, 100);
        m_bgOpacitySlider->setValue(80);
        m_bgOpacitySlider->setObjectName("displayBgOpacitySlider");
        panmenu::skinSlider(m_bgOpacitySlider);
        grid->addWidget(m_bgOpacitySlider, row, 1, 1, 2);
        m_bgOpacityLabel = new QLabel("80");
        panmenu::skin(m_bgOpacityLabel, valStyle, panmenu::valueSheet(10));
        reserveValueColumnLabel(m_bgOpacityLabel);
        m_bgOpacityLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        grid->addWidget(m_bgOpacityLabel, row, 3);
        connect(m_bgOpacitySlider, &QSlider::valueChanged, this, [this](int v) {
            m_bgOpacityLabel->setText(QString::number(v));
            emit backgroundOpacityChanged(v);
        });
        ++row;
    }

    // ── Color row: fill-colour swatch on its own row below the buttons ──────
    {
        auto* lbl = new QLabel("Color:");
        panmenu::skin(lbl, labelStyle, panmenu::labelSheet(10));
        grid->addWidget(lbl, row, 0);

        m_bgFillColorBtn = new QPushButton;
        m_bgFillColorBtn->setObjectName("displayBgFillColorBtn");
        m_bgFillColorBtn->setFixedSize(18, 18);
        m_bgFillColorBtn->setToolTip("Solid fill colour painted beneath the background image");
        // Initial styling — overridden by syncExtraDisplaySettings once the
        // SpectrumWidget reports its loaded m_bgFillColor.
        const QString defaultFill = QStringLiteral("#0a0a14");
        panmenu::skin(m_bgFillColorBtn, QStringLiteral(
            "QPushButton { background: %1; border: 1px solid #2a3a4d; border-radius: 2px; }"
            "QPushButton:hover { border: 1px solid #00b4d8; }").arg(defaultFill),
            panmenu::swatchSheet(defaultFill));
        connect(m_bgFillColorBtn, &QPushButton::clicked, this, [this, defaultFill] {
            // Seed the picker with the current swatch colour by parsing its
            // own background hex out of the inline stylesheet.
            QRegularExpression hexRe(QStringLiteral("background:\\s*(#[0-9a-fA-F]{6})"));
            QColor initial(defaultFill);
            const auto m = hexRe.match(m_bgFillColorBtn->styleSheet());
            if (m.hasMatch()) initial = QColor(m.captured(1));
            QColor chosen = QColorDialog::getColor(initial, this,
                QStringLiteral("Spectrum background fill"), glassColorOptions());
            if (chosen.isValid())
                emit backgroundFillColorChanged(chosen);
        });
        grid->addWidget(m_bgFillColorBtn, row, 1, Qt::AlignLeft);
        ++row;
    }

    makeHeader("APPEARANCE");

    // ── Freq Grid Spacing dropdown (#1390) ──────────────────────────────
    {
        auto* lbl = new QLabel("Grid:");
        panmenu::skin(lbl, labelStyle, panmenu::labelSheet(10));
        grid->addWidget(lbl, row, 0);
        m_freqGridSpacingCmb = new QComboBox;
        m_freqGridSpacingCmb->setObjectName("displayGridSpacingCombo");
        m_freqGridSpacingCmb->setFixedHeight(18);
        panmenu::skinCombo(m_freqGridSpacingCmb);
        m_freqGridSpacingCmb->addItem("Auto", 0);
        for (int khz : {1, 2, 5, 10, 25, 50, 100})
            m_freqGridSpacingCmb->addItem(QString("%1 kHz").arg(khz), khz);
        grid->addWidget(m_freqGridSpacingCmb, row, 1, 1, 3);
        connect(m_freqGridSpacingCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int idx) {
            emit freqGridSpacingChanged(m_freqGridSpacingCmb->itemData(idx).toInt());
        });
        ++row;
    }

    // ── Freq scale text size dropdown (#3501) ───────────────────────────
    {
        auto* lbl = new QLabel("Scale text:");
        panmenu::skin(lbl, labelStyle, panmenu::labelSheet(10));
        grid->addWidget(lbl, row, 0);
        m_freqScaleFontCmb = new QComboBox;
        m_freqScaleFontCmb->setObjectName("displayScaleTextCombo");
        m_freqScaleFontCmb->setFixedHeight(18);
        panmenu::skinCombo(m_freqScaleFontCmb);
        for (int pt : {8, 9, 10, 11, 12, 14})
            m_freqScaleFontCmb->addItem(QString("%1 pt").arg(pt), pt);
        grid->addWidget(m_freqScaleFontCmb, row, 1, 1, 3);
        connect(m_freqScaleFontCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int idx) {
            emit freqScaleFontPtChanged(m_freqScaleFontCmb->itemData(idx).toInt());
        });
        ++row;
    }

    // ── Scheme dropdown ───────────────────────────────────────────────────
    {
        auto* lbl = new QLabel("Scheme:");
        panmenu::skin(lbl, labelStyle, panmenu::labelSheet(10));
        grid->addWidget(lbl, row, 0);
        m_colorSchemeCmb = new QComboBox;
        m_colorSchemeCmb->setObjectName("displayColorSchemeCombo");
        m_colorSchemeCmb->setFixedHeight(18);
        panmenu::skinCombo(m_colorSchemeCmb);
        for (int i = 0; i < static_cast<int>(WfColorScheme::Count); ++i)
            m_colorSchemeCmb->addItem(wfSchemeName(static_cast<WfColorScheme>(i)));
        grid->addWidget(m_colorSchemeCmb, row, 1, 1, 3);
        connect(m_colorSchemeCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int idx) { emit wfColorSchemeChanged(idx); });
        ++row;
    }

    makeHeader("3D VIEW");

    // ── Spectrum render mode (2D waterfall vs 3DSS) ───────────────────────
    {
        auto* lbl = new QLabel("Spectrum:");
        panmenu::skin(lbl, labelStyle, panmenu::labelSheet(10));
        grid->addWidget(lbl, row, 0);
        m_renderModeCmb = new QComboBox;
        m_renderModeCmb->setObjectName("spectrumRenderModeCombo");  // bridge-addressable
        m_renderModeCmb->setFixedHeight(18);
        panmenu::skinCombo(m_renderModeCmb);
        m_renderModeCmb->addItem("2D Waterfall");       // SpectrumRenderMode::Mode2D
        m_renderModeCmb->addItem("3D Stacked Trace");   // SpectrumRenderMode::Mode3D
        m_renderModeCmb->setToolTip(
            "2D: FFT trace + waterfall.\n"
            "3D: perspective stacked-trace spectrum stream.");
        grid->addWidget(m_renderModeCmb, row, 1, 1, 3);
        connect(m_renderModeCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int idx) { emit spectrumRenderModeChanged(idx); });
        ++row;
    }

    // ── 3D floor depth — how far below the noise floor to surface (dB) ────
    makeRow("3D Floor:", 0, 24, 6, m_dssFloorSlider, m_dssFloorLabel);
    if (m_dssFloorSlider) m_dssFloorSlider->setObjectName("dssFloorDepthSlider");
    connect(m_dssFloorSlider, &QSlider::valueChanged, this, [this](int v) {
        if (m_dssFloorLabel) m_dssFloorLabel->setText(QString::number(v));
        emit dssFloorDepthChanged(v);
    });

    // ── 3D gain — how far down the strength range the colormap reaches ────
    makeRow("3D Gain:", 0, 100, 70, m_dssGainSlider, m_dssGainLabel);
    if (m_dssGainSlider) {
        m_dssGainSlider->setObjectName("dssGainSlider");
        m_dssGainSlider->setToolTip(
            "3D surface colour gain: how far down the signal range the colormap "
            "reaches.\nHigher = colour down toward the noise floor; lower = "
            "colour only on the strongest signals.");
    }
    connect(m_dssGainSlider, &QSlider::valueChanged, this, [this](int v) {
        if (m_dssGainLabel) m_dssGainLabel->setText(QString::number(v));
        emit dssGainChanged(v);
    });

    // ── 3D span — how far the near rows overhang the plot edges ───────────
    // Caps how much of the radio's offscreen spectrum the surface may use to
    // close the empty wedges beside it. 100 spends everything available, so a
    // source that ships no overhang is unaffected at any setting.
    makeRow("3D Span:", 0, 100, 100, m_dssRowSpanSlider, m_dssRowSpanLabel,
            &m_dssRowSpanTitle);
    if (m_dssRowSpanSlider) {
        m_dssRowSpanSlider->setObjectName("dssRowSpanSlider");
        m_dssRowSpanSlider->setAccessibleName(tr("3D Span"));
        // Tooltip and description live in setDssRowSpanSupported() so the enabled and
        // unavailable wordings cannot drift apart.
    }
    connect(m_dssRowSpanSlider, &QSlider::valueChanged, this, [this](int v) {
        if (m_dssRowSpanLabel) {
            m_dssRowSpanLabel->setText(QString::number(v));
        }
        emit dssRowSpanChanged(v);
    });

    // ── 3D tilt — how high the back edge sits ─────────────────────────────
    makeRow("3D Tilt:", 10, 90, 58, m_dssTiltSlider, m_dssTiltLabel);
    m_dssTiltSlider->setObjectName("dssTiltSlider");
    m_dssTiltSlider->setAccessibleName(tr("3D Tilt"));
    m_dssTiltSlider->setAccessibleDescription(
        tr("Height of the back edge of the 3D view, as a percentage of the "
           "plot. Lower is flatter; higher looks down on it from above."));
    m_dssTiltSlider->setToolTip(
        tr("Height of the back edge of the 3D view.\nLower = flatter; "
           "higher = seen more from above."));
    connect(m_dssTiltSlider, &QSlider::valueChanged, this, [this](int v) {
        m_dssTiltLabel->setText(QString::number(v));
        emit dssTiltChanged(v);
    });

    // ── 3D history — how far back in time the surface reaches ─────────────
    makeRow("3D History:", 100, 400, 100, m_dssHistorySlider, m_dssHistoryLabel,
            &m_dssHistoryTitle);
    m_dssHistorySlider->setObjectName("dssHistorySlider");
    m_dssHistorySlider->setSingleStep(25);
    m_dssHistorySlider->setPageStep(100);
    m_dssHistorySlider->setAccessibleName(tr("3D History"));
    connect(m_dssHistorySlider, &QSlider::valueChanged, this, [this](int v) {
        const int step = (v + 12) / 25 * 25;
        if (step != v) {
            m_dssHistorySlider->setValue(step);  // arrives here again
            return;
        }
        m_dssHistoryLabel->setText(QString::number(v));
        emit dssHistoryChanged(v);
    });
    m_dssRowSpanSupported = false;
    setDssRowSpanSupported(true);  // sets the tooltips and descriptions of both rows

    makeHeader("SYSTEM");

    // ── Render GPU (multi-GPU systems only) ───────────────────────────────
    // First control under SYSTEM: the graphics adapter can't be switched under
    // a live context, so the choice is persisted and applied on the next launch
    // (GpuSelector reads it before QApplication).  Hidden entirely on single-GPU
    // systems.
    if (GpuSelector::hasMultiple()) {
        auto* lbl = new QLabel("GPU:");
        panmenu::skin(lbl, labelStyle, panmenu::labelSheet(10));
        grid->addWidget(lbl, row, 0);
        m_gpuCombo = new QComboBox;
        m_gpuCombo->setObjectName("displayGpuCombo");
        m_gpuCombo->setFixedHeight(18);
        panmenu::skinCombo(m_gpuCombo);
        const QString savedId = GpuSelector::savedChoiceId();
        for (const GpuInfo& g : GpuSelector::available()) {
            QString label = g.name;
            if (!g.selectable) {
                label += "  — disabled (#1921)";
            } else if (g.experimental) {
                label += "  (experimental)";
            }
            m_gpuCombo->addItem(label, g.id);
            const int idx = m_gpuCombo->count() - 1;
            if (!g.selectable) {
                // Present-but-unsafe (Windows iGPU → #1921): show it greyed so
                // users understand why the discrete GPU is forced, but block it.
                if (auto* model = qobject_cast<QStandardItemModel*>(m_gpuCombo->model())) {
                    if (QStandardItem* item = model->item(idx)) {
                        item->setFlags(item->flags() & ~Qt::ItemIsEnabled);
                    }
                }
                m_gpuCombo->setItemData(
                    idx, "Integrated rendering crashes during panadapter "
                         "reparenting (#1921); the discrete GPU is used instead.",
                    Qt::ToolTipRole);
            } else if (g.experimental) {
                m_gpuCombo->setItemData(
                    idx, "This adapter-selection path isn't hardware-verified yet.",
                    Qt::ToolTipRole);
            }
            if (g.id == savedId && g.selectable) {
                m_gpuCombo->setCurrentIndex(idx);
            }
        }
        m_gpuCombo->setToolTip(
            "Render GPU for the spectrum/waterfall. Takes effect on the next "
            "launch — the graphics adapter can't be switched while running.");
        grid->addWidget(m_gpuCombo, row, 1, 1, 3);
        ++row;

        auto* gpuNote = new QLabel("Restart to apply");
        panmenu::skin(gpuNote, "QLabel { color: #6a7a8a; font-size: 9px; border: none; }",
                      panmenu::labelSheet(9));
        gpuNote->setVisible(false);
        grid->addWidget(gpuNote, row, 1, 1, 3);
        ++row;

        connect(m_gpuCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this, gpuNote](int idx) {
            if (!m_gpuCombo) return;
            GpuSelector::saveChoiceId(m_gpuCombo->itemData(idx).toString());
            gpuNote->setVisible(true);   // surface the restart requirement once changed
        });
    }

    // ── Whole-panel actions: Clone to all Pans, then Reset to Defaults ────
    // Clone sits directly above Reset because both act on the panel as a whole,
    // and Clone is the constructive counterpart — it takes the look the operator
    // just built here and applies it everywhere, instead of throwing it away.
    //
    // Both are styled through ONE skin() call over the pair. They are
    // full-width action buttons sharing btnStyle exactly, so a second call site
    // would add nothing but a place for the two to drift apart — and the
    // hardcoded-colour ratchet counts call sites, not colours.
    {
        m_cloneToAllPansBtn = new QPushButton("Clone to all Pans");
        m_cloneToAllPansBtn->setObjectName("displayCloneToAllPansBtn");
        m_cloneToAllPansBtn->setToolTip(
            "Copy every Display setting on this panadapter — trace, waterfall, "
            "background, appearance and 3D view — onto all other open "
            "panadapters.");
        m_cloneToAllPansBtn->setAccessibleName(tr("Clone display settings to all panadapters"));
        m_cloneToAllPansBtn->setAccessibleDescription(
            tr("Applies this panadapter's Display panel settings to every other "
               "open panadapter."));
        connect(m_cloneToAllPansBtn, &QPushButton::clicked, this, [this] {
            emit displaySettingsCloneRequested();
        });

        auto* resetBtn = new QPushButton("Reset to Defaults");
        resetBtn->setObjectName("displayResetBtn");
        resetBtn->setToolTip("Reset all display settings to their default values");
        connect(resetBtn, &QPushButton::clicked, this, [this] {
            emit displaySettingsReset();
        });

        for (QPushButton* actionBtn : {m_cloneToAllPansBtn, resetBtn}) {
            panmenu::skin(actionBtn, btnStyle, glassBtn);
            grid->addWidget(actionBtn, row, 0, 1, 4);
            ++row;
        }
    }

    // Display panel tooltips
    setFftAverageDescriptions({}, {});
    m_fpsSlider->setToolTip("FFT refresh rate in frames per second.");
    m_fillSlider->setToolTip("Opacity of the spectrum fill area below the trace.");
    if (m_heatMapBtn) m_heatMapBtn->setToolTip("Colors the spectrum trace by signal strength instead of a single color.");
    if (m_showGridBtn) m_showGridBtn->setToolTip("Show or hide the frequency and dB grid lines on the panadapter.");
    m_gainSlider->setToolTip("Waterfall color gain. Higher values brighten weak signals.");
    m_blackSlider->setToolTip("Waterfall black level. Decrease to darken the noise floor.");
    if (m_autoBlackBtn) m_autoBlackBtn->setToolTip("Automatically adjusts the waterfall black level to match the current noise floor.");
    m_rateSlider->setToolTip("Waterfall rate. 1% = slowest; 100% = fastest.");
    if (m_wfBlankerThreshSlider) m_wfBlankerThreshSlider->setToolTip("Waterfall noise blanking threshold. Higher values blank less.");
    if (m_freqGridSpacingCmb) m_freqGridSpacingCmb->setToolTip("Frequency grid line spacing. Auto adapts to the current span.");
    if (m_freqScaleFontCmb) m_freqScaleFontCmb->setToolTip("Text size of the frequency scale labels. The scale strip grows to fit larger sizes.");
    if (m_colorSchemeCmb) m_colorSchemeCmb->setToolTip("Selects the waterfall color palette.");
    if (m_bgOpacitySlider) m_bgOpacitySlider->setToolTip("Opacity of the background image overlay.");
    if (m_floorEnableBtn) m_floorEnableBtn->setToolTip("Shows a noise floor reference line on the spectrum display.");
    if (m_floorSlider) m_floorSlider->setToolTip("Vertical position of the noise floor reference line (% from top).");

    // No adjustSize() here: toggleDisplayPanel() sizes the panel from the
    // scroll content's hint (clamped to the parent) on every show.
}

// Apply a 3-way auto-black mode to the single cycle button + shared Black slider.
//   0 = Off    → manual black level
//   1 = SW → AetherSDR client-side (software) noise-floor estimate
//   2 = HW → radio's per-tile (hardware) auto-black level (FlexLib AutoBlackLevel)
// The button highlights in either Auto mode and shows the mode name; the slider
// swaps between its manual and auto-offset roles.  When emitSignals is true (a
// user click) it drives the on/off + client/radio-source signals plus the
// matching slider-value signal so the renderer and radio both update.
int SpectrumOverlayMenu::effectiveAutoBlackMode() const
{
    // m_autoBlackMode is the operator's stored INTENT and may legitimately hold
    // HW while attached to a radio that has none; this is that intent masked by
    // the capability. See gui/AutoBlackMode.h — the arithmetic lives there
    // because this class cannot be linked into a test on its own.
    return AutoBlackMode::effective(m_autoBlackMode,
                                    m_radioSideAutoBlackAvailable);
}

void SpectrumOverlayMenu::setRadioSideAutoBlackAvailable(bool available)
{
    if (m_radioSideAutoBlackAvailable == available) {
        return;
    }
    m_radioSideAutoBlackAvailable = available;
    // Intent is NOT rewritten here and no wf* signal is emitted — those reach
    // SpectrumWidget::setWfAutoBlackRadioSide, which writes AppSettings, and a
    // capability is not a choice the operator made. Coercing through them meant
    // one session on an HL2 permanently deleted a Flex user's HW preference.
    // MainWindow applies the same mask to the widget and to the radio push; all
    // this has to do is re-render the button. (#4606)
    applyAutoBlackMode(m_autoBlackMode, /*emitSignals=*/false);
}

void SpectrumOverlayMenu::applyAutoBlackMode(int mode, bool emitSignals)
{
    // Intent keeps the full 0..2 range even while HW is masked off, so coming
    // back to a Flex restores HW without the operator re-selecting it.
    m_autoBlackMode = AutoBlackMode::clampIntent(mode);
    mode = effectiveAutoBlackMode();
    const bool autoOn    = (mode != 0);
    const bool radioSide = (mode == 2);

    // While a pan displays KiwiSDR, the button is a one-shot "Auto" and the slider
    // is the Kiwi floor in dBm (-260..29); the Off/SW/HW cycle must not write its
    // label or 0..100 offset into them. Guarded here at the mutation so every
    // caller (including setRadioSideAutoBlackAvailable, #4606) gets it.
    const bool ownsWidgets =
        AutoBlackMode::ownsSharedWidgets(m_kiwiWaterfallControlMode);
    if (m_autoBlackBtn && ownsWidgets) {
        QSignalBlocker bb(m_autoBlackBtn);
        m_autoBlackBtn->setCheckable(true);
        m_autoBlackBtn->setChecked(autoOn);   // highlight in either Auto mode
        // SW = client-side (software) estimate, HW = radio's (hardware) level —
        // short labels that fit the compact button.
        m_autoBlackBtn->setText(mode == 0 ? "Off" : mode == 1 ? "SW" : "HW");
        m_autoBlackBtn->setToolTip(m_radioSideAutoBlackAvailable
            ? QStringLiteral(
                "Waterfall auto-black (click to cycle):\n"
                "Off = manual black level\n"
                "SW = client-side noise-floor estimate (software)\n"
                "HW = radio's per-tile auto-black level (hardware)")
            : QStringLiteral(
                "Waterfall auto-black (click to cycle):\n"
                "Off = manual black level\n"
                "SW = client-side noise-floor estimate (software)\n"
                "This radio computes no black level of its own, so there is no "
                "hardware option."));
        // Kept in step with the tooltip so the two cannot disagree about whether
        // HW exists.
        m_autoBlackBtn->setAccessibleDescription(m_radioSideAutoBlackAvailable
            ? tr("Cycles the waterfall auto-black mode: off (manual black "
                 "level), software noise-floor estimate, or hardware level.")
            : tr("Cycles the waterfall auto-black mode: off (manual black "
                 "level) or software noise-floor estimate. This radio "
                 "computes no black level of its own."));
    }
    if (m_blackSlider && ownsWidgets) {
        QSignalBlocker bs(m_blackSlider);
        const int v = autoOn ? m_blackAutoOffsetValue : m_blackManualValue;
        m_blackSlider->setValue(v);
        if (m_blackLabel) m_blackLabel->setText(QString::number(v));
        m_blackSlider->setToolTip(autoOn
            ? "Auto-black target offset. 50 = at noise floor; lower = darker, higher = lighter."
            : "Waterfall black level. Decrease to darken the noise floor.");
        m_blackSlider->setAccessibleName(autoOn
            ? tr("Waterfall auto-black offset")
            : tr("Waterfall black level"));
        m_blackSlider->setAccessibleDescription(autoOn
            ? tr("Sets the target offset from the measured noise floor.")
            : tr("Sets the manual waterfall black level."));
    }
    if (emitSignals) {
        emit wfAutoBlackChanged(autoOn);
        emit wfAutoBlackSourceChanged(radioSide);
        if (autoOn) emit wfAutoBlackOffsetChanged(m_blackAutoOffsetValue);
        else        emit wfBlackLevelChanged(m_blackManualValue);
    }
}

void SpectrumOverlayMenu::setFftAverageDescriptions(const QString& average, const QString& weighted)
{
    if (m_avgSlider) {
        m_avgSlider->setToolTip(average.isEmpty()
            ? tr("FFT frame averaging. Higher values smooth the spectrum trace but reduce time resolution.")
            : average);
        m_avgSlider->setAccessibleDescription(average);
    }
    if (m_weightedAvgBtn) {
        m_weightedAvgBtn->setToolTip(weighted.isEmpty()
            ? tr("Weights recent FFT frames more heavily for faster response to signal changes.")
            : weighted);
        m_weightedAvgBtn->setAccessibleDescription(weighted);
    }
}

void SpectrumOverlayMenu::syncDisplaySettings(int avg, int fps, int fillPct,
                                               bool weightedAvg, const QColor& fillColor,
                                               int gain, int black, bool autoBlack,
                                               int autoBlackOffset, int rate,
                                               int floorPos, bool floorEnable,
                                               bool heatMap, int colorScheme,
                                               bool showGrid,
                                               float lineWidth,
                                               bool autoBlackRadioSide,
                                               int renderMode,
                                               int dssFloorDepth,
                                               int dssGain,
                                               const QColor& lineColor,
                                               int dssRowSpan,
                                               int dssTilt,
                                               int dssHistory)
{
    if (!m_avgSlider) return;  // panel not built yet

    QSignalBlocker b1(m_avgSlider), b2(m_fpsSlider), b3(m_fillSlider),
                   b4(m_weightedAvgBtn), b5(m_gainSlider), b6(m_blackSlider),
                   b7(m_autoBlackBtn), b8(m_rateSlider);

    setKiwiWaterfallControlMode(false);

    m_avgSlider->setValue(avg);
    m_avgLabel->setText(QString::number(avg));
    m_fpsSlider->setValue(fps);
    m_fpsLabel->setText(QString::number(fps));
    m_fillSlider->setValue(fillPct);
    m_fillLabel->setText(QString::number(fillPct));
    m_weightedAvgBtn->setChecked(weightedAvg);
    m_fillColor = fillColor;
    panmenu::skin(m_fillColorBtn, colorPickerBtnStyle(fillColor.name()), panmenu::swatchSheet(fillColor.name()));
    m_lineColor = lineColor;
    if (m_lineColorBtn)
        panmenu::skin(m_lineColorBtn, colorPickerBtnStyle(lineColor.name()), panmenu::swatchSheet(lineColor.name()));
    m_gainSlider->setValue(gain);
    m_gainLabel->setText(QString::number(gain));
    m_blackManualValue     = black;
    m_blackAutoOffsetValue = autoBlackOffset;
    // Reflect the persisted 3-way auto-black mode on the cycle button + slider.
    // (m_blackManualValue / m_blackAutoOffsetValue were just set above; the
    // helper picks the right one for the mode and updates the label/tooltip.)
    const int abMode = !autoBlack ? 0 : (autoBlackRadioSide ? 2 : 1);
    applyAutoBlackMode(abMode, /*emitSignals=*/false);
    syncWfLineDuration(rate);

    if (m_floorSlider) {
        QSignalBlocker bf(m_floorSlider), be(m_floorEnableBtn);
        m_floorSlider->setValue(floorPos);
        m_floorLabel->setText(QString::number(floorPos));
        m_floorEnableBtn->setChecked(floorEnable);
        m_floorSlider->setEnabled(floorEnable);
    }
    if (m_heatMapBtn) {
        QSignalBlocker bh(m_heatMapBtn);
        m_heatMapBtn->setChecked(heatMap);
    }
    if (m_showGridBtn) {
        QSignalBlocker bg(m_showGridBtn);
        m_showGridBtn->setChecked(showGrid);
    }
    if (m_lineWidthSlider) {
        QSignalBlocker blw(m_lineWidthSlider);
        int sliderVal = std::clamp(static_cast<int>(lineWidth / 0.5f), 0, 10);
        m_lineWidthSlider->setValue(sliderVal);
        m_lineWidthLabel->setText(sliderVal == 0 ? "Off" : QString::number(sliderVal * 0.5f, 'f', 1));
    }
    if (m_colorSchemeCmb) {
        QSignalBlocker bc(m_colorSchemeCmb);
        m_colorSchemeCmb->setCurrentIndex(colorScheme);
    }
    if (m_renderModeCmb) {
        QSignalBlocker br(m_renderModeCmb);
        m_renderModeCmb->setCurrentIndex(renderMode);
    }
    if (m_dssFloorSlider) {
        QSignalBlocker bf(m_dssFloorSlider);
        m_dssFloorSlider->setValue(dssFloorDepth);
        if (m_dssFloorLabel) m_dssFloorLabel->setText(QString::number(dssFloorDepth));
    }
    if (m_dssGainSlider) {
        QSignalBlocker bc(m_dssGainSlider);
        m_dssGainSlider->setValue(dssGain);
        if (m_dssGainLabel) m_dssGainLabel->setText(QString::number(dssGain));
    }
    if (m_dssRowSpanSlider) {
        QSignalBlocker bs(m_dssRowSpanSlider);
        m_dssRowSpanSlider->setValue(dssRowSpan);
        if (m_dssRowSpanLabel) {
            m_dssRowSpanLabel->setText(QString::number(dssRowSpan));
        }
    }
    if (m_dssTiltSlider) {
        QSignalBlocker bt(m_dssTiltSlider);
        m_dssTiltSlider->setValue(dssTilt);
        m_dssTiltLabel->setText(QString::number(dssTilt));
    }
    if (m_dssHistorySlider) {
        QSignalBlocker bh(m_dssHistorySlider);
        m_dssHistorySlider->setValue(dssHistory);
        m_dssHistoryLabel->setText(QString::number(dssHistory));
    }
}

void SpectrumOverlayMenu::setDssRowSpanSupported(bool supported)
{
    if (!m_dssRowSpanSlider || m_dssRowSpanSupported == supported) {
        return;
    }
    m_dssRowSpanSupported = supported;
    m_dssRowSpanSlider->setEnabled(supported);
    if (m_dssRowSpanLabel) {
        m_dssRowSpanLabel->setEnabled(supported);
    }
    if (m_dssRowSpanTitle) {
        m_dssRowSpanTitle->setEnabled(supported);
    }
    if (m_dssHistorySlider) {
        m_dssHistorySlider->setEnabled(supported);
        m_dssHistoryLabel->setEnabled(supported);
        m_dssHistoryTitle->setEnabled(supported);
        m_dssHistorySlider->setToolTip(supported
            ? tr("How far back in time the 3D view reaches.\n100 = the shortest "
                 "view; 400 = four times as long.\nMore history uses more of "
                 "the graphics card.")
            : tr("Unavailable: the 3D view is drawn without the graphics card, "
                 "which\nis too slow for more history."));
        m_dssHistorySlider->setAccessibleDescription(supported
            ? tr("How far back in time the 3D view reaches, in percent of the "
                 "shortest view. More history uses more of the graphics card.")
            : tr("Unavailable: the 3D view is drawn without the graphics card, "
                 "which is too slow for more history."));
    }
    m_dssRowSpanSlider->setToolTip(supported
        ? QStringLiteral(
              "3D surface width: how far the nearest traces overhang the plot "
              "edges,\nusing spectrum the radio sends from outside the "
              "panadapter.\nHigher = the empty wedges beside the surface close "
              "from the front;\n0 = the classic narrowing trapezoid. Limited "
              "by how much\noffscreen spectrum the source actually provides.")
        : QStringLiteral(
              "Unavailable: the 3D view is on the CPU fallback, which always "
              "draws\nthe narrowing trapezoid. The GPU mesh path this control "
              "drives\nneeds float (RGBA16F) textures, which this system's "
              "graphics\ndriver does not report."));
    m_dssRowSpanSlider->setAccessibleDescription(supported
        ? tr("How far the nearest 3D traces overhang the plot edges, using "
             "spectrum from outside the panadapter. 0 keeps the classic "
             "narrowing trapezoid.")
        : tr("Unavailable: the 3D view is drawn without the graphics card, "
             "which always draws the narrowing trapezoid."));
}

void SpectrumOverlayMenu::setKiwiWaterfallControlMode(bool kiwiMode)
{
    m_kiwiWaterfallControlMode = kiwiMode;
    std::optional<QSignalBlocker> gainBlocker;
    std::optional<QSignalBlocker> blackBlocker;
    std::optional<QSignalBlocker> rateBlocker;
    std::optional<QSignalBlocker> autoBlocker;
    if (m_gainSlider) {
        gainBlocker.emplace(m_gainSlider);
    }
    if (m_blackSlider) {
        blackBlocker.emplace(m_blackSlider);
    }
    if (m_rateSlider) {
        rateBlocker.emplace(m_rateSlider);
    }
    if (m_autoBlackBtn) {
        autoBlocker.emplace(m_autoBlackBtn);
    }
    if (m_gainTitleLabel) {
        m_gainTitleLabel->setText(kiwiMode
            ? QStringLiteral("WF Ceiling:")
            : QStringLiteral("WtrFall Gain:"));
    }
    if (m_blackTitleLabel) {
        m_blackTitleLabel->setText(kiwiMode
            ? QStringLiteral("WF Floor:")
            : QStringLiteral("Black Level:"));
    }
    if (m_gainSlider) {
        m_gainSlider->setRange(kiwiMode ? -259 : 0, kiwiMode ? 30 : 100);
        m_gainSlider->setToolTip(kiwiMode
            ? "KiwiSDR waterfall ceiling dBm. Auto sets this from the row's 98th percentile plus 30 dB."
            : "Waterfall color gain.");
        m_gainSlider->setAccessibleName(kiwiMode
            ? tr("KiwiSDR waterfall ceiling")
            : tr("Waterfall color gain"));
        m_gainSlider->setAccessibleDescription(kiwiMode
            ? tr("Sets the maximum KiwiSDR waterfall display level in dBm.")
            : tr("Sets the waterfall color gain from 0 to 100."));
    }
    if (m_blackSlider) {
        m_blackSlider->setRange(kiwiMode ? -260 : 0, kiwiMode ? 29 : 100);
        m_blackSlider->setToolTip(kiwiMode
            ? "KiwiSDR waterfall floor dBm. Auto sets this from the median row level minus 10 dB."
            : (m_autoBlackBtn && m_autoBlackBtn->isChecked()
                   ? "Auto-black target offset. 50 = at noise floor; lower = darker, higher = lighter."
                   : "Waterfall black level. Decrease to darken the noise floor."));
        // Set the accessible name unconditionally in both modes (like the gain
        // and rate sliders) so a kiwi->flex switch never leaves a stale name.
        // The flex-mode name mirrors applyAutoBlackMode's auto-on/off wording;
        // applyAutoBlackMode still refreshes it as the mode cycles.
        if (kiwiMode) {
            m_blackSlider->setAccessibleName(tr("KiwiSDR waterfall floor"));
            m_blackSlider->setAccessibleDescription(
                tr("Sets the minimum KiwiSDR waterfall display level in dBm."));
        } else {
            const bool autoOn = (m_autoBlackMode != 0);
            m_blackSlider->setAccessibleName(autoOn
                ? tr("Waterfall auto-black offset")
                : tr("Waterfall black level"));
            m_blackSlider->setAccessibleDescription(autoOn
                ? tr("Sets the target offset from the measured noise floor.")
                : tr("Sets the manual waterfall black level."));
        }
    }
    if (m_rateSlider) {
        m_rateSlider->setRange(kiwiMode ? 0 : WF_RATE_SLIDER_MIN,
                               kiwiMode ? kKiwiSdrWaterfallRateMax
                                        : WF_RATE_SLIDER_MAX);
        m_rateSlider->setToolTip(kiwiMode
            ? "KiwiSDR waterfall rate. Auto follows the Flex waterfall rate."
            : "Waterfall rate.");
        m_rateSlider->setAccessibleName(kiwiMode
            ? tr("KiwiSDR waterfall rate")
            : tr("Waterfall rate"));
        m_rateSlider->setAccessibleDescription(kiwiMode
            ? tr("Zero follows the Flex waterfall rate; values 1 to 4 request a fixed KiwiSDR rate.")
            : tr("Sets the waterfall row update rate."));
    }
    if (m_autoBlackBtn) {
        m_autoBlackBtn->setToolTip(kiwiMode
            ? "Apply the KiwiSDR automatic waterfall floor and ceiling scale."
            : "Use the measured noise floor for waterfall black level.");
        // The non-Kiwi wording tracks the capability gate, like the tooltip:
        // announcing a hardware position a screen-reader user cannot reach is
        // worse than not mentioning it. (#4606)
        m_autoBlackBtn->setAccessibleDescription(kiwiMode
            ? tr("Applies the computed KiwiSDR waterfall floor and ceiling levels.")
            : (m_radioSideAutoBlackAvailable
                ? tr("Cycles the waterfall auto-black mode: off (manual black "
                     "level), software noise-floor estimate, or hardware level.")
                : tr("Cycles the waterfall auto-black mode: off (manual black "
                     "level) or software noise-floor estimate. This radio "
                     "computes no black level of its own.")));
        if (kiwiMode) {
            m_autoBlackBtn->setCheckable(true);
            m_autoBlackBtn->setText("Auto");
        } else {
            applyAutoBlackMode(m_autoBlackMode, /*emitSignals=*/false);
        }
    }
}

void SpectrumOverlayMenu::syncKiwiWaterfallSettings(int minDbm, int maxDbm,
                                                    bool autoScale, int rate)
{
    if (!m_gainSlider || !m_blackSlider || !m_rateSlider) {
        return;
    }

    const int clampedMin = std::clamp(minDbm, -260, 29);
    const int clampedMax = std::clamp(maxDbm, clampedMin + 1, 30);
    const int clampedRate = std::clamp(rate, 0, kKiwiSdrWaterfallRateMax);
    QSignalBlocker b1(m_gainSlider), b2(m_blackSlider),
                   b3(m_rateSlider), b4(m_autoBlackBtn);

    setKiwiWaterfallControlMode(true);

    m_gainSlider->setValue(clampedMax);
    m_gainLabel->setText(kiwiWaterfallDbText(clampedMax));
    m_blackSlider->setValue(clampedMin);
    m_blackLabel->setText(kiwiWaterfallDbText(clampedMin));
    m_autoBlackBtn->setChecked(autoScale);
    m_rateSlider->setValue(clampedRate);
    m_rateLabel->setText(kiwiWaterfallRateText(clampedRate));
}

void SpectrumOverlayMenu::clearKiwiWaterfallAutoButtonState()
{
    if (!m_kiwiWaterfallControlMode || !m_autoBlackBtn) {
        return;
    }

    QSignalBlocker blocker(m_autoBlackBtn);
    m_autoBlackBtn->setChecked(false);
}

void SpectrumOverlayMenu::syncNoiseFloorPosition(int pos)
{
    if (!m_floorSlider) return;

    const int clamped = std::clamp(pos, 1, 99);
    QSignalBlocker block(m_floorSlider);
    m_floorSlider->setValue(clamped);
    if (m_floorLabel) {
        m_floorLabel->setText(QString::number(clamped));
    }
}

void SpectrumOverlayMenu::syncPanProcessingSettings(int avg, int fps,
                                                     bool weightedAvg)
{
    if (!m_avgSlider || !m_fpsSlider || !m_weightedAvgBtn) {
        return;
    }

    const QSignalBlocker avgBlocker(m_avgSlider);
    const QSignalBlocker fpsBlocker(m_fpsSlider);
    const QSignalBlocker weightedBlocker(m_weightedAvgBtn);
    m_avgSlider->setValue(avg);
    m_avgLabel->setText(QString::number(avg));
    m_fpsSlider->setValue(fps);
    m_fpsLabel->setText(QString::number(fps));
    m_weightedAvgBtn->setChecked(weightedAvg);
}

void SpectrumOverlayMenu::syncDssFloorDepth(int dB)
{
    if (!m_dssFloorSlider) {
        return;
    }

    const int clamped = std::clamp(dB, 0, 24);
    QSignalBlocker block(m_dssFloorSlider);
    m_dssFloorSlider->setValue(clamped);
    if (m_dssFloorLabel) {
        m_dssFloorLabel->setText(QString::number(clamped));
    }
}

void SpectrumOverlayMenu::syncWfLineDuration(int rate)
{
    if (!m_rateSlider || !m_rateLabel) {
        return;
    }
    if (m_kiwiWaterfallControlMode) {
        return;
    }

    QSignalBlocker blocker(m_rateSlider);
    const int sliderValue = lineDurationToRateSliderValue(rate);
    m_rateSlider->setValue(sliderValue);
    m_rateLabel->setText(rateSliderLabelText(sliderValue));
}

void SpectrumOverlayMenu::syncLinkPanDisplayRates(bool on)
{
    if (!m_linkRatesBtn) {
        return;
    }
    const QSignalBlocker blocker(m_linkRatesBtn);
    m_linkRatesBtn->setChecked(on);
}

void SpectrumOverlayMenu::showWfScrollbackState(bool on)
{
    m_wfScrollbackBtn->setText(on ? tr("On") : tr("Off"));
    m_wfScrollbackSlider->setEnabled(on);
    const QString description = on
        ? tr("Minutes of waterfall history to keep, 1 to 20.")
        : tr("Unavailable while Scrollback is off. The length is kept.");
    m_wfScrollbackSlider->setAccessibleDescription(description);
    m_wfScrollbackSlider->setToolTip(description);
}

void SpectrumOverlayMenu::syncWaterfallScrollback(bool on, int minutes)
{
    if (!m_wfScrollbackBtn || !m_wfScrollbackSlider) {
        return;
    }
    const QSignalBlocker blockButton(m_wfScrollbackBtn);
    const QSignalBlocker blockSlider(m_wfScrollbackSlider);
    m_wfScrollbackBtn->setChecked(on);
    m_wfScrollbackSlider->setValue(minutes);
    m_wfScrollbackLabel->setText(scrollbackMinutesText(minutes));
    showWfScrollbackState(on);
}

void SpectrumOverlayMenu::syncExtraDisplaySettings(bool blankerOn, float blankerThresh,
                                                    int bgOpacity,
                                                    int freqGridSpacingKhz,
                                                    const QColor& bgFillColor,
                                                    int freqScaleFontPt,
                                                    int fftSmoothing,
                                                    int fftDecombHz)
{
    if (m_decombHzSlider) {
        QSignalBlocker b(m_decombHzSlider);
        m_decombHzSlider->setValue(fftDecombHz);
        if (m_decombHzLabel)
            m_decombHzLabel->setText(offOrValueText(m_decombHzSlider->value()));
    }
    if (m_smoothSlider) {
        QSignalBlocker b(m_smoothSlider);
        m_smoothSlider->setValue(fftSmoothing);
        if (m_smoothLabel)
            m_smoothLabel->setText(offOrValueText(m_smoothSlider->value()));
    }
    if (m_freqGridSpacingCmb) {
        QSignalBlocker b(m_freqGridSpacingCmb);
        int idx = m_freqGridSpacingCmb->findData(freqGridSpacingKhz);
        if (idx >= 0) m_freqGridSpacingCmb->setCurrentIndex(idx);
        else          m_freqGridSpacingCmb->setCurrentIndex(0);  // Auto
    }
    if (m_freqScaleFontCmb) {
        QSignalBlocker b(m_freqScaleFontCmb);
        int idx = m_freqScaleFontCmb->findData(freqScaleFontPt);
        m_freqScaleFontCmb->setCurrentIndex(idx >= 0 ? idx : 0);  // 8 pt default
    }
    if (m_wfBlankerBtn) {
        QSignalBlocker b(m_wfBlankerBtn);
        m_wfBlankerBtn->setChecked(blankerOn);
        m_wfBlankerBtn->setText(blankerOn ? "On" : "Off");
    }
    if (m_wfBlankerThreshSlider) {
        QSignalBlocker b(m_wfBlankerThreshSlider);
        int sliderVal = static_cast<int>((blankerThresh - 1.0f) * 100.0f);
        m_wfBlankerThreshSlider->setValue(sliderVal);
        if (m_wfBlankerThreshLabel)
            m_wfBlankerThreshLabel->setText(QString::number(blankerThresh, 'f', 2));
    }
    if (m_bgOpacitySlider) {
        QSignalBlocker b(m_bgOpacitySlider);
        m_bgOpacitySlider->setValue(bgOpacity);
        if (m_bgOpacityLabel)
            m_bgOpacityLabel->setText(QString::number(bgOpacity));
    }
    if (m_bgFillColorBtn && bgFillColor.isValid()) {
        panmenu::skin(m_bgFillColorBtn, QStringLiteral(
            "QPushButton { background: %1; border: 1px solid #2a3a4d; border-radius: 2px; }"
            "QPushButton:hover { border: 1px solid #00b4d8; }").arg(bgFillColor.name()),
            panmenu::swatchSheet(bgFillColor.name()));
    }
}

void SpectrumOverlayMenu::toggleDisplayPanel()
{
    bool wasVisible = m_displayPanelVisible;
    hideAllSubPanels();
    if (!wasVisible) {
        m_displayPanelVisible = true;
        layoutDisplayPanel();
        m_displayPanel->raise();
        m_displayPanel->show();
        panmenu::skin(m_menuBtns[kBtnDisplay], kMenuBtnActive, panmenu::openKeySheet(11));
    }
}

void SpectrumOverlayMenu::layoutDisplayPanel()
{
    if (!m_displayPanel || !m_displayScroll || !m_displayScroll->widget()) {
        return;
    }

    // Size from the scroll content's hint — QScrollArea::sizeHint() is
    // font-metric-capped, not content-sized — then clamp to the current parent
    // height so short or subsequently resized windows scroll instead of clip.
    const QSize contentHint = m_displayScroll->widget()->sizeHint();
    const QWidget* host = m_displayPanel->parentWidget();
    const int hostHeight = host ? host->height() : contentHint.height() + 2;
    const int scrollBarExtent = m_displayPanel->style()->pixelMetric(
        QStyle::PM_ScrollBarExtent, nullptr, m_displayScroll);
    const QSize panelSize = constrainedDisplayPanelSize(
        contentHint, hostHeight - m_topLimit, scrollBarExtent);

    m_displayPanel->resize(panelSize);
    const int menuBottom = y() + height();
    const int panelY = constrainedDisplayPanelTop(
        menuBottom, panelSize.height(), hostHeight, m_topLimit);
    m_displayPanel->move(x() + width(), panelY);
}

// The slider shows the EFFECTIVE gain while the loop is armed, but is also how
// the operator sets the baseline; dragging it would store the new baseline yet
// echo back baseline-minus-held. So while Auto owns the gain the slider is a
// read-only readout; untick Auto to change the ceiling (#5354).
void SpectrumOverlayMenu::applyAutoRfGainToSlider(bool autoOn)
{
    if (!m_rfGainSlider) {
        return;
    }
    const bool armed = autoOn && m_autoRfGainCheck && m_autoRfGainCheck->isVisible();
    m_rfGainSlider->setEnabled(!armed);
    if (!armed) {
        applyRfGainRangeText();
        return;
    }
    // THE REASON ON THE ACCESSIBLE CHANNEL FIRST, then the tooltip: a tooltip
    // never reaches a screen reader (#5262 M3a doctrine, #4896), and
    // tools/check_a11y.py enforces the pairing within 12 lines.
    m_rfGainSlider->setAccessibleDescription(
        tr("Read-only while automatic RF gain is on. Shows what the radio is "
           "running: your setting minus whatever the automatic loop is holding "
           "down. Untick Auto to change it."));
    m_rfGainSlider->setToolTip(QStringLiteral(
        "RF Gain — read-only while Auto is on.\n"
        "This shows what the radio is running: your setting minus "
        "whatever Auto is holding down.\n"
        "Untick Auto to change it."));
}

// Both channels describe the range the backend published (setRfGainRange), so a
// radio whose range is not Flex's is not described as Flex's (#5943).
void SpectrumOverlayMenu::applyRfGainRangeText()
{
    const int low = m_rfGainSlider->minimum();
    const int high = m_rfGainSlider->maximum();
    const int step = m_rfGainSlider->singleStep();
    const QString unitWord = m_rfGainUnitSuffix.trimmed().isEmpty()
        ? QStringLiteral("step") : m_rfGainUnitSuffix.trimmed();
    m_rfGainSlider->setAccessibleDescription(
        tr("RF gain, %1 to %2 %3, in steps of %4.")
            .arg(low).arg(high).arg(unitWord).arg(step));
    m_rfGainSlider->setToolTip(
        QString("RF Gain: %1%2 to %3%4%2 (%5%2 steps)\n"
                "Range and step are reported by the radio.")
            .arg(low).arg(unitWord).arg(high > 0 ? "+" : "").arg(high).arg(step));
}

void SpectrumOverlayMenu::setAutoRfGainAvailable(bool available)
{
    if (m_frontEndIndicator) {
        m_frontEndIndicator->setVisible(available);
    }
    if (m_autoRfGainCheck) {
        m_autoRfGainCheck->setVisible(available);
    }
    // A family that does not have the loop must never inherit a disabled
    // slider from one that did — a radio swap would otherwise leave the
    // operator's only gain control dead with nothing on screen explaining it.
    if (!available) {
        applyAutoRfGainToSlider(false);
        // And the box must not be hidden with a refusal still written on it.
        // The description and tooltip survive setVisible(false), so a swap to a
        // family with no loop would park the previous radio's declined text on
        // a control that reappears later belonging to something else.
        setAutoRfGainRefusalDescription(QString());
    }
}

void SpectrumOverlayMenu::setFrontEndOverload(const AetherSDR::FrontEndOverload& state)
{
    if (m_frontEndIndicator) {
        m_frontEndIndicator->setState(state);
    }
}

void SpectrumOverlayMenu::setAutoRfGainRefusalDescription(const QString& why)
{
    if (!m_autoRfGainCheck) {
        return;
    }
    // The accessible description (what just happened), not the name (what it is).
    // Empty clears it and restores the help tooltip, so a stale refusal is never
    // read over a control that has since armed (#5395).
    m_autoRfGainCheck->setAccessibleDescription(why);
    m_autoRfGainCheck->setToolTip(why.isEmpty() ? autoRfGainHelpToolTip() : why);
}

void SpectrumOverlayMenu::announceAutoRfGainRefusal(const QString& why)
{
    if (!m_autoRfGainCheck || why.isEmpty() || !QAccessible::isActive()) {
        return;
    }
    // Announced, because AT clients don't read a description that changes under
    // focus and the operator is still on the box. Polite so it queues. Kept apart
    // from setAutoRfGainRefusalDescription: every pan carries a copy of this
    // radio-wide control, so MainWindow announces once, on the active pan.
    QAccessibleAnnouncementEvent ev(m_autoRfGainCheck, why);
    ev.setPoliteness(QAccessible::AnnouncementPoliteness::Polite);
    QAccessible::updateAccessibility(&ev);
}

void SpectrumOverlayMenu::setAutoRfGainEnabled(bool on)
{
    if (!m_autoRfGainCheck) {
        return;
    }
    // Every route to "armed" passes through here (operator retry, Hl2Backend's
    // connect-time restore, MainWindow's capability push), so the stale refusal is
    // cleared here. It must precede the already-there return below: on a retry
    // the box is already checked, so that return fires.
    if (on) {
        setAutoRfGainRefusalDescription(QString());
    }
    if (m_autoRfGainCheck->isChecked() == on) {
        // Already there, but the slider may not be: this is also the path a
        // REFUSED arm takes when the operator's click had already unticked and
        // re-ticked, and the readout state has to end up matching regardless.
        applyAutoRfGainToSlider(on);
        return;
    }
    // A backend may DECLINE to arm (an RF Gain baseline above its arming
    // ceiling). The checkbox has to be able to come back down without that
    // looking like the operator unticking it, so
    // this path must not emit.
    QSignalBlocker b(m_autoRfGainCheck);
    m_autoRfGainCheck->setChecked(on);
    applyAutoRfGainToSlider(on);
}

void SpectrumOverlayMenu::setWnbAvailability(bool hasRadioDsp, bool supported)
{
    m_wnbRow->setVisible(hasRadioDsp || supported);
    m_wnbRow->setEnabled(supported);
    const QString reason = tr("Wideband noise blanker is unavailable on this radio.");
    m_wnbBtn->setToolTip(supported
        ? tr("Suppresses correlated impulse noise across the panadapter bandwidth.") : reason);
    m_wnbSlider->setToolTip(supported
        ? tr("Adjusts WNB threshold. Higher values blank more aggressively.") : reason);
    m_wnbRow->setToolTip(supported ? QString() : reason);
    m_wnbBtn->setAccessibleDescription(m_wnbBtn->toolTip());
    m_wnbSlider->setAccessibleDescription(m_wnbSlider->toolTip());
    m_wnbRow->setAccessibleDescription(m_wnbRow->toolTip());
}

void SpectrumOverlayMenu::setNotchesSupported(bool supported)
{
    if (m_notchesSupported == supported)
        return;
    m_notchesSupported = supported;
    // Through the layout rather than a bare setVisible: the layout loop assigns
    // every button's position and visibility, so a direct hide here would be
    // undone by the next relayout and the button would flicker back.
    updateLayout();
}

void SpectrumOverlayMenu::setDaxStreamsAvailable(bool available)
{
    // The button lives in the menu row and the panel is a popup off it, so both
    // have to go — hiding only the button would leave the panel reachable if it
    // were already open when the capability changed.
    // Through the layout rather than a bare setVisible, for the reason
    // setNotchesSupported() gives: updateLayout() re-applies every button's
    // visibility on each expand/collapse, so a direct hide here was undone by
    // the next toggle — and a direct SHOW put the DAX button on a collapsed
    // menu with every other button hidden.
    const bool changed = m_daxStreamsAvailable != available;
    m_daxStreamsAvailable = available;
    if (changed) {
        updateLayout();
    }
    if (!available && m_daxPanel) {
        m_daxPanel->hide();
        m_daxPanelVisible = false;
    }
}

void SpectrumOverlayMenu::syncWnbState(bool on, int level, bool updating)
{
    QSignalBlocker b1(m_wnbBtn), b2(m_wnbSlider);
    Q_UNUSED(updating);
    m_wnbBtn->setChecked(on);
    m_wnbSlider->setValue(level);
    m_wnbLabel->setText(QString::number(level));
}

void SpectrumOverlayMenu::setRfGain(int gain)
{
    QSignalBlocker b(m_rfGainSlider);
    m_rfGainSlider->setValue(gain);
    m_rfGainLabel->setText(QString("%1%2").arg(gain).arg(m_rfGainUnitSuffix));
    m_lastEmittedRfGain = gain;  // keep emit-dedupe in sync with external updates
}

void SpectrumOverlayMenu::setRfGainRange(int low, int high, int step,
                                         const QString& unitSuffix)
{
    if (!m_rfGainSlider) return;
    m_rfGainUnitSuffix = unitSuffix;
    QSignalBlocker b(m_rfGainSlider);
    m_rfGainSlider->setRange(low, high);
    m_rfGainSlider->setSingleStep(step);
    m_rfGainSlider->setPageStep(step);
    m_rfGainSlider->setTickInterval(step);
    // The unit comes from the backend, so the text cannot hardcode "dB" either.
    // While Auto is armed the slider carries the read-only reason instead.
    if (m_rfGainSlider->isEnabled()) {
        applyRfGainRangeText();
    }
    // Re-render the readout in the new unit, or the number keeps the previous
    // radio's suffix until the operator next moves the slider.
    if (m_rfGainLabel) {
        m_rfGainLabel->setText(
            QString("%1%2").arg(m_rfGainSlider->value()).arg(m_rfGainUnitSuffix));
    }
}

// ── Discrete receive front-end stages ────────────────────────────────────────
//
// Cycling buttons, not sliders. These are named positions with no numeric
// relationship — "OFF / P.AMP1 / P.AMP2" is not a scale, and a slider over it
// invites the reading that P.AMP2 is twice P.AMP1. The button shows where the
// control IS and clicking advances one position, wrapping at the end.
void SpectrumOverlayMenu::setPreampLabels(const QStringList& labels)
{
    m_preampLabels = labels;
    if (m_preampStep >= labels.size())
        m_preampStep = 0;
    refreshFrontEndButtons();
}

void SpectrumOverlayMenu::setPreampStep(int step)
{
    m_preampStep = std::clamp(step, 0, std::max(0, static_cast<int>(m_preampLabels.size()) - 1));
    refreshFrontEndButtons();
}

void SpectrumOverlayMenu::setAttenuatorLabels(const QStringList& labels)
{
    m_attenuatorLabels = labels;
    if (m_attenuatorStep >= labels.size())
        m_attenuatorStep = 0;
    refreshFrontEndButtons();
}

void SpectrumOverlayMenu::setAttenuatorStep(int step)
{
    m_attenuatorStep =
        std::clamp(step, 0, std::max(0, static_cast<int>(m_attenuatorLabels.size()) - 1));
    refreshFrontEndButtons();
}

void SpectrumOverlayMenu::refreshFrontEndButtons()
{
    if (!m_preampRow || !m_attenuatorRow)
        return;

    const auto apply = [](QWidget* row, QPushButton* btn, const QStringList& labels,
                          int step, const QString& what, const QString& unavailable = {}) {
        const bool available = labels.size() > 1;
        const bool present = available || (labels.size() == 1 && !unavailable.isEmpty());
        btn->setEnabled(available);
        row->setVisible(present);
        if (!present)
            return;
        const QString position = labels.at(std::clamp(step, 0, static_cast<int>(labels.size()) - 1));
        btn->setText(position);
        // Lit when it is doing something. Position 0 is the off position by the
        // convention the backend publishes its label list in.
        QSignalBlocker b(btn);
        btn->setChecked(step > 0);
        btn->setToolTip(!available ? unavailable : QStringLiteral("Receive %1 — %2.\nClick to step through: %3")
                            .arg(what, position, labels.join(" / ")));
        btn->setAccessibleDescription(btn->toolTip());
    };

    apply(m_preampRow, m_preampBtn, m_preampLabels, m_preampStep,
          QStringLiteral("preamp"));
    apply(m_attenuatorRow, m_attenuatorBtn, m_attenuatorLabels, m_attenuatorStep,
          QStringLiteral("attenuator"), tr("Attenuation is unavailable at the current receive frequency."));
}

// The buttons do not own their state: a click emits the request and they
// repaint from the index the backend reports.
void SpectrumOverlayMenu::setScopeModeLabels(const QStringList& labels)
{
    if (labels == m_scopeModeLabels && m_scopeModeBtns.size() == labels.size()) {
        return;
    }
    m_scopeModeLabels = labels;
    rebuildScopeModeButtons();
}

void SpectrumOverlayMenu::setScopeModeIndex(int index)
{
    m_scopeModeIndex = index;
    refreshScopeModeButtons();
}

void SpectrumOverlayMenu::setRadioFamily(const QString& family)
{
    if (family == m_radioFamily) {
        return;
    }
    m_radioFamily = family;
    refreshScopeModeButtons();
}

void SpectrumOverlayMenu::rebuildScopeModeButtons()
{
    if (!m_scopeModeRow || !m_scopeModeLayout) {
        return;
    }
    qDeleteAll(m_scopeModeBtns);
    m_scopeModeBtns.clear();
    // A radio with no choice publishes the one mode it has; show that mode
    // dimmed, not three buttons it does not offer.
    const QStringList labels = !m_scopeModeLabels.isEmpty()
        ? m_scopeModeLabels : QStringList{tr("Center"), tr("Scroll-F"), tr("Fixed")};
    for (int i = 0; i < labels.size(); ++i) {
        auto* btn = new QPushButton(labels.at(i));
        btn->setCheckable(true);
        btn->setFixedHeight(20);
        QString slug = labels.at(i).toLower();
        slug.remove(QLatin1Char('-'));
        slug.remove(QLatin1Char(' '));
        btn->setObjectName(QStringLiteral("displayScopeMode_%1").arg(slug));
        btn->setAccessibleName(tr("Scope mode %1").arg(labels.at(i)));
        m_scopeModeLayout->addWidget(btn, 1);
        m_scopeModeBtns.append(btn);
        connect(btn, &QPushButton::clicked, this, [this, i] {
            // Undo the checked state Qt gave the click; the backend's answer lights it.
            refreshScopeModeButtons();
            if (i != m_scopeModeIndex) {
                emit scopeModeChanged(i);
            }
        });
    }
    refreshScopeModeButtons();
}

void SpectrumOverlayMenu::refreshScopeModeButtons()
{
    if (!m_scopeModeRow) {
        return;
    }
    // Shown for the Icom family only (a maintainer-ruled exception to
    // dim-never-hide); within it the backend's label list decides: fewer than
    // two = an Icom whose model or firmware has no choice, dimmed with the
    // reason; two or more = the choice.
    m_scopeModeRow->setVisible(m_radioFamily.compare(QLatin1String("icom"),
                                                     Qt::CaseInsensitive) == 0);
    const bool available = m_scopeModeLabels.size() > 1;
    const QString reason = available ? QString{}
        : tr("Scope mode selection is unavailable for this radio or firmware.");
    m_scopeModeRow->setEnabled(available);
    m_scopeModeRow->setAccessibleDescription(reason);
    for (int i = 0; i < m_scopeModeBtns.size(); ++i) {
        QSignalBlocker b(m_scopeModeBtns[i]);
        m_scopeModeBtns[i]->setChecked(available && i == m_scopeModeIndex);
        m_scopeModeBtns[i]->setAccessibleDescription(reason);
        m_scopeModeBtns[i]->setToolTip(available ? m_scopeModeRow->toolTip() : reason);
    }
}

void SpectrumOverlayMenu::setLoopState(bool loopA, bool loopB)
{
    if (!m_loopABtn || !m_loopBBtn)
        return;
    QSignalBlocker b1(m_loopABtn), b2(m_loopBBtn);
    m_loopABtn->setChecked(loopA);
    m_loopBBtn->setChecked(loopB);
}

void SpectrumOverlayMenu::setRadioCapabilities(ModelCapabilities caps)
{
    const bool bandCapabilitiesChanged =
        m_radioCapabilities.has4Meters != caps.has4Meters
        || m_radioCapabilities.has2Meters != caps.has2Meters;
    const bool loopCapabilitiesChanged =
        m_radioCapabilities.hasLoopA != caps.hasLoopA
        || m_radioCapabilities.hasLoopB != caps.hasLoopB;
    if (!bandCapabilitiesChanged && !loopCapabilitiesChanged) {
        return;  // No change — skip the rebuild.
    }
    m_radioCapabilities = caps;
    updateLoopButtonVisibility();
    if (!bandCapabilitiesChanged)
        return;
    // Delegate to setXvtrBands which already handles the full rebuild;
    // pass the cached XVTR list so we don't lose configured external
    // transverters when the model capability flags change.
    setXvtrBands(m_lastXvtrBands);
}

void SpectrumOverlayMenu::setDeclaredBands(
    const QStringList& bands, const QVector<DeclaredBandRange>& ranges)
{
    if (bands == m_declaredBands && ranges == m_declaredBandRanges)
        return;  // No change — skip the rebuild.
    m_declaredBands = bands;
    m_declaredBandRanges = ranges;
    // Same full-rebuild delegation as a capability change (above).
    setXvtrBands(m_lastXvtrBands);
}

void SpectrumOverlayMenu::updateLoopButtonVisibility()
{
    const bool showLoopA = m_radioCapabilities.hasLoopA;
    const bool showLoopB = m_radioCapabilities.hasLoopB;
    const bool canSelectLoop = isLoopSelectableRxAntenna(currentRxAntennaToken());
    if (m_loopABtn) {
        if (!showLoopA) {
            QSignalBlocker blocker(m_loopABtn);
            m_loopABtn->setChecked(false);
        }
        m_loopABtn->setVisible(showLoopA);
        m_loopABtn->setEnabled(showLoopA && canSelectLoop);
        m_loopABtn->setToolTip(canSelectLoop
            ? QStringLiteral("Toggle the LoopA receive loop/preselector path for this panadapter.")
            : QStringLiteral("LoopA requires RX ANT set to ANT1 or ANT2."));
        m_loopABtn->setAccessibleDescription(m_loopABtn->toolTip());
    }
    if (m_loopBBtn) {
        if (!showLoopB) {
            QSignalBlocker blocker(m_loopBBtn);
            m_loopBBtn->setChecked(false);
        }
        m_loopBBtn->setVisible(showLoopB);
        m_loopBBtn->setEnabled(showLoopB && canSelectLoop);
        m_loopBBtn->setToolTip(canSelectLoop
            ? QStringLiteral("Toggle the LoopB receive loop/preselector path for this panadapter.")
            : QStringLiteral("LoopB requires RX ANT set to ANT1 or ANT2."));
        m_loopBBtn->setAccessibleDescription(m_loopBBtn->toolTip());
    }
    if (m_loopRow)
        m_loopRow->setVisible(showLoopA || showLoopB);
    if (m_antPanel)
        m_antPanel->adjustSize();
}

void SpectrumOverlayMenu::setXvtrBands(const QVector<XvtrBand>& bands)
{
    m_lastXvtrBands = bands;

    const bool bandPanelWasVisible = m_bandPanel && m_bandPanel->isVisible();
    const QPoint bandPanelPos = m_bandPanel ? m_bandPanel->pos()
                                            : QPoint(x() + width(), y());

    // Remove old XVTR band buttons from main band panel
    for (auto* btn : m_xvtrBandBtns)
        btn->deleteLater();
    m_xvtrBandBtns.clear();
    // The whole band panel is destroyed and rebuilt below, so every pointer in
    // here is about to dangle. Cleared HERE rather than after the rebuild,
    // because deleteLater() on the panel takes its children with it.
    m_bandBtnFreqs.clear();
    m_bandButtons.clear();
    m_lastHighlightedBand.clear();

    // Rebuild the main band panel to insert XVTR bands between
    // HF bands and utility buttons (WWV/GEN/2200/630/XVTR). (#571)
    if (m_bandPanel) {
        // Delete existing band panel and rebuild
        m_bandPanel->hide();
        m_bandPanel->deleteLater();
        m_bandPanel = nullptr;
    }

    m_bandPanel = new panmenu::GlassPanel(parentWidget());
    applyPanelStyle(m_bandPanel, QStringLiteral("bandPanel"));
    m_bandPanel->hide();

    auto* grid = new QGridLayout(m_bandPanel);
    grid->setContentsMargins(2, 2, 2, 2);
    grid->setSpacing(2);

    // HF bands (indices 0-10)
    constexpr int hfLayout[][3] = {
        {0, 1, 2},      // 160, 80, 60
        {3, 4, 5},      // 40, 30, 20
        {6, 7, 8},      // 17, 15, 12
        {9, 10, -1},    // 10, 6
    };

    auto makeBandBtn = [&](int idx) {
        auto* btn = new QPushButton(BAND_GRID[idx].label, m_bandPanel);
        btn->setFixedSize(BAND_BTN_W, BAND_BTN_H);
        panmenu::skin(btn, kBandBtnStyle, panmenu::bandKeySheet());
        btn->setCheckable(true);
        const QString bandName = QString::fromLatin1(BAND_GRID[idx].bandName);
        const double  freq = BAND_GRID[idx].freqMhz;
        const QString mode = QString::fromLatin1(BAND_GRID[idx].mode);
        connect(btn, &QPushButton::clicked, this, [this, bandName, freq, mode]() {
            hideAllSubPanels();
            emit bandSelected(bandName, freq, mode);
        });
        m_bandBtnFreqs.append({btn, freq});
        m_bandButtons.append({btn, bandName});
        return btn;
    };

    int row = 0;
    if (!m_declaredBands.isEmpty()) {
        // The radio declared its own band set ("bands=" discovery/status
        // key — gateways presenting non-Flex hardware).  Build the grid
        // from the declaration in BandDefs order instead of the HF layout
        // + model capability flags: the radio said what it can do, so the
        // menu offers exactly that (an IC-9700 gets 2m/440/23cm, not an
        // HF grid it can't tune).
        // NB buttons are built from BandDefs here, not via makeBandBtn():
        // BAND_GRID only carries the curated HF-menu entries, so declared
        // VHF/UHF names (440, 23cm, ...) have no BAND_GRID row to reuse.
        int col = 0;
        for (const auto& def : kBands) {
            const QString bandName = QString::fromLatin1(def.name);
            if (!m_declaredBands.contains(bandName))
                continue;
            const QString label = declaredBandButtonLabel(
                bandName, m_declaredBandRanges);
            auto* btn = new QPushButton(label, m_bandPanel);
            btn->setFixedSize(BAND_BTN_W, BAND_BTN_H);
            panmenu::skin(btn, kBandBtnStyle, panmenu::bandKeySheet());
            btn->setCheckable(true);
            const double  freq = def.defaultFreqMhz;
            const QString mode = QString::fromLatin1(def.defaultMode);
            connect(btn, &QPushButton::clicked, this, [this, bandName, freq, mode]() {
                hideAllSubPanels();
                emit bandSelected(bandName, freq, mode);
            });
            m_bandBtnFreqs.append({btn, freq});
            m_bandButtons.append({btn, bandName});
            grid->addWidget(btn, row, col % 3);
            if (++col % 3 == 0)
                ++row;
        }
        if (col % 3)
            ++row;
    } else {
        for (int r = 0; r < 4; ++r) {
            for (int col = 0; col < 3; ++col) {
                int idx = hfLayout[r][col];
                if (idx < 0) continue;
                grid->addWidget(makeBandBtn(idx), row, col);
            }
            ++row;
        }

        // Built-in transverter bands (4m / 2m) — surfaced for radios that
        // report the corresponding capability flag (FLEX-6500 Region 1: 4m;
        // FLEX-6700: 4m + 2m).  Styled identically to HF bands per #695
        // (these are native radio hardware, not user-configured XVTRs).
        if (m_radioCapabilities.has4Meters || m_radioCapabilities.has2Meters) {
            int col = 0;
            if (m_radioCapabilities.has4Meters)
                grid->addWidget(makeBandBtn(kBandIdx4m), row, col++);
            if (m_radioCapabilities.has2Meters)
                grid->addWidget(makeBandBtn(kBandIdx2m), row, col++);
            ++row;
        }
    }

    // XVTR bands (inserted between HF and utility)
    m_xvtrBandBtns.clear();
    const bool radioDeclaredBandSet = !m_declaredBands.isEmpty();
    const int xvtrBandCount = configuredXvtrBandCount(
        radioDeclaredBandSet, bands.size(),
        !bands.isEmpty() && bands.first().clientOwned);
    for (int i = 0; i < xvtrBandCount; ++i) {
        auto* btn = new QPushButton(bands[i].name, m_bandPanel);
        btn->setFixedSize(BAND_BTN_W, BAND_BTN_H);
        panmenu::skin(btn, kXvtrBtnStyle, panmenu::bandKeySheet());
        btn->setCheckable(true);
        const double freq = bands[i].rfFreqMhz;
        const QString name = bands[i].name;
        const QString stackKey = bands[i].stackKey;
        connect(btn, &QPushButton::clicked, this, [this, name, freq, stackKey]() {
            hideAllSubPanels();
            emit bandSelected(name, freq, "USB", stackKey);
        });
        grid->addWidget(btn, row + i / 3, i % 3);
        m_xvtrBandBtns.append(btn);
        m_bandButtons.append({btn, name});
    }
    if (xvtrBandCount > 0) {
        row += (xvtrBandCount + 2) / 3;  // advance past XVTR rows
    }

    // Utility buttons: WWV, GEN, 2200, 630, XVTR config
    constexpr int utilLayout[][3] = {
        {11, 12, -1},   // WWV, GEN
        {13, 14, 15},   // 2200, 630, XVTR
    };
    for (int r = 0; r < 2; ++r) {
        for (int col = 0; col < 3; ++col) {
            int idx = utilLayout[r][col];
            if (idx < 0) continue;
            // A declared set belongs to a backend that owns its band surface.
            // Retain only utility targets proven reachable by its reported
            // tuning range, and never expose the Flex XVTR setup entry.
            const bool xvtrSetup = idx == kBandIdxXvtr;
            const double targetMhz = BAND_GRID[idx].freqMhz;
            if (!declaredBandMenuIncludesUtility(
                    radioDeclaredBandSet, xvtrSetup, targetMhz,
                    m_tuningMinMhz, m_tuningMaxMhz)) {
                continue;
            }
            auto* btn = new QPushButton(BAND_GRID[idx].label, m_bandPanel);
            btn->setFixedSize(BAND_BTN_W, BAND_BTN_H);
            panmenu::skin(btn, kBandBtnStyle, panmenu::bandKeySheet());
            QString bandName = QString::fromLatin1(BAND_GRID[idx].bandName);
            double freq = BAND_GRID[idx].freqMhz;
            QString mode = QString::fromLatin1(BAND_GRID[idx].mode);
            if (xvtrSetup) {
                connect(btn, &QPushButton::clicked, this, [this]() {
                    hideAllSubPanels();
                    emit xvtrSetupRequested();
                });
            } else if (bandName.isEmpty()) {
                btn->setEnabled(false);
            } else {
                btn->setCheckable(true);
                connect(btn, &QPushButton::clicked, this, [this, bandName, freq, mode]() {
                    hideAllSubPanels();
                    emit bandSelected(bandName, freq, mode);
                });
                m_bandBtnFreqs.append({btn, freq});
                m_bandButtons.append({btn, bandName});
            }
            grid->addWidget(btn, row, col);
        }
        ++row;
    }

    updateActiveBandHighlight();
    m_bandPanel->adjustSize();
    m_bandPanelVisible = bandPanelWasVisible;
    if (bandPanelWasVisible)
        showBandPanelAt(bandPanelPos);
    else
        panmenu::skin(m_menuBtns[kBtnBand], kMenuBtnNormal, panmenu::keySheet(11));

    // Rebuild the XVTR sub-panel (kept as fallback)
    if (m_xvtrPanel) {
        m_xvtrPanel->deleteLater();
        m_xvtrPanel = nullptr;
    }

    m_xvtrPanel = new panmenu::GlassPanel(parentWidget());
    applyPanelStyle(m_xvtrPanel, QStringLiteral("xvtrPanel"));
    m_xvtrPanel->hide();
    m_xvtrPanelVisible = false;

    auto* xvGrid = new QGridLayout(m_xvtrPanel);
    xvGrid->setContentsMargins(2, 2, 2, 2);
    xvGrid->setSpacing(2);

    const QString btnStyle =
        "QPushButton { background: rgba(30, 40, 55, 220); "
        "border: 1px solid #304050; border-radius: 3px; "
        "color: #c8d8e8; font-size: 11px; font-weight: bold; }"
        "QPushButton:hover { background: rgba(0, 112, 192, 180); "
        "border: 1px solid #0090e0; }";

    static constexpr int XVTR_COLS = 2;
    static constexpr int XVTR_MIN_ROWS = 4;
    int totalSlots = qMax(XVTR_MIN_ROWS * XVTR_COLS,
                          (bands.size() + 1 + XVTR_COLS - 1) / XVTR_COLS * XVTR_COLS);

    const QString disabledStyle = btnStyle +
        "QPushButton:disabled { background: rgba(15, 15, 26, 180); "
        "color: #252535; border: 1px solid #1a1a2a; }";

    // Fill grid: configured bands first, then empty slots, HF button last
    int slot = 0;
    for (const auto& xvtr : bands) {
        auto* btn = new QPushButton(xvtr.name, m_xvtrPanel);
        btn->setFixedSize(BAND_BTN_W, BAND_BTN_H);
        panmenu::skin(btn, btnStyle, panmenu::keySheet(11));

        const double freq = xvtr.rfFreqMhz;
        const QString name = xvtr.name;
        const QString stackKey = xvtr.stackKey;
        connect(btn, &QPushButton::clicked, this, [this, name, freq, stackKey]() {
            emit bandSelected(name, freq, "FM", stackKey);
            m_xvtrPanel->hide();
            m_xvtrPanelVisible = false;
        });

        xvGrid->addWidget(btn, slot / XVTR_COLS, slot % XVTR_COLS);
        ++slot;
    }

    // Fill remaining slots (except last) with blank disabled buttons
    while (slot < totalSlots - 1) {
        auto* blank = new QPushButton("", m_xvtrPanel);
        blank->setFixedSize(BAND_BTN_W, BAND_BTN_H);
        panmenu::skin(blank, disabledStyle, panmenu::keySheet(11));
        blank->setEnabled(false);
        xvGrid->addWidget(blank, slot / XVTR_COLS, slot % XVTR_COLS);
        ++slot;
    }

    // HF button in last slot (bottom-right)
    auto* hfBtn = new QPushButton("HF", m_xvtrPanel);
    hfBtn->setFixedSize(BAND_BTN_W, BAND_BTN_H);
    panmenu::skin(hfBtn, btnStyle, panmenu::keySheet(11));
    connect(hfBtn, &QPushButton::clicked, this, [this]() {
        const QPoint pos = m_xvtrPanel->pos();
        if (m_xvtrPanel)
            m_xvtrPanel->hide();
        m_xvtrPanelVisible = false;
        showBandPanelAt(pos);
    });
    xvGrid->addWidget(hfBtn, slot / XVTR_COLS, slot % XVTR_COLS);

    m_xvtrPanel->adjustSize();
    if (m_wheelGuard) {
        m_wheelGuard->guardTree(
            m_bandPanel, SpectrumOverlayWheelGuard::BoundaryMode::Consume);
        m_wheelGuard->guardTree(
            m_xvtrPanel, SpectrumOverlayWheelGuard::BoundaryMode::Consume);
    }
    // The panel was rebuilt from scratch, so the range gate has to be
    // re-applied — it is a property of the radio, not of the buttons.
    applyTuningRangeToBandButtons();
}

void SpectrumOverlayMenu::setTuningRangeMhz(double minMhz, double maxMhz)
{
    if (qFuzzyCompare(m_tuningMinMhz, minMhz) && qFuzzyCompare(m_tuningMaxMhz, maxMhz))
        return;
    m_tuningMinMhz = minMhz;
    m_tuningMaxMhz = maxMhz;
    if (!m_declaredBands.isEmpty()) {
        // Utility rows are presence-gated by this range, so a new radio needs
        // a full rebuild rather than only an enabled-state refresh.
        setXvtrBands(m_lastXvtrBands);
        return;
    }
    applyTuningRangeToBandButtons();
}

void SpectrumOverlayMenu::applyTuningRangeToBandButtons()
{
    // "Not reported" is max <= min, which covers both the (0,0) disconnected
    // case and any backend that never sets a range. Everything stays enabled,
    // so this is a no-op for Flex.
    const bool constrained = m_tuningMaxMhz > m_tuningMinMhz;
    for (auto it = m_bandBtnFreqs.begin(); it != m_bandBtnFreqs.end(); ) {
        QPushButton* btn = it->first;
        if (!btn) {                       // destroyed out from under us
            it = m_bandBtnFreqs.erase(it);
            continue;
        }
        const double freq = it->second;
        const bool reachable = !constrained
                            || (freq >= m_tuningMinMhz && freq <= m_tuningMaxMhz);
        btn->setEnabled(reachable);
        btn->setToolTip(reachable
            ? QString()
            : tr("Outside this radio's tuning range (%1–%2 MHz)")
                  .arg(m_tuningMinMhz, 0, 'f', 3)
                  .arg(m_tuningMaxMhz, 0, 'f', 3));
        btn->setAccessibleDescription(btn->toolTip());
        ++it;
    }
}

void SpectrumOverlayMenu::updateActiveBandHighlight()
{
    if (!m_slice) {
        m_lastHighlightedBand.clear();
        for (const auto& entry : m_bandButtons) {
            if (entry.button) {
                QSignalBlocker b(entry.button);
                entry.button->setChecked(false);
            }
        }
        return;
    }

    const double freq = m_slice->frequency();
    QString activeBand = activePlanBandForFrequency(m_bandPlanManager, freq);

    // Declared band ranges from connected backend/gateway.
    for (const auto& range : m_declaredBandRanges) {
        if (!range.name.isEmpty() && range.lowHz > 0.0 && range.highHz > 0.0) {
            const double lowMhz = range.lowHz / 1.0e6;
            const double highMhz = range.highHz / 1.0e6;
            if (freq >= lowMhz && freq <= highMhz) {
                activeBand = range.name;
                break;
            }
        }
    }

    // Configured XVTR bands take precedence over declared and native bands,
    // matching MainWindow::selectBand() resolution order (#5236).
    // SmartSDR transverter objects define a center RF frequency (rfFreqMhz)
    // rather than explicit band bounds in the protocol, so we match within
    // a ±500 kHz window around the configured point frequency.
    for (const auto& xvtr : m_lastXvtrBands) {
        if (std::abs(freq - xvtr.rfFreqMhz) < 0.5) {
            activeBand = xvtr.name;
            break;
        }
    }

    if (activeBand == m_lastHighlightedBand) {
        return;
    }
    m_lastHighlightedBand = activeBand;

    for (const auto& entry : m_bandButtons) {
        if (!entry.button)
            continue;

        const bool match = (entry.bandName.compare(activeBand, Qt::CaseInsensitive) == 0);
        QSignalBlocker b(entry.button);
        entry.button->setChecked(match);
    }
}

bool SpectrumOverlayMenu::eventFilter(QObject* obj, QEvent* event)
{
    if (m_rxAntCmb && obj == m_rxAntCmb->view() && event->type() == QEvent::Hide
        && m_antennaComboRefreshPending) {
        // Queued: the list may close inside the combo's own index signal.
        QMetaObject::invokeMethod(this, [this] {
            if (m_antennaComboRefreshPending) {
                refreshAntennaCombo();
            }
        }, Qt::QueuedConnection);
    }
    if (obj == parentWidget() && event->type() == QEvent::Resize) {
        if (m_displayPanelVisible) {
            layoutDisplayPanel();
        }
        if (m_memoryPanelVisible) {
            layoutMemoryPanel();
        }
    }
    return QWidget::eventFilter(obj, event);
}

} // namespace AetherSDR
