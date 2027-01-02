// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#include "Ft8Window.h"

#include "CanonIndicators.h"
#include "GlassControls.h"
#include "GlassGround.h"
#include "CanonMessageBox.h"
#include "CanonScrollBarStyle.h"
#include "CanonTableStyle.h"
#include "FramelessResizer.h"
#include "Ft8ConfigDialog.h"
#include "Ft8InputMeter.h"
#include "Ft8WaterfallWidget.h"
#include "ModemChrome.h"
#include "core/AppSettings.h"
#include "core/CtyDatParser.h"
#include "core/DxccColorProvider.h"
#include "core/MaidenheadLocator.h"
#include "core/ThemeManager.h"
#include "map/MapDisplayWidget.h"
#include "GuardedSlider.h"
#include "models/BandSettings.h"
#include "models/Ft8AlertPlayer.h"
#include "models/Ft8Jt9Version.h"
#include "models/Ft8LotwUsers.h"
#include "models/Ft8WsjtxCredit.h"
#include "models/Ft8MapSelection.h"
#include "models/Ft8ReceiveModel.h"
#include "models/Ft8FrequencyList.h"
#include "models/Ft8Message.h"
#include "models/Ft8RxPaneRule.h"
#include "models/Ft8ReplayFile.h"
#include "models/Ft8Saver.h"
#include "models/SliceModel.h"

#include <QFileDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>
#include <QMenu>
#include <QComboBox>
#include <QKeyEvent>
#include <QCheckBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QScreen>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QGroupBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHideEvent>
#include <QLabel>
#include <QLoggingCategory>
#include <QSlider>
#include <QMouseEvent>
#include <QResizeEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QSpinBox>
#include <QSplitter>
#include <QStandardItemModel>
#include <QTableWidget>
#include <QTimeZone>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

Q_DECLARE_LOGGING_CATEGORY(lcFt8)

namespace AetherSDR {

namespace {

constexpr int kMaxActivityRows = 3000;
constexpr int kMaxQsoRows = 500;
constexpr double kNearSpanDeg = 40.0;
constexpr double kWorldSpanDeg = 120.0;           // MapView's widest

enum Column { ColUtc, ColDb, ColDt, ColHz, ColMessage, ColCountry, ColDist, ColAz, ColCount };

// What each decode column must hold at its default width, in characters. The UTC is
// "hh:mm:ss"; dB and DT are "-30" and "-0.9"; Hz up to 4 digits; a message is at most 37 characters; the
// Country is the longest entity name in resources/cty.dat ("Central African Republic" and five others, 24);
// the distance is at most 20037 km and the azimuth "359" and the degree sign. The widths are measured on the
// table's font ('0' wide, as the tables are monospace), not from the contents, which would stall the GUI.
constexpr int kColChars[ColCount] = {8, 3, 4, 4, 37, 24, 5, 4};
constexpr int kColPad = 16;           // the cell's margins and the section's own

// The operator's splitters and column widths: one JSON object under one key.
const char kLayoutKey[] = "Ft8WindowLayout";
const char kActivityColsKey[] = "activityColumns";
const char kRxColsKey[] = "rxColumns";
const char kTopSplitKey[] = "topSplit";
const char kPaneSplitKey[] = "paneSplit";

QJsonObject savedLayout()
{
    return QJsonDocument::fromJson(AppSettings::instance().value(QLatin1String(kLayoutKey)).toString().toUtf8()).object();
}

void saveLayout(const QJsonObject& layout)
{
    AppSettings::instance().setValue(QLatin1String(kLayoutKey),
        QString::fromUtf8(QJsonDocument(layout).toJson(QJsonDocument::Compact)));
    AppSettings::instance().save();
}

// A slot separator row in the Rx Frequency pane keeps its base text here.
constexpr int kHeaderRole = Qt::UserRole;
constexpr double kMilesPerKm = 0.621371;

QColor token(const char* name)
{
    return ThemeManager::instance().color(QString::fromLatin1(name));
}

QString hhmmss(int nutc)
{
    return QStringLiteral("%1:%2:%3")
        .arg(nutc / 10000, 2, 10, QChar('0'))
        .arg(nutc / 100 % 100, 2, 10, QChar('0'))
        .arg(nutc % 100, 2, 10, QChar('0'));
}

// A selected row keeps its highlight color: the window's chrome sets one selection text color for
// every view, which turned a double-clicked decode from its rule's color to the default. The selection fill still
// marks the row; a row with no color of its own keeps the table's text color.
class KeepRowColorDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

protected:
    void initStyleOption(QStyleOptionViewItem* option, const QModelIndex& index) const override
    {
        QStyledItemDelegate::initStyleOption(option, index);
        if (!(option->state & QStyle::State_Selected)) return;
        const QVariant fg = index.data(Qt::ForegroundRole);
        const QColor color = fg.isValid() ? fg.value<QBrush>().color() : option->palette.color(QPalette::Text);
        option->palette.setColor(QPalette::HighlightedText, color);
    }
};

QTableWidget* makeTable(QWidget* parent)
{
    auto* t = new QTableWidget(0, ColCount, parent);
    t->setObjectName(QStringLiteral("ft8Table"));
    t->setHorizontalHeaderLabels({QObject::tr("UTC"), QObject::tr("dB"), QObject::tr("DT"), QObject::tr("Hz"),
                                  QObject::tr("Message"), QObject::tr("Country"), QObject::tr("km"), QObject::tr("Az")});
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setShowGrid(false);
    t->setWordWrap(false);
    t->verticalHeader()->setVisible(false);
    t->verticalHeader()->setDefaultSectionSize(20);
    // Fixed widths, set from the font in applyDisplayConfig(). ResizeToContents
    // re-measured every row on every insert: with Band activity's thousands of
    // rows and ~35 decodes a stage, that stalled the event loop for seconds,
    // late enough to skip the next slot (the watchdog logged 3.4 s stalls).
    // The Message column takes the room the others leave (fitMessageColumn), never less than
    // its 37 characters: a pane too narrow for all of them scrolls rather than elide.
    t->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    t->horizontalHeader()->setStretchLastSection(false);
    t->horizontalHeader()->setMinimumSectionSize(24);
    t->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    t->setItemDelegate(new KeepRowColorDelegate(t));
    return t;
}

} // namespace

// What else the tool owes, beyond WSJT-X: shown in the About box and the copyright notice box, not in the header's
// one line. The window's look began from a screenshot of OpenX6X00's FT8 page; none of its code is used.
static QString ft8Acknowledgments()
{
    return QObject::tr("User interface inspired by the FT8 page of the OpenX6X00 configurator.\n"
                       "Country data: cty.dat by Jim Reisert, AD1C (country-files.com).\n"
                       "LoTW user list: ARRL Logbook of The World.\n"
                       "Map data %1 OpenStreetMap contributors.").arg(QChar(0x00A9));
}

// File > About FT8/FT4...: what the tool is, WSJT-X's copyright notice word for word (RFC #8044 D4) and the other
// acknowledgments, in the style guide's message box. Not modal: decoding goes on while it is up.
static void showAboutFt8(QWidget* window)
{
    auto* box = new CanonMessageBox(
        QObject::tr("About FT8/FT4"),
        QObject::tr("FT8 and FT4 in AetherSDR. Decoding is done by the jt9 program of an installed WSJT-X "
                    "(%1), and parts of this tool are derived from WSJT-X under the GNU General Public License, "
                    "version 3.").arg(Ft8Jt9Version::supportedText()) + QStringLiteral("\n\n") + ft8Acknowledgments(),
        window);
    box->setObjectName(QStringLiteral("ft8About"));
    box->setInformativeText(QString::fromLatin1(Ft8WsjtxCredit::kNotice));
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setDefaultButton(box->addButton(QObject::tr("OK"), CanonMessageBox::Role::Accept));
    box->open();
}

// The header's credit to WSJT-X, right-justified against the close button: one line, with WSJT-X's own copyright
// notice in its tooltip, and in a message box on a click (as WSJT-X's Help > Copyright Notice shows it).
class WsjtxCreditButton : public QPushButton {
public:
    explicit WsjtxCreditButton(QWidget* parent) : QPushButton(QString::fromUtf8(Ft8WsjtxCredit::kShortCredit), parent)
    {
        setObjectName(QStringLiteral("ft8WsjtxCredit"));
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        setFlat(true);
        setAutoDefault(false);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        const QString notice = QString::fromLatin1(Ft8WsjtxCredit::kNotice);
        // Rich text, so the tooltip wraps instead of running one line across the screen.
        setToolTip(QStringLiteral("<qt>%1</qt>").arg(notice.toHtmlEscaped()));
        setAccessibleName(tr("WSJT-X copyright notice"));
        setAccessibleDescription(notice);
        connect(this, &QPushButton::clicked, this, &WsjtxCreditButton::openNotice);
    }

private:
    void openNotice()
    {
        // The style guide's message box, as the rest of the window is.
        auto* box = new CanonMessageBox(tr("WSJT-X copyright notice"), QString::fromLatin1(Ft8WsjtxCredit::kNotice), window());
        box->setObjectName(QStringLiteral("ft8WsjtxNotice"));
        box->setInformativeText(ft8Acknowledgments());
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setDefaultButton(box->addButton(tr("OK"), CanonMessageBox::Role::Accept));
        box->open();   // not exec(): decoding goes on while it is up
    }
};

// The header's warning chip: one line, elided to the room there is, the whole text in its tooltip. A click
// dismisses it. Hidden while there is nothing to say.
class WarningChip : public QPushButton {
public:
    explicit WarningChip(QWidget* parent) : QPushButton(parent)
    {
        setObjectName(QStringLiteral("ft8Warning"));
        setFlat(true);
        setAutoDefault(false);
        connect(this, &QPushButton::clicked, this, [this] { setFullText(QString()); });
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        hide();
    }
    void setFullText(const QString& text)
    {
        m_full = text;
        setAccessibleName(text);
        setAccessibleDescription(tr("Press Space to dismiss"));
        setToolTip(text.isEmpty() ? QString() : tr("<qt>%1<br>(click to dismiss)</qt>").arg(text.toHtmlEscaped()));
        setVisible(!text.isEmpty());
        elide();
    }
    const QString& fullText() const { return m_full; }
    // The whole text's width, rounded up from the font's fractional advance: a whole-pixel advance can be a fraction
    // short, and a chip that size cut a short warning ("My Call is not s…") with the header's room to spare beside it.
    QSize sizeHint() const override { return {textWidth() + kPad, QPushButton::sizeHint().height()}; }
    QSize minimumSizeHint() const override { return {60, QPushButton::sizeHint().height()}; }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QPushButton::resizeEvent(event);
        elide();
    }
    // The sheet's font comes with the polish, after the text may have been set.
    void changeEvent(QEvent* event) override
    {
        QPushButton::changeEvent(event);
        if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) {
            updateGeometry();
            elide();
        }
    }
private:
    // The sheet's padding and the rounded ends, which the label's own width includes.
    static constexpr int kPad = 24;
    int textWidth() const { return int(std::ceil(QFontMetricsF(font()).horizontalAdvance(m_full))) + 1; }
    void elide()
    {
        const int room = std::max(0, width() - kPad);
        // Whole whenever it fits; elidedText alone could still cut a text that fits by its fraction of a pixel.
        QString visible = room >= textWidth() ? m_full : fontMetrics().elidedText(m_full, Qt::ElideRight, room);
        setText(visible.replace(QLatin1Char('&'), QStringLiteral("&&")));
        updateGeometry();
    }
    QString m_full;
};

// The slot clock: where the clock is in the slot (15 s FT8, 7.5 s FT4), with ticks at the
// decode stages (11.8, 13.5 and 14.4 s for the standard FT8 decoder, 6.05 s for FT4; the
// model's schedule).
class Ft8SlotClock : public QWidget {
public:
    explicit Ft8SlotClock(QWidget* parent) : QWidget(parent) { setMinimumSize(225, 24); }   // 150 + 50%
    void setRunning(bool running) { m_running = running; update(); }
    void setStages(const QVector<double>& seconds) { m_stages = seconds; update(); }
    void setMode(Ft8Mode mode) { m_mode = mode; update(); }
    // Saved files are being decoded: the clock says so instead of the live slot.
    void setReplay(const QString& text) { m_replay = text; update(); }
    QSize sizeHint() const override { return {255, 24}; }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const qint64 slotMs = Ft8ModeInfo::slotMs(m_mode);
        const double slotS = double(slotMs) / 1000.0;
        const double s = double(now % slotMs) / 1000.0;
        const QRectF bar(1, height() - 8, width() - 2, 6);
        p.setPen(Qt::NoPen);
        p.setBrush(token("color.canon.control"));
        p.drawRoundedRect(bar, 4, 4);
        QRectF fill = bar;
        fill.setWidth(m_replay.isEmpty() ? bar.width() * s / slotS : 0.0);
        p.setBrush(m_running ? token("color.canon.cyan") : token("color.canon.muted"));
        p.drawRoundedRect(fill, 4, 4);
        p.setPen(QPen(token("color.canon.ink"), 1));
        for (double stage : m_stages) {
            const double x = bar.left() + bar.width() * stage / slotS;
            p.drawLine(QPointF(x, bar.top() - 2), QPointF(x, bar.bottom()));
        }
        QFont f = font();
        f.setPixelSize(11);
        p.setFont(f);
        p.setPen(token("color.canon.inkSoft"));
        const QString slot = QDateTime::fromMSecsSinceEpoch(now - now % slotMs, QTimeZone::UTC)
                                 .toString(QStringLiteral("hh:mm:ss"));
        if (!m_replay.isEmpty()) {
            p.drawText(QRectF(0, 0, width(), height() - 9), Qt::AlignLeft | Qt::AlignVCenter, m_replay);
            return;
        }
        p.drawText(QRectF(0, 0, width(), height() - 9), Qt::AlignLeft | Qt::AlignVCenter,
                   m_running ? QObject::tr("Slot %1").arg(slot) : QObject::tr("Stopped"));
        p.drawText(QRectF(0, 0, width(), height() - 9), Qt::AlignRight | Qt::AlignVCenter,
                   QStringLiteral("%1 s").arg(s, 0, 'f', 1));
    }

private:
    bool m_running = false;
    QString m_replay;
    Ft8Mode m_mode = Ft8Mode::Ft8;
    QVector<double> m_stages{11.8, 13.5, 14.4};
};

Ft8Window::Ft8Window(Ft8ReceiveModel* model, DxccColorProvider* dxcc, QWidget* parent)
    : CanonWindow(QStringLiteral("FT8/FT4"), parent, Kind::Workspace)
    , m_model(model)
    , m_dxcc(dxcc)
    , m_cty(dxcc ? dxcc->ctyParser() : nullptr)
{
    setObjectName(QStringLiteral("Ft8Window"));
    theme::setContainer(this, QStringLiteral("canon/ft8"));
    setGeometryKey(QStringLiteral("Ft8WindowGeometry"));
    FramelessResizer::install(this);
    // No fixed minimum: the layout sets it from what the panes need with this platform's fonts, so the window can
    // never be made smaller than its contents (a fixed 720 high once hid a layout that needed 797 and clipped the
    // QSO panel). The layout is kept small enough to fit a 1024x768 screen less a taskbar or a menu bar and Dock
    // (about 965x670 with macOS's font).
    // The first-open size is capped to the screen's free area, for the same small screens.
    {
        QSize launch(1280, 980);
        if (const QScreen* screen = parent ? parent->screen() : QGuiApplication::primaryScreen())
            launch = launch.boundedTo(screen->availableGeometry().size());
        resize(launch);
    }
    setReturnClicksDefault(false);
    // Selection is left to the canon table's control band (never the accent).
    applyCanonSheet(bodyWidget(), [this] {
        return ModemChrome::styleSheet(ModemChrome::Scale::Dialog, ModemChrome::Look::Canon)
               + canonTableRules() + canonScrollBarRules() + canonSpinArrowRules()
               + QStringLiteral(R"(
QFrame#ft8Card {
    background: {{color.canon.raised}};
    border: 1px solid {{color.canon.line}};
    border-radius: 8px;
}
QLabel#ft8CardTitle { color: {{color.canon.ink}}; font-size: 14px; font-weight: 700; }
QLabel#ft8CardSub, QLabel#ft8Muted { color: {{color.canon.muted}}; font-size: 12px; }
QTableWidget#ft8Table {
    font-family: "SF Mono", "Menlo", "Consolas", monospace;
    font-size: 13px;
}
/* The chrome's 10 px a side is more than the measured column widths allow (kColPad). */
QTableWidget#ft8Table::item { padding: 2px 4px; }
QHeaderView::section { padding: 3px 6px; font-size: 11px; }
/* A divider between columns: where a drag resizes one. */
QTableView QHeaderView::section:horizontal { border-right: 1px solid {{color.canon.muted}}; }
QToolButton[chip="true"] {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.key|color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 10px;
    padding: 1px 10px;
}
QToolButton[chip="true"]:checked { color: {{color.canon.keyOnInk|color.canon.onAccent}}; background: {{color.canon.keyOn|color.canon.cyan}}; }
QComboBox[compact="true"] { padding: 1px 6px; min-height: 0px; }
QPushButton[compact="true"] { padding: 1px 6px; }
/* A plain drop-down list, not the Mac's menu-style popup: under this sheet the Mac popup opened as a 7 px strip
   (only the current item could be seen). */
QComboBox { combobox-popup: 0; }
/* The dial is on none of the frequency list's entries: the band selector says "Other" in bold red (syncBandCombo). */
QComboBox[offList="true"] { color: {{color.accent.danger}}; font-weight: 700; }
/* File is a push button with a menu, like Settings beside it; no arrow. */
QPushButton#ft8FileBtn::menu-indicator { image: none; width: 0px; }
/* The Display popups (waterfall and map) and the menus are windows of their own, so the canon sheet's transparent
   descendants would let the window behind show through: each gets the raised panel back. */
QFrame#ft8DisplayPanel, QFrame#ft8MapPanel {
    background: {{color.canon.raised}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 8px;
}
QFrame#ft8DisplayPanel QGroupBox {
    color: {{color.canon.cyan}};
    border: 1px solid {{color.canon.line}};
    border-radius: 6px;
    margin-top: 16px;
    font-weight: 700;
}
QFrame#ft8DisplayPanel QGroupBox::title { subcontrol-origin: margin; left: 8px; }
QFrame#ft8DisplayPanel QCheckBox:disabled, QFrame#ft8MapPanel QCheckBox:disabled { color: {{color.control.unavailable}}; }
/* Selection is left to the platform highlight, never the accent (favorites_picker_selection_test). */
QMenu {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.raised}};
    border: 1px solid {{color.canon.lineHi}};
}
QMenu::item { padding: 4px 18px; }
QMenu::item:disabled { color: {{color.control.unavailable}}; }
QMenu::separator { height: 1px; margin: 4px 8px; background: {{color.canon.line}}; }
/* Drop-down lists of the combos (the Display panel's palette, levels and
   labels): the panel's colors, not the platform's white. Selection is left to
   the platform highlight, never the accent. */
QComboBox QAbstractItemView {
    color: {{color.canon.ink}};
    background: {{color.canon.raised}};
    border: 1px solid {{color.canon.lineHi}};
    outline: 0;
}
QSplitter::handle { background: transparent; }
QPushButton#ft8WsjtxCredit { border: none; background: transparent; padding: 0px; color: {{color.canon.inkSoft}}; font-size: 11px; }
QPushButton#ft8Warning { border: none; color: {{color.canon.onAccent}}; background: {{color.accent.warning}}; border-radius: 9px; padding: 1px 8px; font-size: 12px; }
QSpinBox:disabled, QLineEdit:disabled { color: {{color.control.unavailable}}; }
)")
             + (GlassGround::active(this)
                    ? QStringLiteral("QToolButton[chip=\"true\"]:checked { border: 2px solid {{color.canon.cyan}}; padding: 0px 9px; }")
                    : QString());
    });

    auto* root = new QVBoxLayout(bodyWidget());
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(6);
    root->addWidget(buildHeaderBar());

    // The four panes.
    m_waterfall = new Ft8WaterfallWidget(bodyWidget());
    m_waterfall->setConfig(m_model->config().waterfall);
    m_waterfall->setMode(m_model->mode());
    m_callsChip = new QToolButton(bodyWidget());
    m_callsChip->setObjectName(QStringLiteral("ft8CallsChip"));
    m_callsChip->setText(tr("Calls"));
    m_callsChip->setProperty("chip", true);
    m_callsChip->setCheckable(true);
    m_callsChip->setToolTip(tr("Show the decoded callsigns on the waterfall"));
    m_callsChip->setChecked(m_model->config().waterfall.showLabels);
    m_displayBtn = new QToolButton(bodyWidget());
    m_displayBtn->setObjectName(QStringLiteral("ft8DisplayBtn"));
    m_displayBtn->setText(tr("Display"));
    m_displayBtn->setProperty("chip", true);
    m_displayBtn->setToolTip(tr("Palette, levels, time span and callsign labels"));
    m_displayPanel = buildDisplayPanel();
    m_saveTimer = new QTimer(this);
    m_saveTimer->setSingleShot(true);
    m_saveTimer->setInterval(500);
    connect(m_saveTimer, &QTimer::timeout, this, [this] { m_pendingSave.save(); });
    connect(m_displayBtn, &QToolButton::clicked, this, &Ft8Window::showDisplayPanel);
    connect(m_callsChip, &QToolButton::toggled, this, [this](bool on) {
        if (m_syncing) return;
        Ft8ToolConfig cfg = m_model->config();
        cfg.waterfall.showLabels = on;
        applyWaterfallConfig(cfg);
    });
    QWidget* waterfallCard = makeCard(tr("Waterfall"), &m_waterfallSub, m_waterfall,
                                      {m_callsChip, m_displayBtn});

    m_map = new MapDisplayWidget(bodyWidget());
    m_map->setMinimumSize(240, 100);   // with the waterfall's 100, the top panes fit a 768-high screen
    // One chip for the span: its text names the span shown, a click
    // switches to the other, as the Heard/Sent chip does.
    m_spanBtn = new QToolButton(bodyWidget());
    m_spanBtn->setObjectName(QStringLiteral("ft8MapSpanBtn"));
    m_spanBtn->setProperty("chip", true);
    m_spanBtn->setText(tr("Near"));
    m_spanBtn->setToolTip(tr("Near: the stations around you. World: the whole map. Click to switch."));
    connect(m_spanBtn, &QToolButton::clicked, this, [this] { setMapNear(!m_mapNear); });
    m_mapDisplayBtn = new QToolButton(bodyWidget());
    m_mapDisplayBtn->setObjectName(QStringLiteral("ft8MapDisplayBtn"));
    m_mapDisplayBtn->setText(tr("Display"));
    m_mapDisplayBtn->setProperty("chip", true);
    m_mapDisplayBtn->setToolTip(tr("How long stations stay, which ones, and callsign labels"));
    m_mapPanel = buildMapPanel();
    connect(m_mapDisplayBtn, &QToolButton::clicked, this, &Ft8Window::showMapPanel);
    applyMapLook();
    QWidget* mapCard = makeCard(tr("Map"), &m_mapSub, m_map, {m_spanBtn, m_mapDisplayBtn});

    m_activity = makeTable(bodyWidget());
    m_clearChip = new QToolButton(bodyWidget());
    m_clearChip->setObjectName(QStringLiteral("ft8ClearChip"));
    m_clearChip->setText(tr("Clear"));
    m_clearChip->setProperty("chip", true);
    m_clearChip->setContextMenuPolicy(Qt::CustomContextMenu);   // right-click erases the Rx Frequency pane
    connect(m_clearChip, &QToolButton::clicked, this, [this] { onEraseClicked(false); });
    connect(m_clearChip, &QToolButton::customContextMenuRequested, this, [this] { onEraseClicked(true); });
    m_cqChip = new QToolButton(bodyWidget());
    m_cqChip->setObjectName(QStringLiteral("ft8CqOnlyChip"));
    m_cqChip->setProperty("chip", true);
    m_cqChip->setCheckable(true);
    m_cqChip->setChecked(m_model->config().filters.cqOnly);   // its text and tooltip: syncFilterChips
    connect(m_cqChip, &QToolButton::toggled, this, [this](bool on) {
        if (m_syncing) return;
        Ft8ToolConfig cfg = m_model->config();
        cfg.filters.cqOnly = on;
        applyWaterfallConfig(cfg);   // from the next decode on, as WSJT-X's cbCQonly (no redraw)
    });
    // Bypass (WSJT-X's BP check box, cbBypass, mainwindow.ui:726): the Filters page stops hiding decodes. CQ only still does.
    m_bpChip = new QToolButton(bodyWidget());
    m_bpChip->setObjectName(QStringLiteral("ft8BypassChip"));
    m_bpChip->setText(tr("Bypass"));
    m_bpChip->setProperty("chip", true);
    m_bpChip->setCheckable(true);
    m_bpChip->setToolTip(tr("Show what the Filters page of the settings hides. The CQ button still applies."));
    m_bpChip->setChecked(m_model->config().filters.bypass);
    connect(m_bpChip, &QToolButton::toggled, this, [this](bool on) {
        if (m_syncing) return;
        Ft8ToolConfig cfg = m_model->config();
        cfg.filters.bypass = on;
        applyWaterfallConfig(cfg);   // from the next decode on, as WSJT-X's cbBypass (no redraw)
    });
    syncFilterChips();
    QWidget* activityCard = makeCard(tr("Band activity"), &m_activitySub, m_activity, {m_cqChip, m_bpChip, m_clearChip});

    m_qso = makeTable(bodyWidget());
    // The operator's column widths: a drag marks the table (the Message column stops following the pane) and
    // saves, after 500 ms of quiet and when the window hides.
    m_colTimer = new QTimer(this);
    m_colTimer->setSingleShot(true);
    m_colTimer->setInterval(500);
    connect(m_colTimer, &QTimer::timeout, this, &Ft8Window::saveColumnWidths);
    for (QTableWidget* t : {m_activity, m_qso}) {
        connect(t->horizontalHeader(), &QHeaderView::sectionResized, this, [this, t](int column, int, int) {
            if (m_columnsBusy > 0 || t->isColumnHidden(column)) return;
            t->setProperty("ft8UserCols", true);
            m_colTimer->start();
        });
    }
    // Ours: a Clear chip of the pane's own, at its top right as Band activity's is. It erases
    // this pane only; WSJT-X reaches it through the one Erase button (right-click, or the alternate behavior).
    m_qsoClearChip = new QToolButton(bodyWidget());
    m_qsoClearChip->setObjectName(QStringLiteral("ft8RxClearChip"));
    m_qsoClearChip->setText(tr("Clear"));
    m_qsoClearChip->setProperty("chip", true);
    m_qsoClearChip->setToolTip(tr("Erase the RX/QSO pane."));
    connect(m_qsoClearChip, &QToolButton::clicked, this, &Ft8Window::eraseQso);
    QWidget* qsoCard = makeCard(tr("RX/QSO"), &m_qsoSub, m_qso, {m_qsoClearChip});
    updateRxSubtitle();
    m_waterfall->setRxOffset(m_model->config().decoder.rxOffsetHz);
    m_waterfall->setClicksEnabled(!m_model->config().decoder.disableWaterfallClicks);
    connect(m_waterfall, &Ft8WaterfallWidget::rxOffsetClicked, this, &Ft8Window::onRxOffsetClicked);
    // Highlighting: the LoTW users list (cached, refreshed weekly) and the log color the decodes that arrive
    // after they change. As in WSJT-X (its Rescan only rereads the log), rows already shown keep their colors:
    // redrawing a few thousand rows held the event loop for 9-14 s on an M2 Mac.
    m_lotw = new Ft8LotwUsers(this);
    m_lotw->load(m_model->config().highlight.lotwUrl);

    auto* top = new QSplitter(Qt::Horizontal, bodyWidget());
    top->setObjectName(QStringLiteral("ft8TopSplit"));
    top->addWidget(waterfallCard);
    top->addWidget(mapCard);
    top->setStretchFactor(0, 3);
    top->setStretchFactor(1, 2);
    auto* bottom = new QSplitter(Qt::Horizontal, bodyWidget());
    bottom->addWidget(activityCard);
    bottom->addWidget(qsoCard);
    bottom->setStretchFactor(0, 3);
    bottom->setStretchFactor(1, 2);
    auto* panes = new QSplitter(Qt::Vertical, bodyWidget());
    panes->addWidget(top);
    panes->addWidget(bottom);
    panes->setStretchFactor(0, 1);
    panes->setStretchFactor(1, 1);
    for (QSplitter* s : {top, bottom, panes}) {
        s->setChildrenCollapsible(false);
        s->setHandleWidth(8);
    }
    root->addWidget(panes, 1);
    m_topSplit = top;
    m_paneSplit = panes;
    m_splitTimer = new QTimer(this);
    m_splitTimer->setSingleShot(true);
    m_splitTimer->setInterval(500);
    connect(m_splitTimer, &QTimer::timeout, this, &Ft8Window::saveSplitters);
    for (QSplitter* s : {top, panes})
        connect(s, &QSplitter::splitterMoved, m_splitTimer, qOverload<>(&QTimer::start));

    buildStationControls();
    root->addWidget(buildBottomStrip());
    m_activity->viewport()->installEventFilter(this);
    m_qso->viewport()->installEventFilter(this);
    m_activity->setAccessibleName(tr("FT8 Band activity"));
    m_qso->setAccessibleName(tr("FT8 RX/QSO"));
    m_waterfall->setObjectName(QStringLiteral("ft8Waterfall"));
    m_map->setObjectName(QStringLiteral("ft8Map"));
    m_activitySub->setAccessibleName(tr("FT8 Band activity summary"));
    m_qsoSub->setAccessibleName(tr("FT8 RX/QSO summary"));
    m_waterfallSub->setAccessibleName(tr("FT8 waterfall summary"));
    m_mapSub->setAccessibleName(tr("FT8 map summary"));
    connect(m_model, &Ft8ReceiveModel::inputLevel, m_meter, &Ft8InputMeter::setLevel);
    connect(m_band, &QComboBox::activated, this, &Ft8Window::onBandActivated);
    connect(m_mode, &QComboBox::activated, this, &Ft8Window::onModeActivated);
    connect(m_model, &Ft8ReceiveModel::runningChanged, this, &Ft8Window::onRunningChanged);
    connect(m_model, &Ft8ReceiveModel::statusChanged, this, &Ft8Window::showWarning);
    connect(m_model, &Ft8ReceiveModel::slotStarted, this, &Ft8Window::onSlotStarted);
    connect(m_model, &Ft8ReceiveModel::decoded, this, &Ft8Window::onDecoded);
    connect(m_model, &Ft8ReceiveModel::stageFinished, this, &Ft8Window::onStageFinished);
    // Live map: the slot just decoded to the end replaces the one shown.
    connect(m_model, &Ft8ReceiveModel::slotDecodesFinal, this, [this](qint64 slotStartMs) {
        m_liveSlotMs = slotStartMs;
        const auto it = m_headers.constFind(Ft8ModeInfo::nutc(slotStartMs));
        if (it != m_headers.constEnd()) m_activitySub->setText(tr("%1 in the last slot").arg(it->decodes));
        refreshMap();
    });
    connect(m_model, &Ft8ReceiveModel::replayChanged, this, &Ft8Window::onReplayChanged);
    connect(m_model, &Ft8ReceiveModel::replayFinished, this, [this](int files, int decodes) {
        showWarning(tr("Replay finished: %1 file(s), %2 decode(s)").arg(files).arg(decodes));
    });
    m_alertPlayer = new Ft8AlertPlayer(this);
    m_alertPlayer->setTransmitting(m_model->isTransmitting());
    connect(m_model, &Ft8ReceiveModel::transmittingChanged, m_alertPlayer, &Ft8AlertPlayer::setTransmitting);
    connect(m_model, &Ft8ReceiveModel::stageFinished, this, [this] { playAlert(m_alertGate.finish()); });
    connect(m_model, &Ft8ReceiveModel::spectrumLine, this, [this](qint64 utcMs, const QVector<float>& db) {
        // Paused while transmitting: what comes back then is our own signal. WSJT-X's waterfall
        // stops because no audio reaches it; here the line is dropped and the waterfall leaves the time out.
        if (m_model->isTransmitting()) {
            m_waterfall->pauseForTransmit();
            return;
        }
        m_waterfall->addLine(utcMs, db, Ft8ReceiveModel::kSpecBinHz);
    });

    // Worked before: the log is read again and indexed off this thread; decodes that arrive before it is
    // ready are judged against an empty log, as WSJT-X judges them while it reads its own.
    if (m_dxcc) m_dxcc->enableWorkedBefore();

    m_timer = new QTimer(this);
    m_timer->setInterval(250);
    connect(m_timer, &QTimer::timeout, this, &Ft8Window::tick);
    m_timer->start();

    applyMyGrid();
    applyDisplayConfig();
    rebuildBandCombo();
    setMapNear(true);
    onRunningChanged(m_model->isRunning());
    refreshSlice();
    tick();
}

Ft8Window::~Ft8Window()
{
    flushSave();
}

void Ft8Window::startMonitoringAtOpen()
{
    if (m_model->isRunning()) {
        return;
    }
    startMonitoring();
}

bool Ft8Window::eventFilter(QObject* watched, QEvent* event)
{
    if ((watched == m_mode || watched == m_band) && event->type() == QEvent::KeyPress) {
        auto* combo = static_cast<QComboBox*>(watched);
        const int key = static_cast<QKeyEvent*>(event)->key();
        const QString typed = static_cast<QKeyEvent*>(event)->text();
        // A letter or a digit would pick an entry by its text ("4": 40 m), and tune to it.
        const bool search = key != Qt::Key_Space && !typed.isEmpty() && typed.at(0).isPrint();
        if (ControlsLock::isLocked()) { return true; }
        if (!combo->view()->isVisible() && (search || key == Qt::Key_Up || key == Qt::Key_Down
            || key == Qt::Key_Left || key == Qt::Key_Right || key == Qt::Key_Home || key == Qt::Key_End
            || key == Qt::Key_PageUp || key == Qt::Key_PageDown)) {
            return true;
        }
    }
    if (event->type() == QEvent::Resize && m_activity && m_qso) {
        for (QTableWidget* t : {m_activity, m_qso})
            if (watched == t->viewport()) fitMessageColumn(t);
    }
    return CanonWindow::eventFilter(watched, event);
}

void Ft8Window::flushSave()
{
    if (!m_saveTimer || !m_saveTimer->isActive()) return;
    m_saveTimer->stop();
    m_pendingSave.save();
}

// The header bar: as tall as the window's close button, with the warning chip. Empty space in it moves the window
// (CanonWindow::mousePressEvent). Built before anything that can warn.
QWidget* Ft8Window::buildHeaderBar()
{
    auto* bar = new QWidget(bodyWidget());
    bar->setObjectName(QStringLiteral("ft8Header"));
    bar->setFixedHeight(30);   // the close button's 26, and a little air
    auto* row = new QHBoxLayout(bar);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(8);
    m_warning = new WarningChip(bar);
    m_warning->setAccessibleName(tr("FT8 warning"));
    row->addWidget(m_warning);
    row->addStretch(1);
    row->addWidget(new WsjtxCreditButton(bar));   // right-justified, against the close button
    row->addSpacing(40);   // clear of the window's close button
    return bar;
}

// The band and the mode, File and Settings: the bottom strip's left end.
void Ft8Window::buildStationControls()
{
    // The band selector: tunes the slice and sets DIGU.
    m_band = new GuardedComboBox(bodyWidget());
    m_band->setAccessibleName(tr("Working frequency"));
    m_band->installEventFilter(this);
    m_band->setObjectName(QStringLiteral("ft8BandCombo"));
    m_band->setMinimumContentsLength(6);   // narrow: it must not widen the left grid
    m_band->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    const QString bandTip = tr("Tune the slice to a working frequency and set its mode to DIGU. "
                               "The list is the Frequencies page's, for the IARU region on the Station page.");
    m_band->setToolTip(bandTip);
    m_band->setProperty("baseTip", bandTip);   // updateBandOffList adds the off-list line
    connect(m_band, &QComboBox::currentIndexChanged, this, [this] { updateBandOffList(); });
    m_mode = new GuardedComboBox(bodyWidget());
    m_mode->setAccessibleName(tr("Decoder mode"));
    m_mode->installEventFilter(this);
    m_mode->setObjectName(QStringLiteral("ft8Mode"));
    m_mode->addItems({QStringLiteral("FT8"), QStringLiteral("FT4")});
    m_mode->setCurrentText(Ft8ModeInfo::name(m_model->mode()));
    m_mode->setToolTip(tr("Mode: FT8 (15 s slots) or FT4 (7.5 s slots). Switching retunes to the new mode's "
                          "frequency on the same band, as WSJT-X does."));
    m_fileBtn = new QPushButton(tr("File"), bodyWidget());
    m_fileBtn->setObjectName(QStringLiteral("ft8FileBtn"));
    m_fileBtn->setAutoDefault(false);
    m_fileBtn->setToolTip(tr("Decode saved slot .wav files (WSJT-X's File > Open)."));
    {
        auto* menu = new QMenu(m_fileBtn);
        menu->addAction(tr("Open..."), this, [this] { openReplayFile(false); });
        menu->addAction(tr("Decode remaining files in directory..."), this, [this] { openReplayFile(true); });
        menu->addAction(tr("Open folder..."), this, [this] { openReplayFolder(); });
        menu->addSeparator();
        // WSJT-X's File > Open log directory (mainwindow.cpp:12021-12024): the folder of ALL.TXT.
        auto* logDir = menu->addAction(tr("Open log directory"), this, [this] {
            const QString dir = Ft8Saver::allTxtDir(m_model->config().saving);
            QDir().mkpath(dir);
            QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
        });
        logDir->setObjectName(QStringLiteral("ft8OpenLogDir"));
        // jt9's scratch folder for the slot in progress (not WSJT-X's: it has no such item).
        m_outputAction = menu->addAction(tr("Show jt9 working folder"), this, [this] {
            if (!m_model->outputDir().isEmpty()) QDesktopServices::openUrl(QUrl::fromLocalFile(m_model->outputDir()));
        });
        // Where ALL.TXT and the slot files go: the folder while decoding, the saved one otherwise.
        connect(menu, &QMenu::aboutToShow, this, [this, logDir] {
            logDir->setToolTip(Ft8Saver::allTxtDir(m_model->config().saving));
            const QString dir = m_model->outputDir();
            m_outputAction->setEnabled(!dir.isEmpty());
            m_outputAction->setToolTip(dir.isEmpty() ? tr("Nothing is written while decoding is stopped") : dir);
            m_outputAction->setStatusTip(m_outputAction->toolTip());
        });
        menu->addSeparator();
        auto* about = menu->addAction(tr("About FT8/FT4..."), this, [this] { showAboutFt8(this); });
        about->setObjectName(QStringLiteral("ft8AboutAction"));
        m_fileBtn->setMenu(menu);
    }
    m_settingsBtn = new QPushButton(tr("Settings"), bodyWidget());
    m_settingsBtn->setObjectName(QStringLiteral("ft8SettingsBtn"));
    m_settingsBtn->setToolTip(tr("My call and grid, decoder, waterfall range and the rest"));
    m_settingsBtn->setAccessibleName(tr("FT8 settings"));
    connect(m_settingsBtn, &QPushButton::clicked, this, &Ft8Window::openSettings);
    for (QWidget* w : {static_cast<QWidget*>(m_fileBtn), static_cast<QWidget*>(m_settingsBtn)}) {
        w->setProperty("compact", true);
        w->setSizePolicy(QSizePolicy::Fixed, w->sizePolicy().verticalPolicy());
    }
}

// The bottom strip, along the window's foot: the station controls at the left; the Rx gain, the input
// level meter and the slot clock at the right.
QWidget* Ft8Window::buildBottomStrip()
{
    auto* strip = new QWidget(bodyWidget());
    strip->setObjectName(QStringLiteral("ft8BottomStrip"));
    auto* row = new QHBoxLayout(strip);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(10);
    for (QWidget* w : {static_cast<QWidget*>(m_band), static_cast<QWidget*>(m_mode),
                       static_cast<QWidget*>(m_fileBtn), static_cast<QWidget*>(m_settingsBtn)}) {
        w->setParent(strip);
        row->addWidget(w);
    }
    row->addStretch(1);
    // Rx: the receive audio's gain, which sets the meter's level (ours; WSJT-X leaves it to the sound card, so a
    // Flex user moved the DAX slider, which this window's audio does not pass through). Right is more gain.
    {
        auto* box = new QWidget(strip);
        box->setObjectName(QStringLiteral("ft8RxGainBox"));
        auto* lay = new QHBoxLayout(box);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setSpacing(4);
        auto* label = new QLabel(tr("Rx"), box);
        m_rxGain = new QSlider(Qt::Horizontal, box);
        m_rxGain->setObjectName(QStringLiteral("ft8RxGain"));
        m_rxGain->setAccessibleName(tr("Rx audio gain"));
        m_rxGain->setFixedWidth(100);
        m_rxGain->setRange(Ft8ToolConfig::Decoder::kMinRxGainDb, Ft8ToolConfig::Decoder::kMaxRxGainDb);
        m_rxGain->setTickPosition(QSlider::TicksBelow);
        m_rxGain->setTickInterval(10);
        m_rxGain->setToolTip(tr("Adjust Rx audio level: what the decoder hears and the meter shows.\n"
                                "About 30 dB with only noise; red on the meter means the peaks may clip."));
        m_rxGainValue = new QLabel(box);
        m_rxGainValue->setObjectName(QStringLiteral("ft8RxGainValue"));
        m_rxGainValue->setMinimumWidth(m_rxGainValue->fontMetrics().horizontalAdvance(QStringLiteral("-50")));
        lay->addWidget(label);
        lay->addWidget(m_rxGain);
        lay->addWidget(m_rxGainValue);
        row->addWidget(box);
        showRxGain();
        connect(m_rxGain, &QSlider::valueChanged, this, &Ft8Window::onRxGainMoved);
    }
    m_meter = new Ft8InputMeter(strip);
    row->addWidget(m_meter);
    m_clock = new Ft8SlotClock(strip);
    m_clock->setObjectName(QStringLiteral("ft8SlotClock"));
    m_clock->setMode(m_model->mode());
    m_clock->setStages(m_model->stageSeconds());
    row->addWidget(m_clock);
    return strip;
}

// A real problem: shown in the header chip (the whole text in its tooltip), and logged. Routine status
// (listening, stopped, where the files go) is not shown anywhere. An empty text clears the chip.
void Ft8Window::showWarning(const QString& text)
{
    if (!text.isEmpty()) qCInfo(lcFt8).noquote() << "warning:" << text;
    m_warning->setFullText(text);
}

QString Ft8Window::warningText() const
{
    return m_warning->fullText();
}

QWidget* Ft8Window::makeCard(const QString& title, QLabel** subtitle, QWidget* content,
                                const QList<QWidget*>& headerRight)
{
    auto* card = new QFrame(bodyWidget());
    card->setObjectName(QStringLiteral("ft8Card"));
    auto* v = new QVBoxLayout(card);
    v->setContentsMargins(10, 8, 10, 10);
    v->setSpacing(6);
    auto* head = new QHBoxLayout;
    auto* t = new QLabel(title, card);
    t->setObjectName(QStringLiteral("ft8CardTitle"));
    head->addWidget(t);
    auto* sub = new QLabel(card);
    sub->setObjectName(QStringLiteral("ft8CardSub"));
    head->addWidget(sub);
    head->addStretch();
    for (QWidget* w : headerRight) head->addWidget(w);
    v->addLayout(head);
    v->addWidget(content, 1);
    if (subtitle) *subtitle = sub;
    return card;
}

namespace {
// The first pane's share of a splitter, in thousandths, kept off the extremes so a state saved at
// one window size can never leave a pane squeezed away at another.
constexpr int kMinShare = 150;
constexpr int kMaxShare = 850;
}

void Ft8Window::showEvent(QShowEvent* event)
{
    CanonWindow::showEvent(event);
    // After the first layout has settled; a splitter sized before then has no real extent.
    if (!m_splitRestored)
        QTimer::singleShot(0, this, &Ft8Window::restoreSplitters);
}

void Ft8Window::restoreSplitters()
{
    if (m_splitRestored) return;
    m_splitRestored = true;
    const auto apply = [layout = savedLayout()](QSplitter* s, const char* key) {
        const int share = layout.value(QLatin1String(key)).toInt();
        if (share <= 0) return;   // nothing saved: the stretch factors' layout stands
        const QList<int> now = s->sizes();
        const int total = now.value(0) + now.value(1);
        if (total <= 0) return;
        const int first = total * std::clamp(share, kMinShare, kMaxShare) / 1000;
        s->setSizes({first, total - first});
    };
    apply(m_topSplit, kTopSplitKey);
    apply(m_paneSplit, kPaneSplitKey);
}

void Ft8Window::saveSplitters()
{
    m_splitTimer->stop();
    if (!m_splitRestored) return;   // never write the constructed layout over the saved one
    QJsonObject layout = savedLayout();
    const auto store = [&layout](QSplitter* s, const char* key) {
        const QList<int> now = s->sizes();
        const int total = now.value(0) + now.value(1);
        if (total <= 0) return;
        layout.insert(QLatin1String(key), std::clamp(now.value(0) * 1000 / total, kMinShare, kMaxShare));
    };
    store(m_topSplit, kTopSplitKey);
    store(m_paneSplit, kPaneSplitKey);
    saveLayout(layout);
}

void Ft8Window::hideEvent(QHideEvent* event)
{
    CanonWindow::hideEvent(event);
    saveSplitters();
    if (m_colTimer && m_colTimer->isActive()) saveColumnWidths();
    flushSave();
    // Closing the window (close button, Escape, Cmd/Ctrl+W) stops decoding, so
    // no jt9 runs unseen; minimizing does not. Nor does Qt making the native
    // window anew, as it does for the map's first globe: it hides the window
    // without one, and shows it again at once.
    if (!event->spontaneous() && testAttribute(Qt::WA_WState_Created)) {
        m_model->stop();
    }
}

void Ft8Window::refreshSlice()
{
    tick();
}

void Ft8Window::tick()
{
    SliceModel* s = m_model->slice();
    if (s) {
        m_waterfallSub->setText(tr("audio of Slice %1").arg(s->letter()));
    } else {
        m_waterfallSub->clear();
    }
    syncBandCombo(s);
    m_waterfall->setBand(s ? BandSettings::bandForFrequency(s->frequency()) : QString());   // each slot's band label
    m_myCall = Ft8Message::baseCall(m_model->myCall());
    if (m_homeGrid != m_model->myGrid()) { applyMyGrid(); }
    m_clock->update();
    if (currentMapBand() != m_mapBand) refreshMap();   // the band changed: its stations at once
}

void Ft8Window::applyMyGrid()
{
    const QString grid = m_model->myGrid();
    m_homeGrid = grid;
    m_haveHome = MaidenheadLocator::toLatLon(grid, m_homeLat, m_homeLon);
    if (m_haveHome) {
        m_map->setHomePosition(m_homeLat, m_homeLon, m_model->myCall());
        m_map->resetToHome();
    }
    refreshMap();
}

void Ft8Window::openSettings()
{
    Ft8ConfigDialog dlg(m_model->config(), m_model->radioCallsign(), m_model->radioGpsGrid(), this, m_dxcc, m_lotw,
                        nullptr, m_alertPlayer);
    if (dlg.exec() != QDialog::Accepted) return;
    const Ft8ToolConfig cfg = dlg.config();
    cfg.save();
    applyWaterfallConfig(cfg);
    applyDisplayConfig();                    // the Decode Lists and Display settings
    syncFilterChips();                       // CQ/73 follows Highlight 73
    m_clock->setStages(m_model->stageSeconds());   // the decoder's stages
    // Colors, Filters and the Decode Lists apply from the next decode on, as in WSJT-X: no row is drawn again.
    m_saveTimer->stop();                     // the whole config is on disk now
    m_myCall = Ft8Message::baseCall(m_model->myCall());
    applyMyGrid();
    rebuildBandCombo();                      // the Frequencies page and the IARU region
    tick();
}

// The Mode combo: the mode is applied at once (the model drops the slot in progress and decodes the
// next one in it), saved with the debounce, and the dial follows WSJT-X's switch_mode
// (mainwindow.cpp:11662): the same band's best working frequency in the new mode, whenever the
// dial is in a band that has one (WSJT-X has no "on a listed frequency" condition), and never
// while transmitting. The tune goes through tuneRequested like the band selector's, so the
// slice-lock check there applies.
void Ft8Window::onModeActivated(int)
{
    switchMode(m_mode->currentText());
}

bool Ft8Window::switchMode(const QString& name)
{
    if (name == m_model->config().decoder.mode) return true;
    if (ControlsLock::isLocked() || m_model->isTransmitting()) {   // WSJT-X disables the Mode menu while transmitting
        m_mode->setCurrentText(m_model->config().decoder.mode);
        return false;
    }
    m_mode->setCurrentText(name);
    SliceModel* s = m_model->slice();
    Ft8ToolConfig cfg = m_model->config();
    cfg.decoder.mode = name;
    m_model->setConfig(cfg);
    m_pendingSave = m_model->config();
    m_saveTimer->start();
    applyMode();
    if (!s || m_model->isTransmitting()) return true;
    const int entry = Ft8FrequencyList::bestInBand(m_bandEntries, qint64(std::llround(s->frequency() * 1.0e6)));
    if (entry < 0) return true;
    requestRetune(double(m_bandEntries[entry].hz) / 1.0e6);
    return true;
}

// The one place the window asks for a retune.
void Ft8Window::requestRetune(double mhz)
{
    m_bandPendingMhz = mhz;
    m_bandPendingMs = QDateTime::currentMSecsSinceEpoch();
    emit tuneRequested(mhz, QStringLiteral("DIGU"));
}

// Everything that follows the mode: the slot clock, the waterfall's slots and the
// band selector's rows. The decodes already shown stay.
void Ft8Window::applyMode()
{
    const Ft8Mode mode = Ft8ModeInfo::fromName(m_model->config().decoder.mode);   // a replayed file has its own
    m_clock->setMode(mode);
    m_clock->setStages(m_model->stageSeconds());
    m_waterfall->setMode(mode);
    rebuildBandCombo();
}

void Ft8Window::rebuildBandCombo()
{
    const Ft8ToolConfig& cfg = m_model->config();
    int preferred = 0;
    m_bandEntries = Ft8FrequencyList::selectable(
        cfg.frequencies.list, cfg.station.iaruRegion, cfg.decoder.mode,
        QDateTime::currentDateTimeUtc(), &preferred);
    m_band->clear();
    // "Other" is only shown, when the dial is on none of the entries.
    m_band->addItem(tr("Other"), -1);
    if (auto* items = qobject_cast<QStandardItemModel*>(m_band->model()))
        items->item(0)->setEnabled(false);
    for (int i = 0; i < m_bandEntries.size(); ++i) {
        if (i == preferred && preferred > 0) m_band->insertSeparator(m_band->count());
        m_band->addItem(Ft8FrequencyList::label(m_bandEntries[i]), i);
        const QString tip = m_bandEntries[i].description;
        if (!tip.isEmpty()) m_band->setItemData(m_band->count() - 1, tip, Qt::ToolTipRole);
    }
    m_bandPendingMhz = 0;
    syncBandCombo(m_model->slice());
}

// The entry the slice's dial is on, or "Other". Off while transmitting.
void Ft8Window::syncBandCombo(SliceModel* slice)
{
    const QString reason = !slice ? tr("No active slice") : m_model->isTransmitting()
        ? tr("Cannot tune while transmitting") : slice->isLocked() ? tr("Unlock the slice to tune")
        : !slice->modeList().isEmpty() && !slice->modeList().contains(QStringLiteral("DIGU"))
        ? tr("DIGU is unavailable on this slice") : QString();
    m_band->setEnabled(reason.isEmpty());
    m_band->setAccessibleDescription(reason);
    if (!reason.isEmpty()) { m_band->setToolTip(reason); }
    else if (m_band->toolTip() != m_band->property("baseTip").toString()) { updateBandOffList(); }
    if (m_band->view()->isVisible()) return;   // the operator is choosing
    int entry = -1;
    if (slice) {
        // A selection the radio has not echoed yet stays shown for a moment.
        if (m_bandPendingMhz > 0
            && QDateTime::currentMSecsSinceEpoch() - m_bandPendingMs < 3000
            && std::abs(slice->frequency() - m_bandPendingMhz) > 0.0000005)
            return;
        m_bandPendingMhz = 0;
        entry = Ft8FrequencyList::indexOfDial(m_bandEntries, slice->frequency());
    }
    const int row = m_band->findData(entry);
    if (row >= 0 && row != m_band->currentIndex()) m_band->setCurrentIndex(row);
    updateBandOffList();
}

// "Other" (the dial is on no entry of the list) is shown bold and red, so it is not missed: a property the window's
// sheet styles, re-polished so it follows a theme change too.
void Ft8Window::updateBandOffList()
{
    const bool off = m_band->currentData().toInt() < 0;
    if (m_band->property("offList").toBool() != off) {
        m_band->setProperty("offList", off);
        m_band->setProperty(glasscontrol::kCueInkProperty, off ? QStringLiteral("color.accent.danger") : QString());
        m_band->style()->unpolish(m_band);
        m_band->style()->polish(m_band);
        m_band->update();
    }
    if (!m_band->isEnabled()) { return; }
    const QString baseTip = m_band->property("baseTip").toString();
    m_band->setToolTip(off ? baseTip + QLatin1Char('\n')
                                 + tr("The dial is not on a frequency in the list (Settings, Frequencies)")
                           : baseTip);
}

void Ft8Window::onBandActivated(int index)
{
    const QVariant data = m_band->itemData(index);
    SliceModel* s = m_model->slice();
    const int entry = data.isValid() ? data.toInt() : -1;
    // Ignored while transmitting, and with no slice; the selector snaps back.
    if (ControlsLock::isLocked() || entry < 0 || entry >= m_bandEntries.size() || !s || m_model->isTransmitting()) {
        syncBandCombo(s);
        return;
    }
    requestRetune(double(m_bandEntries[entry].hz) / 1.0e6);
}

void Ft8Window::startMonitoring()
{
    showWarning(QString());   // a new start: what it finds wrong is shown afresh
    m_model->start();
}

// ---- the waterfall's live look controls -----------------------------------------

namespace {

QSpinBox* panelSpin(int lo, int hi, int step, const QString& suffix = QString())
{
    auto* s = new QSpinBox;
    // Typed values apply when finished, not per keystroke: a time span typed
    // digit by digit would otherwise clear the waterfall at every digit.
    s->setKeyboardTracking(false);
    s->setRange(lo, hi);
    s->setSingleStep(step);
    s->setSuffix(suffix);
    return s;
}

} // namespace

QFrame* Ft8Window::buildDisplayPanel()
{
    auto* panel = new QFrame(bodyWidget(), Qt::Popup);
    panel->setObjectName(QStringLiteral("ft8DisplayPanel"));
    auto* v = new QVBoxLayout(panel);
    v->setContentsMargins(12, 10, 12, 12);
    v->setSpacing(6);

    m_palette = new QComboBox(panel);
    m_palette->setObjectName(QStringLiteral("ft8DisplayPalette"));
    for (const char* p : {"default", "blue", "fire", "glacier", "grayscale", "plasma", "purple"}) {
        QString name = QString::fromLatin1(p);
        name[0] = name[0].toUpper();
        m_palette->addItem(name, QString::fromLatin1(p));
    }
    m_levelMode = new QComboBox(panel);
    m_levelMode->setObjectName(QStringLiteral("ft8DisplayLevelMode"));
    m_levelMode->addItem(tr("Auto"), QStringLiteral("auto"));
    m_levelMode->addItem(tr("Manual"), QStringLiteral("manual"));
    m_autoOffset = panelSpin(0, 20, 1, tr(" dB"));
    m_autoRange = panelSpin(10, 60, 1, tr(" dB"));
    m_floorTrack = new QDoubleSpinBox(panel);
    m_floorTrack->setKeyboardTracking(false);
    m_floorTrack->setRange(0.5, 30.0);
    m_floorTrack->setDecimals(1);
    m_floorTrack->setSingleStep(0.5);
    m_floorTrack->setSuffix(tr(" s"));
    m_manualBottom = panelSpin(-160, 0, 1, tr(" dB"));
    m_manualRange = panelSpin(10, 60, 1, tr(" dB"));
    m_timeSpan = panelSpin(60, 600, 15, tr(" s"));
    m_labelKinds = new QComboBox(panel);
    m_labelKinds->setObjectName(QStringLiteral("ft8DisplayLabelKinds"));
    m_labelKinds->addItem(tr("All"), QStringLiteral("all"));
    m_labelKinds->addItem(tr("CQ and calls to me"), QStringLiteral("cqAndMe"));
    m_labelKinds->addItem(tr("Calls to me only"), QStringLiteral("meOnly"));
    m_labelFont = panelSpin(8, 16, 1, tr(" px"));

    auto* form = new QGridLayout;
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(5);
    int row = 0;
    auto add = [&](const QString& label, QWidget* w) {
        form->addWidget(new QLabel(label, panel), row, 0);
        form->addWidget(w, row, 1);
        ++row;
    };
    add(tr("Palette"), m_palette);
    add(tr("Levels"), m_levelMode);
    add(tr("Floor offset"), m_autoOffset);
    add(tr("Range"), m_autoRange);
    add(tr("Floor tracking"), m_floorTrack);
    add(tr("Bottom"), m_manualBottom);
    add(tr("Range (manual)"), m_manualRange);
    add(tr("Time span"), m_timeSpan);
    add(tr("Callsign labels"), m_labelKinds);
    add(tr("Label size"), m_labelFont);
    v->addLayout(form);

    // The rest of WSJT-X's Wide Graph, laid out but not built.
    auto* ny = new QGroupBox(tr("Wide Graph \u2014 not yet"), panel);
    auto* grid = new QGridLayout(ny);
    grid->setContentsMargins(8, 4, 8, 6);
    int n = 0;
    for (const char* name : {"Bins/Pixel", "N Avg", "Flatten", "Ref Spec", "Spec %", "Current", "Cumulative",
                             "Linear Avg", "Reference", "Smooth", "Time stamp", "Bars", "Freq",
                             "Waterfall spectra"}) {
        auto* c = new QCheckBox(QString::fromLatin1(name), ny);
        c->setEnabled(false);
        c->setToolTip(tr("Not yet in AetherSDR's FT8 tool"));
        c->setAccessibleDescription(c->toolTip());
        grid->addWidget(c, n / 3, n % 3);
        ++n;
    }
    v->addWidget(ny);

    for (QComboBox* c : {m_palette, m_levelMode, m_labelKinds})
        connect(c, &QComboBox::currentIndexChanged, this, [this] { onDisplayChanged(); });
    for (QSpinBox* s : {m_autoOffset, m_autoRange, m_manualBottom, m_manualRange, m_timeSpan, m_labelFont})
        connect(s, &QSpinBox::valueChanged, this, [this] { onDisplayChanged(); });
    connect(m_floorTrack, &QDoubleSpinBox::valueChanged, this, [this] { onDisplayChanged(); });
    return panel;
}

// The CQ chip and the BP chip from the config. WSJT-X labels the first "CQ/73" while Highlight 73 is on
// (mainwindow.cpp:8500-8506).
void Ft8Window::syncFilterChips()
{
    const Ft8ToolConfig& cfg = m_model->config();
    const bool also73 = cfg.highlight.also73;
    m_cqChip->setText(also73 ? tr("CQ/73") : tr("CQ only"));
    m_cqChip->setToolTip(also73 ? tr("CQ or 73 messages only.") : tr("CQ messages only."));
    const QSignalBlocker cq(m_cqChip);
    const QSignalBlocker bp(m_bpChip);
    m_cqChip->setChecked(cfg.filters.cqOnly);
    m_bpChip->setChecked(cfg.filters.bypass);
}

void Ft8Window::showDisplayPanel()
{
    syncDisplayControls();
    m_displayPanel->adjustSize();
    const QPoint below = m_displayBtn->mapToGlobal(QPoint(m_displayBtn->width(), m_displayBtn->height() + 2));
    m_displayPanel->move(below.x() - m_displayPanel->width(), below.y());
    m_displayPanel->show();
}

// Controls and chip from the model's config.
// The Rx slider: the model applies the gain to the next audio at once; the save waits like the Display panel's.
void Ft8Window::onRxGainMoved(int db)
{
    if (db == m_model->config().decoder.rxGainDb) return;
    Ft8ToolConfig cfg = m_model->config();
    cfg.decoder.rxGainDb = db;
    m_model->setConfig(cfg);
    showRxGain();
    m_pendingSave = m_model->config();
    m_saveTimer->start();
}

void Ft8Window::showRxGain()
{
    if (!m_rxGain) return;
    const int db = m_model->config().decoder.rxGainDb;
    {
        const QSignalBlocker block(m_rxGain);
        m_rxGain->setValue(db);
    }
    m_rxGainValue->setText(db > 0 ? QStringLiteral("+%1").arg(db) : QString::number(db));
    m_rxGainValue->setToolTip(tr("Rx audio gain %1 dB").arg(m_rxGainValue->text()));
}

void Ft8Window::syncDisplayControls()
{
    showRxGain();   // a whole new config (Settings, Import) may carry another Rx gain
    const Ft8ToolConfig::Waterfall& w = m_model->config().waterfall;
    m_syncing = true;
    m_palette->setCurrentIndex(std::max(0, m_palette->findData(w.palette)));
    m_levelMode->setCurrentIndex(std::max(0, m_levelMode->findData(w.levelMode)));
    m_autoOffset->setValue(w.autoOffsetDb);
    m_autoRange->setValue(w.autoRangeDb);
    m_floorTrack->setValue(w.floorTrackS);
    m_manualBottom->setValue(w.manualBottomDb);
    m_manualRange->setValue(w.manualRangeDb);
    m_timeSpan->setValue(w.timeSpanS);
    m_labelKinds->setCurrentIndex(std::max(0, m_labelKinds->findData(w.labelKinds)));
    m_labelFont->setValue(w.labelFontPx);
    m_callsChip->setChecked(w.showLabels);
    syncFilterChips();
    // Only the fields of the mode in force are live.
    const bool autoLevels = w.levelMode == QLatin1String("auto");
    for (QWidget* f : {static_cast<QWidget*>(m_autoOffset), static_cast<QWidget*>(m_autoRange),
                       static_cast<QWidget*>(m_floorTrack)})
        f->setEnabled(autoLevels);
    m_manualBottom->setEnabled(!autoLevels);
    m_manualRange->setEnabled(!autoLevels);
    m_syncing = false;
}

void Ft8Window::onDisplayChanged()
{
    if (m_syncing) return;
    Ft8ToolConfig cfg = m_model->config();
    Ft8ToolConfig::Waterfall& w = cfg.waterfall;
    w.palette = m_palette->currentData().toString();
    w.levelMode = m_levelMode->currentData().toString();
    w.autoOffsetDb = m_autoOffset->value();
    w.autoRangeDb = m_autoRange->value();
    w.floorTrackS = m_floorTrack->value();
    w.manualBottomDb = m_manualBottom->value();
    w.manualRangeDb = m_manualRange->value();
    w.timeSpanS = m_timeSpan->value();
    w.labelKinds = m_labelKinds->currentData().toString();
    w.labelFontPx = m_labelFont->value();
    applyWaterfallConfig(cfg);
}

// To the model and the waterfall at once; the save waits for 500 ms of quiet.
void Ft8Window::applyWaterfallConfig(const Ft8ToolConfig& cfg)
{
    m_model->setConfig(cfg);
    m_waterfall->setConfig(m_model->config().waterfall);
    m_waterfall->setRxOffset(m_model->config().decoder.rxOffsetHz);
    m_waterfall->setClicksEnabled(!m_model->config().decoder.disableWaterfallClicks);
    updateRxSubtitle();
    syncDisplayControls();
    m_pendingSave = m_model->config();
    m_saveTimer->start();
}

// A click on the waterfall sets the Rx offset now; the save waits like the
// Display panel's. Rows already shown stay where they are (WSJT-X does not
// re-filter either): the next decodes follow the new offset.
void Ft8Window::onRxOffsetClicked(int hz)
{
    Ft8ToolConfig cfg = m_model->config();
    cfg.decoder.rxOffsetHz = hz;
    applyWaterfallConfig(cfg);
}

void Ft8Window::updateRxSubtitle()
{
    QString text = tr("%1 Hz \u00b1%2, and messages to me")
                       .arg(m_model->config().decoder.rxOffsetHz).arg(Ft8RxPaneRule::kTolHz);
    if (!m_qsoLastFrom.isEmpty()) text += tr(" \u00b7 last from %1").arg(m_qsoLastFrom);
    m_qsoSub->setText(text);
}

// ---- the map's live look controls ---------------------------------------------------

QFrame* Ft8Window::buildMapPanel()
{
    auto* panel = new QFrame(bodyWidget(), Qt::Popup);
    panel->setObjectName(QStringLiteral("ft8MapPanel"));
    auto* form = new QGridLayout(panel);
    form->setContentsMargins(12, 10, 12, 12);
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(5);

    m_mapAge = panelSpin(0, 30, 1, tr(" min"));
    m_mapAge->setObjectName(QStringLiteral("ft8MapAge"));
    m_mapAge->setSpecialValueText(tr("Live"));   // 0: only the last slot's stations
    m_mapAge->setToolTip(tr("A station leaves the map this long after it was last decoded. Live: only the stations of "
                            "the last slot, replaced when the next slot's decoding ends."));
    m_mapShow = new QComboBox(panel);
    m_mapShow->setObjectName(QStringLiteral("ft8MapShow"));
    m_mapShow->addItem(tr("All stations"), QStringLiteral("all"));
    m_mapShow->addItem(tr("Highlighted only"), QStringLiteral("highlighted"));
    m_mapShow->addItem(tr("CQs only"), QStringLiteral("cq"));
    m_mapShow->setToolTip(tr("Highlighted: some color rule applies. CQs: its last message was a CQ."));
    m_mapLabels = new QCheckBox(tr("Callsign labels"), panel);
    m_mapLabels->setObjectName(QStringLiteral("ft8MapLabels"));

    form->addWidget(new QLabel(tr("Stations stay"), panel), 0, 0);
    form->addWidget(m_mapAge, 0, 1);
    form->addWidget(new QLabel(tr("Show"), panel), 1, 0);
    form->addWidget(m_mapShow, 1, 1);
    form->addWidget(m_mapLabels, 2, 0, 1, 2);

    // The basemap, as AetherMap's: Globe, Paths, Day/night, Dark map and Brightness.
    m_mapGlobe = new QCheckBox(tr("Globe"), panel);
    m_mapGlobe->setObjectName(QStringLiteral("ft8MapGlobe"));
    m_mapGlobe->setToolTip(tr("Switch between the flat world map and an interactive globe"));
    m_mapPaths = new QCheckBox(tr("Paths"), panel);
    m_mapPaths->setObjectName(QStringLiteral("ft8MapPaths"));
    m_mapPaths->setToolTip(tr("Draw a great-circle path from My Grid to each station"));
    m_mapDayNight = new QCheckBox(tr("Day/night"), panel);
    m_mapDayNight->setObjectName(QStringLiteral("ft8MapDayNight"));
    m_mapDayNight->setToolTip(tr("Show the current night shadow on the map"));
    m_mapDark = new QCheckBox(tr("Dark map"), panel);
    m_mapDark->setObjectName(QStringLiteral("ft8MapDark"));
    m_mapDark->setToolTip(tr("Remap the map to dark backgrounds and light printed labels"));
    m_mapBrightness = new GuardedSlider(Qt::Horizontal, panel);
    m_mapBrightness->setObjectName(QStringLiteral("ft8MapBrightness"));
    m_mapBrightness->setRange(20, 100);
    m_mapBrightness->setFocusPolicy(Qt::StrongFocus);
    m_mapBrightness->setToolTip(tr("Dim the basemap without dimming the stations"));
    m_mapBrightnessValue = new QLabel(tr("%1%").arg(m_mapBrightness->value()), panel);
    form->addWidget(m_mapGlobe, 3, 0, 1, 2);
    form->addWidget(m_mapPaths, 4, 0, 1, 2);
    form->addWidget(m_mapDayNight, 5, 0, 1, 2);
    form->addWidget(m_mapDark, 6, 0, 1, 2);
    form->addWidget(new QLabel(tr("Brightness"), panel), 7, 0);
    auto* brightRow = new QHBoxLayout;
    brightRow->addWidget(m_mapBrightness, 1);
    brightRow->addWidget(m_mapBrightnessValue);
    form->addLayout(brightRow, 7, 1);

    for (QCheckBox* box : {m_mapGlobe, m_mapPaths, m_mapDayNight, m_mapDark})
        connect(box, &QCheckBox::toggled, this, [this] { onMapDisplayChanged(); });
    connect(m_mapBrightness, &QSlider::valueChanged, this, [this](int v) {
        m_mapBrightnessValue->setText(tr("%1%").arg(v));
        onMapDisplayChanged();
    });
    connect(m_mapAge, &QSpinBox::valueChanged, this, [this] { onMapDisplayChanged(); });
    connect(m_mapShow, &QComboBox::currentIndexChanged, this, [this] { onMapDisplayChanged(); });
    connect(m_mapLabels, &QCheckBox::toggled, this, [this] { onMapDisplayChanged(); });
    return panel;
}

void Ft8Window::showMapPanel()
{
    syncMapControls();
    m_mapPanel->adjustSize();
    const QPoint below = m_mapDisplayBtn->mapToGlobal(QPoint(m_mapDisplayBtn->width(), m_mapDisplayBtn->height() + 2));
    m_mapPanel->move(below.x() - m_mapPanel->width(), below.y());
    m_mapPanel->show();
}

void Ft8Window::syncMapControls()
{
    const Ft8ToolConfig::Map& mp = m_model->config().map;
    m_syncing = true;
    m_mapAge->setValue(mp.ageMinutes);
    m_mapShow->setCurrentIndex(std::max(0, m_mapShow->findData(mp.show)));
    m_mapLabels->setChecked(mp.labels);
    m_mapGlobe->setChecked(mp.globe);
    m_mapPaths->setChecked(mp.paths);
    m_mapDayNight->setChecked(mp.dayNight);
    m_mapDark->setChecked(mp.dark);
    m_mapBrightness->setValue(mp.brightness);
    m_mapBrightnessValue->setText(tr("%1%").arg(mp.brightness));
    m_syncing = false;
}

// To the model and the map at once; the save waits for 500 ms of quiet, like the waterfall's.
void Ft8Window::onMapDisplayChanged()
{
    if (m_syncing) return;
    Ft8ToolConfig cfg = m_model->config();
    cfg.map.ageMinutes = m_mapAge->value();
    cfg.map.show = m_mapShow->currentData().toString();
    cfg.map.labels = m_mapLabels->isChecked();
    cfg.map.globe = m_mapGlobe->isChecked();
    cfg.map.paths = m_mapPaths->isChecked();
    cfg.map.dayNight = m_mapDayNight->isChecked();
    cfg.map.dark = m_mapDark->isChecked();
    cfg.map.brightness = m_mapBrightness->value();
    m_model->setConfig(cfg);
    m_pendingSave = m_model->config();
    m_saveTimer->start();
    applyMapLook();
    refreshMap();
}

void Ft8Window::applyMapLook()
{
    const Ft8ToolConfig::Map& mp = m_model->config().map;
    m_map->setProjectionMode(mp.globe ? MapDisplayWidget::ProjectionMode::Globe : MapDisplayWidget::ProjectionMode::Flat);
    m_map->setPathsVisible(mp.paths);
    m_map->setDayNightTerminatorVisible(mp.dayNight);
    m_map->setBasemapDarkEnabled(mp.dark);
    // Each callsign in its dot and path color (outlined on the light basemap); the station's own in the plain color,
    // as an "Other" station's.
    m_map->setColoredMarkerLabels(true, mapMarkerColor(QColor()));
    m_map->setBasemapBrightness(mp.brightness);
}

QString Ft8Window::currentMapBand() const
{
    SliceModel* slice = m_model->slice();
    return slice ? BandSettings::bandForFrequency(slice->frequency()) : m_bandNoSlice;
}

void Ft8Window::setMapBandWithoutSlice(const QString& band)
{
    m_bandNoSlice = band;
    if (currentMapBand() != m_mapBand) refreshMap();
}

void Ft8Window::setMapSubtitle(int stations, bool live, int ageMinutes)
{
    const QString count = stations == 1 ? tr("1 station") : tr("%1 stations").arg(stations);
    m_mapSub->setText(live ? tr("%1, Live").arg(count) : tr("%1, last %2 min").arg(count).arg(ageMinutes));
}

void Ft8Window::setMapNear(bool near)
{
    m_mapNear = near;
    m_spanBtn->setText(near ? tr("Near") : tr("World"));
    m_map->setHomeSpanDegrees(near ? kNearSpanDeg : kWorldSpanDeg);
    if (m_haveHome) m_map->resetToHome();
}

void Ft8Window::refreshMap()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const Ft8ToolConfig::Map& mapCfg = m_model->config().map;
    QVector<MapDisplayWidget::Marker> markers;
    // The legend lists the rules in use: each marker color with its rule's name.
    QVector<QPair<QString, QColor>> legend;
    QStringList seen;
    bool anyOther = false;
    const QColor plain = mapMarkerColor(QColor());
    // Live (0): only the last slot decoded to the end; stations are kept 30 min, as the longest setting would.
    const bool live = mapCfg.ageMinutes == 0;
    const QString band = currentMapBand();
    m_mapBand = band;
    for (auto it = m_stations.begin(); it != m_stations.end();) {
        if (Ft8MapSelection::expired(it->heardMs, now, live ? 30 : mapCfg.ageMinutes)) {
            it = m_stations.erase(it);
            continue;
        }
        if (it->band != band || (live && it->heardMs != m_liveSlotMs)
            || !Ft8MapSelection::shown(mapCfg.show, it->priority != Station::kNoRule, it->cq)) {
            ++it;
            continue;
        }
        MapDisplayWidget::Marker mk;
        mk.lat = it->lat;
        mk.lon = it->lon;
        mk.label = mapCfg.labels ? it.key() : QString();   // without it, the tooltip names the station
        const QString rule = it->priority == Station::kNoRule ? QString() : Ft8ToolConfig::Highlight::ruleName(it->rule);
        mk.tooltip = (mapCfg.labels ? QString() : it.key() + QStringLiteral("  ")) + Ft8WaterfallWidget::snrText(it->snr) + QStringLiteral(" dB")
                     + (rule.isEmpty() ? QString() : QStringLiteral("  ") + rule);
        mk.color = mapMarkerColor(it->color);
        if (it->priority == Station::kNoRule) {
            anyOther = true;
        } else if (!seen.contains(it->rule)) {
            seen.append(it->rule);
            legend.append({rule, mk.color});
        }
        mk.pathEnabled = mapCfg.paths && m_haveHome;   // in the highlight color: the marker's
        if (mk.pathEnabled) {
            mk.hasPathOrigin = true;
            mk.pathFromLat = m_homeLat;
            mk.pathFromLon = m_homeLon;
        }
        markers.append(mk);
        ++it;
    }
    m_map->setMarkers(markers);
    if (anyOther || legend.isEmpty()) legend.prepend({tr("Other"), plain});
    if (legend != m_legend) {
        m_legend = legend;
        m_map->setLegend(legend);
    }
    setMapSubtitle(int(markers.size()), live, mapCfg.ageMinutes);
}

QColor Ft8Window::mapMarkerColor(const QColor& ruleColor)
{
    const QColor mapBackground = token("color.map.darkBackground");   // the map's (dark basemap) surface
    return Ft8Highlighter::readable(ruleColor.isValid() ? ruleColor : token("color.canon.ink"), mapBackground);
}

void Ft8Window::onRunningChanged(bool running)
{
    m_clock->setRunning(running);
    m_clock->setStages(m_model->stageSeconds());
}

void Ft8Window::onSlotStarted(int slotUtc, const QString& band, double dialMhz, bool decoding)
{
    Q_UNUSED(dialMhz);
    refreshSlice();
    refreshMap();   // ages stations out
    if (!band.isEmpty()) {
        if (m_model->config().display.eraseOnBandChange && !m_lastBand.isEmpty() && band != m_lastBand) {
            eraseActivityTable();
            eraseQso();
        }
        m_lastBand = band;
    }
    if (!decoding) return;   // a skipped slot gets no header
    SlotHeader h;
    h.base = QStringLiteral("%1 · %2 · %3").arg(hhmmss(slotUtc), Ft8ModeInfo::name(m_model->mode()), band);
    // The row is always there: it anchors the slot's decodes. The settings
    // decide whether it shows as a time stamp, a blank line or not at all.
    h.row = addRow(m_activity, m_activity->rowCount(), {h.base}, token("color.accent.warning"), true,
                   !m_model->config().display.decodesFromTop);
    m_headers.insert(slotUtc, h);
    m_topSlot = slotUtc;
    presentHeader(slotUtc);
    keepTopSlotInView();
}

// The Rx Frequency pane's separator, once per slot, when the slot's first row
// arrives (WSJT-X's right window gets its spacer the same way). It follows the
// Decode Lists settings like Band activity's.
void Ft8Window::addQsoHeader(const Ft8Decode& d)
{
    if (d.slotUtc == m_qsoHeaderSlot) return;
    m_qsoHeaderSlot = d.slotUtc;
    const QString base = QStringLiteral("%1 \u00b7 %2 \u00b7 %3").arg(hhmmss(d.slotUtc), d.mode, d.band);
    const int row = addRow(m_qso, m_qso->rowCount(), {base}, token("color.accent.warning"), true);
    m_qso->item(row, 0)->setData(kHeaderRole, base);
    presentQsoHeaders();
}

void Ft8Window::presentQsoHeaders()
{
    const Ft8ToolConfig::Display& dp = m_model->config().display;
    for (int r = 0; r < m_qso->rowCount(); ++r) {
        QTableWidgetItem* item = m_qso->item(r, 0);
        if (!item || !item->data(kHeaderRole).isValid()) continue;
        item->setText(dp.insertBlank && dp.detailedBlank ? item->data(kHeaderRole).toString() : QString());
        m_qso->setRowHidden(r, !dp.insertBlank);
    }
}

// A slot's separator row, as the settings want it: WSJT-X's "blank line
// between decoding periods" with or without its time stamp. WSJT-X's own
// defaults (both on) give today's time-stamped header rows.
void Ft8Window::presentHeader(int slotUtc)
{
    const auto it = m_headers.constFind(slotUtc);
    if (it == m_headers.constEnd() || it->row < 0 || it->row >= m_activity->rowCount()) return;
    const Ft8ToolConfig::Display& dp = m_model->config().display;
    QString text;
    if (dp.insertBlank && dp.detailedBlank)
        text = it->stages.isEmpty() ? it->base : QStringLiteral("%1     %2").arg(it->base, it->stages);
    if (QTableWidgetItem* item = m_activity->item(it->row, 0)) item->setText(text);
    m_activity->setRowHidden(it->row, !dp.insertBlank);
}

QStringList Ft8Window::decodeCells(const Ft8Decode& d, const Ft8Message& msg) const
{
    const Ft8ToolConfig& cfg = m_model->config();
    const Ft8ToolConfig::Display& dp = cfg.display;

    // As WSJT-X: the sender's country (or principal prefix) on CQ, CQDX and QRZ messages, on 73 / RR73 when
    // "Highlight also 73" is on, and on every message with "Show DXCC for all messages". A WAE entity such as
    // Sicily shows as its DXCC entity unless WAE entities are included.
    QString country;
    if (dp.showDxcc && m_cty && msg.hasSender() && (msg.cq || dp.dxccAllMessages
            || Ft8DecodeFilter::isCqMessage(d.message, cfg.highlight.also73))) {
        const DxccEntity* e = m_cty->entityForCallsign(msg.from);
        if (const DxccEntity* dxcc = e && !cfg.highlight.includeWae ? m_cty->entityByPrefix(e->dxccPrefix) : nullptr) e = dxcc;
        if (e) country = dp.principalPrefix ? e->displayPrefix : e->name;
        // cty.dat names the ARRL's Turkey for the half that is no WAE entity.
        if (!cfg.highlight.includeWae && country == QLatin1String("Asiatic Turkey")) country = QStringLiteral("Turkey");
    }

    // Distance and azimuth only for a message that carries a grid.
    QString dist, az;
    double lat = 0, lon = 0;
    if (m_haveHome && !msg.grid.isEmpty() && MaidenheadLocator::toLatLon(msg.grid, lat, lon)) {
        const double km = MaidenheadLocator::distanceKm(m_homeLat, m_homeLon, lat, lon);
        dist = QString::number(std::lround(dp.miles ? km * kMilesPerKm : km));
        az = QString::number(int(std::lround(MaidenheadLocator::bearingDeg(m_homeLat, m_homeLon, lat, lon))) % 360)
             + QString::fromUtf8("\xc2\xb0");
    }

    QString text;
    if (cfg.decoder.hideAp) {
        text = d.message;
        text.remove(QLatin1Char('?'));
        text = text.trimmed();
    } else {
        text = d.ap.isEmpty() ? d.message : QStringLiteral("%1  %2").arg(d.message, d.ap);
    }
    return {hhmmss(d.slotUtc), Ft8WaterfallWidget::snrText(d.snr).rightJustified(3),
            QString::number(d.dt, 'f', 1), QString::number(d.hz), text, country, dist, az};
}

void Ft8Window::onDecoded(const Ft8Decode& d)
{
    // WSJT-X's false decode steps: a dropped decode goes nowhere. One that passes is kept for the repeat check
    // of step 1. ALLCALL7.TXT is read on the first decode that needs it (below -20 dB), then kept; its check only
    // hides a decode (filteredOut).
    const Ft8FalseDecodeFilter::Context fdr = fdrContext(d);
    if (fdr.reduceFalseDecodes && d.snr < -20) m_fdr.loadAllCallFor(m_model->jt9Path());
    if (m_fdr.shouldDrop(d.raw, fdr)) return;
    m_fdr.noteShown(d.raw, fdr);
    // ALL.TXT, as WSJT-X writes it: before the display filters.
    m_model->saveDecode(d);
    const Ft8Message msg = Ft8Message::parse(d.message);
    const bool toMe = !m_myCall.isEmpty() && Ft8Message::baseCall(msg.to) == m_myCall;
    const bool fromMe = !m_myCall.isEmpty() && Ft8Message::baseCall(msg.from) == m_myCall;
    const QStringList cells = decodeCells(d, msg);

    const Ft8Highlight hl = highlightFor(d);
    const bool hide = filteredOut(d);

    // Band activity: under the decode's own slot (the last pass finishes after the next slot has begun).
    if (!hide) {
        const int row = addRow(m_activity, endOfSlot(d.slotUtc), cells, QColor(), false,
                               !m_model->config().display.decodesFromTop);
        applyHighlight(m_activity, row, hl);
        trimActivity();
        keepTopSlotInView();
        auto hit = m_headers.find(d.slotUtc);
        if (hit != m_headers.end()) ++hit->decodes;
    }

    // The Rx Frequency pane: WSJT-X's rule (for us, or within 10 Hz of the Rx offset), and what I sent.
    // Of the filters only the three lists apply to it.
    if (!listDropped(d)
        && (fromMe || Ft8RxPaneRule::shows(d.message, m_model->myCall(), d.hz, m_model->config().decoder.rxOffsetHz))) {
        addQsoHeader(d);
        applyHighlight(m_qso, addRow(m_qso, m_qso->rowCount(), cells, QColor(), false), hl);
        while (m_qso->rowCount() > kMaxQsoRows) m_qso->removeRow(0);
        if (toMe) {
            m_qsoLastFrom = msg.from;
            updateRxSubtitle();
        }
    }
    // A hidden decode is silent, but not a call to me that the Rx Frequency pane shows.
    const Ft8ToolConfig& cfg = m_model->config();
    const QString category = Ft8Alerts::category(d.message, cfg.alerts, cfg.highlight, highlightContext(d));
    if (!hide || (category == QLatin1String("myCall") && !listDropped(d))) {
        playAlert(m_alertGate.offer(d.slotStartMs, d.stage, category));
    }
    if (hide) return;   // not on the waterfall or the map either
    noteDecode(d, msg, hl, toMe);
}

// A decode that is shown: its waterfall label and its station on the map.
void Ft8Window::noteDecode(const Ft8Decode& d, const Ft8Message& msg, const Ft8Highlight& hl, bool toMe)
{
    if (!msg.hasSender()) return;
    const Ft8WaterfallWidget::LabelKind kind = toMe ? Ft8WaterfallWidget::LabelKind::ToMe
                                               : msg.cq ? Ft8WaterfallWidget::LabelKind::Cq
                                                        : Ft8WaterfallWidget::LabelKind::Other;
    m_waterfall->addLabel(d.slotStartMs, d.hz, d.snr, msg.from, kind,
                          hl.color.isEmpty() ? QColor() : QColor(hl.color),
                          hl.matched ? Ft8ToolConfig::Highlight::ruleName(hl.key) : QString());

    // The map: a station is placed by the grid it sent, now or earlier (the cache keeps it after the station ages off).
    double lat = 0, lon = 0;
    const bool hasGrid = !msg.grid.isEmpty() && MaidenheadLocator::toLatLon(msg.grid, lat, lon);
    if (hasGrid) m_gridCache.insert(msg.from, {lat, lon});
    auto st = m_stations.find(msg.from);
    if (st == m_stations.end()) {
        const auto cached = m_gridCache.constFind(msg.from);
        if (!hasGrid && cached == m_gridCache.cend()) return;
        st = m_stations.insert(msg.from, Station{});
        if (!hasGrid) {
            st->lat = cached->first;
            st->lon = cached->second;
        }
    } else if (st->heardMs != d.slotStartMs) {
        st->priority = Station::kNoRule;   // a new slot: what it is doing now
        st->rule.clear();
        st->color = QColor();
    }
    if (hasGrid) {
        st->lat = lat;
        st->lon = lon;
    }
    // The highest-priority rule (lowest index) seen from it in this slot.
    if (hl.matched && hl.priority < st->priority) {
        st->priority = hl.priority;
        st->rule = hl.key;
        st->color = QColor(hl.color);
    }
    st->heardMs = d.slotStartMs;
    st->cq = msg.cq;
    st->snr = d.snr;
    st->band = BandSettings::bandForFrequency(d.dialMhz);
}

void Ft8Window::onStageFinished(int slotUtc, int stage, int decodes, double startS, double doneS)
{
    Q_UNUSED(startS);
    refreshMap();
    auto it = m_headers.find(slotUtc);
    if (it == m_headers.end() || it->row < 0 || it->row >= m_activity->rowCount()) return;
    if (stage == 47 && decodes == 0) return;   // the subtraction-only stage
    const QString part = QStringLiteral("%1: %2 @ %3 s").arg(stage).arg(decodes).arg(doneS, 0, 'f', 1);
    it->stages = it->stages.isEmpty() ? part : it->stages + QStringLiteral(" · ") + part;
    presentHeader(slotUtc);
}

int Ft8Window::endOfSlot(int slotUtc) const
{
    // The row just past the slot's group: the next header below it, or the end.
    int end = m_activity->rowCount();
    const auto it = m_headers.constFind(slotUtc);
    if (it == m_headers.constEnd()) return end;
    for (const SlotHeader& h : m_headers)
        if (h.row > it->row && h.row < end) end = h.row;
    return end;
}

int Ft8Window::addRow(QTableWidget* table, int row, const QStringList& cells, const QColor& color, bool header,
                         bool follow)
{
    QScrollBar* bar = table->verticalScrollBar();
    const bool atBottom = bar->value() >= bar->maximum() - 2;
    table->insertRow(row);
    if (table == m_activity)
        for (SlotHeader& h : m_headers)
            if (h.row >= row) ++h.row;
    for (int c = 0; c < cells.size(); ++c) {
        auto* item = new QTableWidgetItem(cells[c]);
        if (color.isValid()) item->setForeground(color);
        if (header) {
            QFont f = item->font();
            f.setBold(true);
            item->setFont(f);
        }
        if (c == ColDb || c == ColDt || c == ColHz || c == ColDist || c == ColAz)
            item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        table->setItem(row, c, item);
    }
    if (header) table->setSpan(row, 0, 1, ColCount);
    if (follow && atBottom) table->scrollToBottom();
    return row;
}

void Ft8Window::trimActivity()
{
    const int excess = m_activity->rowCount() - kMaxActivityRows;
    if (excess <= 0) return;
    for (int i = 0; i < excess; ++i) m_activity->removeRow(0);
    for (auto it = m_headers.begin(); it != m_headers.end();) {
        it->row -= excess;
        if (it->row < 0) it = m_headers.erase(it);
        else ++it;
    }
}

// ---- the Decode Lists settings --------------------------------------------------

void Ft8Window::applyDisplayConfig()
{
    const Ft8ToolConfig::Display& dp = m_model->config().display;

    // The font: the stylesheet's monospace unless the operator chose one.
    QString sheet;
    int rowHeight = 20;
    if (!dp.fontFamily.isEmpty() || dp.fontPt > 0) {
        QString rule;
        QFont probe = font();
        if (!dp.fontFamily.isEmpty()) {
            QString family = dp.fontFamily;
            family.remove(QLatin1Char('"'));
            rule += QStringLiteral("font-family: \"%1\"; ").arg(family);
            probe.setFamily(dp.fontFamily);
        }
        if (dp.fontPt > 0) {
            rule += QStringLiteral("font-size: %1pt; ").arg(dp.fontPt);
            probe.setPointSize(dp.fontPt);
        }
        sheet = QStringLiteral("QTableWidget#ft8Table { %1}").arg(rule);
        rowHeight = std::max(20, QFontMetrics(probe).height() + 6);
    }
    for (QTableWidget* t : {m_activity, m_qso}) {
        ThemeManager::instance().applyStyleSheet(t, sheet);
        t->verticalHeader()->setDefaultSectionSize(rowHeight);
        // Column widths from the font in force, once, not per row (see makeTable).
        t->ensurePolished();
        t->horizontalHeader()->ensurePolished();
        t->horizontalHeaderItem(ColDist)->setText(dp.miles ? tr("mi") : tr("km"));
        applyColumnWidths(t);
        ++m_columnsBusy;   // hiding and showing a column is not the operator resizing it
        t->setColumnHidden(ColCountry, !dp.showDxcc);
        t->setColumnHidden(ColDist, !dp.showDistance);
        t->setColumnHidden(ColAz, !dp.showAzimuth);
        --m_columnsBusy;
        fitMessageColumn(t);
    }
    for (auto it = m_headers.cbegin(); it != m_headers.cend(); ++it) presentHeader(it.key());
    presentQsoHeaders();
    m_clearChip->setToolTip(dp.alternateErase
        ? tr("Click: erase Band activity. Right-click: erase the RX/QSO pane. Double-click: both.")
        : tr("Click: erase the RX/QSO pane. Double-click: both panes."));
    keepTopSlotInView();
}

int Ft8Window::tableIndex(const QTableWidget* t) const
{
    return t == m_qso ? 1 : 0;
}

// What each column needs, from the table's font and its header's (kColChars): never narrower than the header's
// own label. Measured, not asked of the contents (see makeTable).
QVector<int> Ft8Window::defaultColumnWidths(const QTableWidget* t) const
{
    const QFontMetrics fm(t->font());
    QFont headFont = t->horizontalHeader()->font();
    headFont.setPixelSize(11);   // the sheet's QHeaderView::section size
    const QFontMetrics hm(headFont);
    QVector<int> widths(ColCount);
    for (int c = 0; c < ColCount; ++c) {
        const int cells = fm.horizontalAdvance(QString(kColChars[c], QLatin1Char('0'))) + kColPad;
        const int head = hm.horizontalAdvance(t->horizontalHeaderItem(c)->text()) + 2 * 6 + 6;
        widths[c] = std::max(cells, head);
    }
    return widths;
}

// The font in force, as the saved widths were measured against: other font, other widths.
QString Ft8Window::columnSignature() const
{
    const Ft8ToolConfig::Display& dp = m_model->config().display;
    return QStringLiteral("%1|%2").arg(dp.fontFamily).arg(dp.fontPt);
}

// The defaults, or the operator's saved widths for this font. A column the operator has dragged stays where he
// left it (and the Message column stops following the pane).
void Ft8Window::applyColumnWidths(QTableWidget* t)
{
    const int idx = tableIndex(t);
    m_colDefault[idx] = defaultColumnWidths(t);
    QVector<int> widths = m_colDefault[idx];
    bool saved = false;
    const QStringList parts = savedLayout().value(QLatin1String(idx == 1 ? kRxColsKey : kActivityColsKey))
        .toString().split(QLatin1Char(';'));
    if (parts.size() == 2 && parts[0] == columnSignature()) {
        const QStringList ws = parts[1].split(QLatin1Char(','));
        if (ws.size() == ColCount) {
            QVector<int> read;
            for (const QString& w : ws) read.append(w.toInt());
            if (std::all_of(read.cbegin(), read.cend(), [](int w) { return w > 0 && w < 4000; })) {
                widths = read;
                saved = true;
            }
        }
    }
    t->setProperty("ft8UserCols", saved);
    ++m_columnsBusy;
    for (int c = 0; c < ColCount; ++c) t->setColumnWidth(c, widths[c]);
    --m_columnsBusy;
}

// The Message column takes the room the other columns leave in the pane, and never less than its 37
// characters. Not once the operator has set a width by hand.
void Ft8Window::fitMessageColumn(QTableWidget* t)
{
    if (t->property("ft8UserCols").toBool() || m_colDefault[tableIndex(t)].isEmpty()) return;
    int others = 0;
    for (int c = 0; c < ColCount; ++c)
        if (c != ColMessage && !t->isColumnHidden(c)) others += t->columnWidth(c);
    const int want = std::max(m_colDefault[tableIndex(t)][ColMessage], t->viewport()->width() - others);
    if (want == t->columnWidth(ColMessage)) return;
    ++m_columnsBusy;
    t->setColumnWidth(ColMessage, want);
    --m_columnsBusy;
}

// The operator's widths of the two tables, in AppSettings next to the splitters. A hidden column keeps its default.
void Ft8Window::saveColumnWidths()
{
    m_colTimer->stop();
    bool any = false;
    QJsonObject layout = savedLayout();
    for (QTableWidget* t : {m_activity, m_qso}) {
        if (!t->property("ft8UserCols").toBool()) continue;
        const int idx = tableIndex(t);
        QStringList ws;
        for (int c = 0; c < ColCount; ++c)
            ws << QString::number(t->isColumnHidden(c) ? m_colDefault[idx].value(c, 60) : t->columnWidth(c));
        layout.insert(QLatin1String(idx == 1 ? kRxColsKey : kActivityColsKey),
                      columnSignature() + QLatin1Char(';') + ws.join(QLatin1Char(',')));
        any = true;
    }
    if (any) saveLayout(layout);
}

// The one place a decode is classified (Ft8Highlighter), for the tables, the
// map and the waterfall labels.
Ft8HighlightContext Ft8Window::highlightContext(const Ft8Decode& d) const
{
    const Ft8ToolConfig& cfg = m_model->config();
    Ft8HighlightContext ctx;
    ctx.myCall = m_model->myCall();
    ctx.band = d.band;
    ctx.worked = m_dxcc ? &m_dxcc->workedBefore() : nullptr;
    ctx.cty = m_cty;
    ctx.lotw = m_lotw;
    ctx.workedBeforeRules = cfg.display.showDxcc;
    ctx.filters = &cfg.filters;
    ctx.today = QDateTime::currentDateTimeUtc().date();   // the log's QSO dates are UTC
    ctx.modeGroup = d.mode.toUpper();   // the decode's own mode, FT8 or FT4 (Highlight by Mode, as WSJT-X)
    return ctx;
}

Ft8Highlight Ft8Window::highlightFor(const Ft8Decode& d) const
{
    return Ft8Highlighter::classify(d.message, m_model->config().highlight, highlightContext(d));
}

void Ft8Window::playAlert(const QString& category)
{
    if (category.isEmpty()) return;
    if (m_model->isTransmitting()) return;   // the player would refuse, which is no error here
    QString error;
    if (!m_alertPlayer->play(category, &error)) showWarning(error);
}

// What the Filters page needs to judge one decode.
Ft8FilterContext Ft8Window::filterContext(const Ft8Decode& d) const
{
    const Ft8ToolConfig& cfg = m_model->config();
    Ft8FilterContext ctx;
    ctx.band = d.band;
    ctx.mode = cfg.highlight.byMode ? d.mode.toUpper() : QString();   // FT8 or FT4, as WSJT-X compares the log's modes
    ctx.worked = m_dxcc ? &m_dxcc->workedBefore() : nullptr;
    ctx.cty = m_cty;
    ctx.also73 = cfg.highlight.also73;
    ctx.today = QDateTime::currentDateTimeUtc().date();
    ctx.bypass = cfg.filters.bypass;
    return ctx;
}

// The Filters page's verdict on one decode: kept out of Band activity, the map and the waterfall labels. "CQ only"
// is the chip's display filter, which Bypass doesn't switch off.
bool Ft8Window::filteredOut(const Ft8Decode& d) const
{
    const Ft8ToolConfig& cfg = m_model->config();
    if (cfg.filters.cqOnly && !Ft8DecodeFilter::isCqMessage(d.message, cfg.highlight.also73)) return true;
    // The ALLCALL7 check hides whatever Bypass says (mainwindow.cpp:6307, 6315).
    if (m_fdr.callsignCheckFails(d.raw, fdrContext(d))) return true;
    if (cfg.filters.bypass) return false;
    Ft8ToolConfig::Filters f = cfg.filters;
    f.cqOnly = false;   // judged above
    return Ft8DecodeFilter::hidden(d.message, f, filterContext(d));
}

// A hide / show-only list hit without Bypass: WSJT-X drops the decode (mainwindow.cpp:6522, 6551, 6671, 6700
// `return`), so it is not in the Rx Frequency pane either.
bool Ft8Window::listDropped(const Ft8Decode& d) const
{
    const Ft8ToolConfig::Filters& f = m_model->config().filters;
    if (f.bypass) return false;
    return Ft8DecodeFilter::hiddenByLists(d.message, f, filterContext(d));
}

Ft8FalseDecodeFilter::Context Ft8Window::fdrContext(const Ft8Decode& d) const
{
    Ft8FalseDecodeFilter::Context c;
    c.reduceFalseDecodes = m_model->config().decoder.reduceFalseDecodes;
    c.mode = Ft8ModeInfo::fromName(d.mode);
    const Ft8MultithreadSettings mt = m_model->effectiveMultithread();
    c.multithread = c.mode == Ft8Mode::Ft8 && mt.enabled;
    c.multithreadEarly = c.multithread && mt.decoderStart < 2;   // 2-Stage, 3-Stage (Ft8StageSchedule)
    c.dialMhz = d.dialMhz;
    c.slotStartMs = d.slotStartMs;
    return c;
}

// A row's text in the rule's color, made readable on the table's surface; no
// background fill (the waterfall and the map can show one color only). "My Call
// in message" is also bold.
void Ft8Window::applyHighlight(QTableWidget* table, int row, const Ft8Highlight& hl)
{
    QVariant fg;
    if (hl.matched && !hl.color.isEmpty())
        fg = Ft8Highlighter::readable(QColor(hl.color), token("color.canon.nested"));
    const bool bold = hl.matched && hl.key == QLatin1String("myCall");
    const QString rule = hl.matched ? Ft8ToolConfig::Highlight::ruleName(hl.key) : QString();
    for (int c = 0; c < table->columnCount(); ++c)
        if (QTableWidgetItem* item = table->item(row, c)) {
            item->setData(Qt::ForegroundRole, fg);
            item->setData(Qt::BackgroundRole, QVariant());
            // The rule in words too: the color alone doesn't say it to everyone.
            item->setToolTip(rule);
            if (c == ColMessage) item->setData(Qt::AccessibleDescriptionRole, rule);
            QFont f = item->font();
            f.setBold(bold);
            item->setFont(f);
        }
}

// "Start new period decodes at top": the newest period's separator (or its
// first decode when the separator is off) is held at the top of Band activity,
// so the period fills downward and older periods are above it.
void Ft8Window::keepTopSlotInView()
{
    if (!m_model->config().display.decodesFromTop || m_topSlot < 0) return;
    const auto it = m_headers.constFind(m_topSlot);
    if (it == m_headers.constEnd()) return;
    int row = it->row;
    if (m_activity->isRowHidden(row)) ++row;
    if (row < 0 || row >= m_activity->rowCount()) return;
    m_activity->scrollTo(m_activity->model()->index(row, 0), QAbstractItemView::PositionAtTop);
}

void Ft8Window::eraseActivityTable()
{
    m_activity->setRowCount(0);
    m_headers.clear();
    m_topSlot = -1;
    m_activitySub->clear();
}

// The Clear chip's Band activity erase also drops what the map and the
// waterfall labels remember.
void Ft8Window::eraseActivity()
{
    eraseActivityTable();
    m_stations.clear();
    m_waterfall->clear();
    refreshMap();
}

void Ft8Window::eraseQso()
{
    m_qso->setRowCount(0);
    m_qsoHeaderSlot = -1;
    m_qsoLastFrom.clear();
    updateRxSubtitle();
}

// WSJT-X's Erase button (mainwindow.cpp on_EraseButton_clicked): Band activity
// is its left window, the Rx Frequency pane its right. Alternate behavior (the
// default): click erases Band activity, right-click the Rx Frequency pane, a second
// click within half a second both. Otherwise a click erases the Rx Frequency pane and a
// double-click both.
void Ft8Window::onEraseClicked(bool rightClick)
{
    const bool alternate = m_model->config().display.alternateErase;
    if (rightClick) {
        if (alternate) eraseQso();
        return;
    }
    const qint64 ms = QDateTime::currentMSecsSinceEpoch();
    const bool again = ms - m_msErase < 500;
    if (alternate) {
        eraseActivity();
        if (again) eraseQso();
    } else {
        eraseQso();
        if (again) eraseActivity();
    }
    m_msErase = ms;
}

bool Ft8Window::replayFiles(const QString& path, bool all, QString* error)
{
    auto refuse = [&](const QString& why) {
        if (error) *error = why;
        return false;
    };
    QString why;
    const QStringList files = Ft8Replay::filesFor(path, all, &why);
    if (files.isEmpty()) return refuse(why);
    if (!m_model->startReplay(files, &why)) return refuse(why);
    return true;
}

// The model started or finished a replay: the slot clock says "Replay".
void Ft8Window::onReplayChanged(bool on, const QString& text)
{
    m_clock->setReplay(on ? (text.isEmpty() ? tr("Replay") : text) : QString());
    if (on) showWarning(text);
}

void Ft8Window::openReplayFile(bool all)
{
    const QString path = QFileDialog::getOpenFileName(this, tr("Open File"), Ft8Saver::saveDir(m_model->config().saving),
                                                      tr("WSJT Files (*.wav)"));
    if (path.isEmpty()) return;
    QString error;
    if (!replayFiles(path, all, &error)) showWarning(tr("Cannot replay: %1").arg(error));
}

void Ft8Window::openReplayFolder()
{
    const QString path = QFileDialog::getExistingDirectory(this, tr("Open Folder"), Ft8Saver::saveDir(m_model->config().saving));
    if (path.isEmpty()) return;
    QString error;
    if (!replayFiles(path, true, &error)) showWarning(tr("Cannot replay: %1").arg(error));
}

} // namespace AetherSDR
