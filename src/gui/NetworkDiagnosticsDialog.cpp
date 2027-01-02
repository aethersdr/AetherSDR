#include "NetworkDiagnosticsDialog.h"
#include "CanonIndicators.h"
#include "GlassGround.h"
#include "CanonScrollBarStyle.h"
#include "FramelessResizer.h"
#include "ScopedChildWidget.h"
#include "LogSyntaxHighlighter.h"
#include "TimeSeriesGraphWidget.h"
#include "core/AudioEngine.h"
#include "core/DigitalVoiceModeRegistry.h"
#include "core/ExternalFilePath.h"
#include "core/LogManager.h"
#include "core/AppSettings.h"
#include "core/TciServer.h"   // self-guards on HAVE_WEBSOCKETS
#include "core/WindowsFirewall.h"
#include "models/RadioModel.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QCheckBox>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPersistentModelIndex>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QSignalBlocker>
#include <QStringList>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QFileDialog>
#include <QTextStream>
#include <QTime>
#include <QMenu>
#include <QColor>
#include <QJsonArray>
#include <QStandardPaths>
#include <functional>
#include <QSyntaxHighlighter>
#include <QTreeWidget>
#include <QStackedWidget>
#include <QSplitter>
#include <QAction>
#include <QKeySequence>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QHeaderView>
#include <QAbstractItemView>
#include <QTextCharFormat>
#include <QVBoxLayout>
#include <QCoreApplication>
#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>
#include "core/ThemeManager.h"

namespace AetherSDR {

// Shown wherever a figure is displayed that THIS transport cannot produce —
// latency on a stream with no round trip to time, delivery spacing before the
// first timing window has closed. Distinct from "0" on purpose: a measurement of
// nothing and the absence of a measurement are different claims about the link.
const QString kNotMeasuredOnLink = QStringLiteral("not measured on this link");

// The AetherSDR style guide's canon vocabulary (RFC #6226), as the Waveforms
// window uses it: everything is transparent over CanonWindow's painted ground
// except the surfaces that hold content, which sit on canon raised / nested /
// control in that order of depth.
constexpr const char* kNetworkDiagnosticsStyle = R"(
QWidget {
    color: {{color.canon.inkSoft}};
    background: transparent;
    font-size: 13px;
}
QLabel {
    background: transparent;
}
QLabel#networkDiagnosticsWindowTitle {
    color: {{color.canon.ink}};
    font-size: 20px;
    font-weight: 700;
}
QFrame#networkDiagnosticsHeaderRule {
    background: {{color.canon.line}};
    border: none;
    min-height: 1px;
    max-height: 1px;
}
QFrame#DiagnosticsPanel {
    background: {{color.canon.raised}};
    border: 1px solid {{color.canon.line}};
    border-radius: 12px;
}
QLabel#DiagnosticsPanelTitle {
    color: {{color.canon.muted}};
    font-size: 13px;
    font-weight: 700;
}
QTreeWidget#networkDiagnosticsNavigation {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 12px;
    padding: 6px;
    outline: none;
}
QTreeWidget#networkDiagnosticsNavigation::branch {
    image: none;
    border-image: none;
    background: transparent;
}
QTreeWidget#networkDiagnosticsNavigation::branch:selected,
QTreeWidget#networkDiagnosticsNavigation::branch:hover {
    /* No indicator in the indent: the row's selection and hover are painted
       under the branch, so a transparent branch would show them as a notch. */
    background: {{color.canon.nested}};
}
QTreeWidget#networkDiagnosticsNavigation::item {
    min-height: 38px;
    padding: 3px 9px;
    border-radius: 6px;
}
QTreeWidget#networkDiagnosticsNavigation::item:selected {
    color: {{color.canon.keyOnInk|color.canon.onAccent}};
    background: {{color.canon.tabOn|color.canon.cyan}};
}
QTreeWidget#networkDiagnosticsNavigation::item:hover:!selected {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
}
QLineEdit#networkDiagnosticsSearch {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 8px;
    padding: 8px 11px;
    font-size: 13px;
    selection-background-color: {{color.canon.cyan}};
    selection-color: {{color.canon.onAccent}};
}
QLineEdit#networkDiagnosticsSearch:focus {
    border-color: {{color.canon.aqua}};
}
QLabel#networkDiagnosticsPageTitle {
    color: {{color.canon.ink}};
    font-size: 20px;
    font-weight: 700;
}
QPushButton {
    color: {{color.canon.keyInk|color.canon.cyan}};
    background: {{color.canon.key|color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: {{sizing.key.radius|4}}px;
    padding: 7px 14px;
    font-weight: 600;
}
QPushButton:hover {
    background: {{color.canon.key|color.canon.nested}};
    color: {{color.canon.aqua}};
}
QPushButton:focus {
    border-color: {{color.canon.aqua}};
}
QPushButton:checked {
    color: {{color.canon.keyOnInk|color.canon.aqua}};
    border-color: {{color.canon.aqua}};
    background: {{color.canon.keyOn|color.canon.nested}};
}
QPushButton:disabled {
    color: {{color.canon.muted}};
    border-color: {{color.canon.line}};
    background: transparent;
}
QComboBox {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 4px;
    padding: 6px 28px 6px 10px;
}
QComboBox:focus {
    border-color: {{color.canon.aqua}};
}
QComboBox::drop-down {
    border: none;
    width: 20px;
}
QComboBox QAbstractItemView {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.lineHi}};
    selection-background-color: {{color.canon.cyan}};
    selection-color: {{color.canon.onAccent}};
}
QCheckBox {
    background: transparent;
    color: {{color.canon.inkSoft}};
    spacing: 9px;
}
QLineEdit {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 4px;
    padding: 6px 10px;
}
QLineEdit:focus {
    border-color: {{color.canon.aqua}};
}
QWidget#networkDiagnosticsBody QPlainTextEdit,
QWidget#networkDiagnosticsBody QTableWidget {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 8px;
    selection-background-color: {{color.canon.control}};
    selection-color: {{color.canon.ink}};
    font-family: "SF Mono", "Menlo", "Consolas", monospace;
    font-size: 12px;
}
QTableWidget {
    gridline-color: {{color.canon.line}};
}
QTableWidget::item {
    padding: 4px;
}
QTableWidget::item:alternate {
    background: {{color.canon.raised}};
}
QTableWidget::item:selected {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
}
QHeaderView::section {
    color: {{color.canon.muted}};
    background: {{color.canon.raised}};
    border: none;
    border-bottom: 1px solid {{color.canon.line}};
    padding: 5px;
    font-weight: 700;
}
QScrollArea {
    background: transparent;
    border: none;
}
QSplitter::handle {
    background: transparent;
}
)";

static QFrame* makeDiagnosticsPanel(const QString& title, QWidget* parent = nullptr)
{
    auto* frame = new QFrame(parent);
    frame->setObjectName(QStringLiteral("DiagnosticsPanel"));
    frame->setAttribute(Qt::WA_StyledBackground, true);

    auto* layout = new QVBoxLayout(frame);
    layout->setContentsMargins(8, 5, 8, 8);
    layout->setSpacing(4);

    auto* titleLabel = new QLabel(title, frame);
    titleLabel->setObjectName(QStringLiteral("DiagnosticsPanelTitle"));
    layout->addWidget(titleLabel);

    return frame;
}

static QVBoxLayout* diagnosticsPanelLayout(QFrame* panel)
{
    return qobject_cast<QVBoxLayout*>(panel ? panel->layout() : nullptr);
}

static void addDiagnosticsPanelContent(QFrame* panel, QLayout* content)
{
    if (auto* layout = diagnosticsPanelLayout(panel)) {
        layout->addLayout(content);
        layout->addStretch(1);
    }
}

NetworkDiagnosticsDialog::NetworkDiagnosticsDialog(RadioModel* model,
                                                   AudioEngine* audio,
                                                   NetworkDiagnosticsHistory* history,
                                                   TciServer* tci,
                                                   QWidget* parent)
    : CanonWindow(QStringLiteral("Network Diagnostics"), parent),
      m_model(model), m_audio(audio), m_history(history), m_tci(tci)
{
    theme::setContainer(this, QStringLiteral("canon/networkDiag"));
    // A workspace tool on the style guide's CanonWindow: unlike About it keeps
    // its size and position (the key it used as a PersistentDialog, so saved
    // geometry carries over), and it resizes from every edge.
    setGeometryKey(QStringLiteral("NetworkDiagnosticsDialogGeometry"));
    setMinimumSize(920, 680);
    // Wide enough that Connection Details' two 430 px columns sit beside the
    // navigation without a horizontal scroll inside the canon margins.
    resize(1200, 820);
    FramelessResizer::install(this);
    bodyWidget()->setObjectName(QStringLiteral("networkDiagnosticsBody"));
    applyCanonSheet(bodyWidget(), [this] {
        return QString::fromLatin1(kNetworkDiagnosticsStyle) + canonScrollBarRules() + canonIndicatorRules()
             + (GlassGround::active(this)
                    ? QStringLiteral("QTreeWidget#networkDiagnosticsNavigation::item:selected { border: 1px solid {{color.canon.cyan}}; padding: 2px 8px; }")
                    : QString());
    });

    auto* body = new QVBoxLayout(bodyWidget());
    body->setSpacing(10);
    body->setContentsMargins(22, 18, 22, 20);

    // Canon header in place of a title bar: the title in ink over a hairline.
    // The right margin keeps it clear of CanonWindow's corner close button.
    auto* windowTitleLabel = new QLabel(QStringLiteral("Network Diagnostics"), bodyWidget());
    windowTitleLabel->setObjectName(QStringLiteral("networkDiagnosticsWindowTitle"));
    windowTitleLabel->setAccessibleName(QStringLiteral("Network Diagnostics"));
    windowTitleLabel->setContentsMargins(0, 0, 40, 0);
    body->addWidget(windowTitleLabel);
    auto* headerRule = new QFrame(bodyWidget());
    headerRule->setObjectName(QStringLiteral("networkDiagnosticsHeaderRule"));
    body->addWidget(headerRule);

    auto* search = new QLineEdit;
    search->setObjectName(QStringLiteral("networkDiagnosticsSearch"));
    search->setPlaceholderText(QStringLiteral("Search diagnostics (%1)")
        .arg(QKeySequence(QKeySequence::Find).toString(QKeySequence::NativeText)));
    search->setClearButtonEnabled(true);
    search->setMinimumHeight(40);
    search->setAccessibleName(QStringLiteral("Search Network Diagnostics"));
    search->setAccessibleDescription(
        QStringLiteral("Type a symptom, stream, protocol, or measurement to filter diagnostic pages."));
    body->addWidget(search);

    auto* split = new QSplitter(Qt::Horizontal);
    split->setChildrenCollapsible(false);

    auto* navigation = new QTreeWidget;
    navigation->setObjectName(QStringLiteral("networkDiagnosticsNavigation"));
    navigation->setHeaderHidden(true);
    navigation->setRootIsDecorated(false);
    // Pages sit indented under their category headers.
    navigation->setIndentation(14);
    navigation->setMinimumWidth(220);
    navigation->setMaximumWidth(310);
    navigation->setAccessibleName(QStringLiteral("Network Diagnostics categories"));
    navigation->setAccessibleDescription(
        QStringLiteral("Use the arrow keys to choose a diagnostic summary, trend, log, or client page."));
    split->addWidget(navigation);

    auto* pageHost = new QWidget;
    auto* pageHostLayout = new QVBoxLayout(pageHost);
    pageHostLayout->setContentsMargins(14, 2, 2, 2);
    pageHostLayout->setSpacing(8);
    auto* pageHeader = new QHBoxLayout;
    auto* pageTitle = new QLabel;
    pageTitle->setObjectName(QStringLiteral("networkDiagnosticsPageTitle"));
    pageTitle->setAccessibleName(QStringLiteral("Current diagnostics page"));
    pageHeader->addWidget(pageTitle);
    pageHeader->addStretch();

    auto* rangeLabel = new QLabel("Timeframe");
    rangeLabel->setAccessibleName(QStringLiteral("Chart timeframe"));
    m_rangeCombo = new QComboBox(this);
    m_rangeCombo->setObjectName(QStringLiteral("networkDiagnosticsTimeframe"));
    m_rangeCombo->setAccessibleName(QStringLiteral("Chart timeframe"));
    m_rangeCombo->setAccessibleDescription(
        QStringLiteral("Choose how much recent diagnostic history the charts display."));
    m_rangeCombo->setFixedWidth(132);
    m_rangeCombo->addItem("1 minute", 60);
    m_rangeCombo->addItem("5 minutes", 5 * 60);
    m_rangeCombo->addItem("15 minutes", 15 * 60);
    m_rangeCombo->addItem("1 hour", 60 * 60);
    m_rangeCombo->addItem("1 day", 24 * 60 * 60);
    m_rangeCombo->addItem("1 week", 7 * 24 * 60 * 60);

    pageHeader->addWidget(rangeLabel);
    pageHeader->addWidget(m_rangeCombo);
    pageHostLayout->addLayout(pageHeader);

    auto* pages = new QStackedWidget;
    pages->setObjectName(QStringLiteral("networkDiagnosticsPages"));
    pages->setAccessibleName(QStringLiteral("Network Diagnostics page content"));
    pageHostLayout->addWidget(pages, 1);
    split->addWidget(pageHost);
    split->setStretchFactor(0, 0);
    split->setStretchFactor(1, 1);
    split->setSizes({245, 735});
    body->addWidget(split, 1);

    // Category headers are bold and dimmed. Source the dim colour from the same
    // ThemeManager token system that styles the rest of the tree (a bare
    // QPalette colour would be decoupled from the theme), resolved once and
    // captured by value so the lambda needn't capture `this`. The base ::item
    // QSS rule sets no colour, so this per-item foreground is honoured for the
    // non-selected header rows.
    const QColor categoryTextColor =
        AetherSDR::ThemeManager::instance().color(this, "color.canon.muted");
    auto addCategory = [navigation, categoryTextColor](const QString& name) {
        auto* item = new QTreeWidgetItem(navigation, {name});
        item->setFlags(Qt::ItemIsEnabled);
        item->setForeground(0, categoryTextColor);
        QFont font = item->font(0);
        font.setBold(true);
        item->setFont(0, font);
        return item;
    };
    QTreeWidgetItem* statusCategory = addCategory(QStringLiteral("STATUS"));
    QTreeWidgetItem* trendsCategory = addCategory(QStringLiteral("TRENDS"));
    QTreeWidgetItem* supportCategory = addCategory(QStringLiteral("SUPPORT"));

    auto addPage = [pages](QTreeWidgetItem* category, QWidget* page,
                           const QString& name, const QString& keywords) {
        const int index = pages->addWidget(page);
        auto* item = new QTreeWidgetItem(category, {name});
        item->setData(0, Qt::UserRole, index);
        item->setData(0, Qt::UserRole + 1, keywords);
        item->setToolTip(0, keywords);
        return item;
    };
    auto* overviewPage = new QWidget(this);
    auto* overviewLayout = new QGridLayout(overviewPage);
    overviewLayout->setContentsMargins(8, 8, 8, 8);
    overviewLayout->setHorizontalSpacing(12);
    overviewLayout->setVerticalSpacing(12);
    overviewLayout->setColumnStretch(0, 1);
    overviewLayout->setColumnStretch(1, 1);
    overviewLayout->setColumnStretch(2, 1);
    overviewLayout->setColumnStretch(3, 1);
    QTreeWidgetItem* firstItem = addPage(statusCategory, overviewPage, QStringLiteral("Overview"),
        QStringLiteral("health status summary quality connection latency loss audio buffer troubleshoot"));

    auto* detailsScroll = new QScrollArea(this);
    detailsScroll->setWidgetResizable(true);
    detailsScroll->setFrameShape(QFrame::NoFrame);
    addPage(statusCategory, detailsScroll, QStringLiteral("Connection Details"),
        QStringLiteral("details route source ip tcp udp endpoint packet streams bitrate throttle support"));

    auto* content = new QWidget;
    detailsScroll->setWidget(content);
    auto* contentLayout = new QGridLayout(content);
    contentLayout->setContentsMargins(6, 6, 6, 6);
    contentLayout->setColumnStretch(0, 1);
    contentLayout->setColumnStretch(1, 1);
    contentLayout->setColumnMinimumWidth(0, 430);
    contentLayout->setColumnMinimumWidth(1, 430);
    contentLayout->setHorizontalSpacing(12);
    contentLayout->setVerticalSpacing(8);
    content->setMinimumWidth(900);

    auto makeVal = [](const QString& init = "") {
        static constexpr int kValueColumnWidth = 230;
        auto* l = new QLabel(init);
        l->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        l->setWordWrap(false);
        l->setMinimumWidth(kValueColumnWidth);
        l->setMaximumWidth(kValueColumnWidth);
        l->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        l->setMinimumHeight(l->fontMetrics().height() + 1);
        AetherSDR::ThemeManager::instance().applyStyleSheet(l, "QLabel { color: {{color.canon.inkSoft}}; font-weight: 600; }");
        return l;
    };

    auto makeDim = [&](const QString& init = "") {
        return makeVal(init);
    };

    auto makeNote = [](const QString& text) {
        auto* l = new QLabel(text);
        l->setWordWrap(true);
        AetherSDR::ThemeManager::instance().applyStyleSheet(l, "QLabel { color: {{color.canon.muted}}; font-size: 10px; line-height: 1.1; }");
        return l;
    };

    auto makeHealthCard = [](const QString& title, const QString& subtitle) {
        auto* card = makeDiagnosticsPanel(title);
        card->setMinimumHeight(96);
        auto* layout = diagnosticsPanelLayout(card);
        auto* value = new QLabel("--");
        value->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        value->setMinimumHeight(value->fontMetrics().height() + 4);
        AetherSDR::ThemeManager::instance().applyStyleSheet(value, "QLabel { color: {{color.canon.ink}}; font-weight: 700; font-size: 18px; }");
        auto* hint = new QLabel(subtitle);
        hint->setWordWrap(true);
        AetherSDR::ThemeManager::instance().applyStyleSheet(hint, "QLabel { color: {{color.canon.muted}}; font-size: 11px; }");
        layout->addWidget(value);
        layout->addWidget(hint);
        layout->addStretch();
        return std::pair<QFrame*, QLabel*>{card, value};
    };

    const auto statusCard = makeHealthCard("Status", "Overall connection quality");
    m_overviewStatusValue = statusCard.second;
    // Throttle badge: inserted before the stretch in the Status card layout
    m_throttleBadge = new QLabel;
    m_throttleBadge->setVisible(false);
    m_throttleBadge->setWordWrap(false);
    m_throttleBadge->setStyleSheet(
        QStringLiteral("QLabel { color: %1; font-size: 10px; font-weight: 600; "
                       "background: rgba(204,153,0,0.12); border: 1px solid rgba(204,153,0,0.35); "
                       "border-radius: 3px; padding: 1px 5px; }").arg(kThrottleAmber));
    if (auto* lay = diagnosticsPanelLayout(statusCard.first)) {
        // layout indices: 0=value, 1=hint, 2=stretch — insert badge before stretch
        lay->insertWidget(2, m_throttleBadge);
    }
    overviewLayout->addWidget(statusCard.first, 0, 0);
    const auto latencyCard = makeHealthCard("Latency", "Round-trip time");
    m_overviewLatencyValue = latencyCard.second;
    // The radio side's own view of a tailnet link, under the client's RTT.
    if (QVBoxLayout* latencyLayout = diagnosticsPanelLayout(latencyCard.first)) {
        m_overviewTunnelLatencyLabel = new QLabel;
        m_overviewTunnelLatencyLabel->setTextFormat(Qt::PlainText);
        m_overviewTunnelLatencyLabel->setWordWrap(true);
        m_overviewTunnelLatencyLabel->setAccessibleName(QStringLiteral("Tunnel latency"));
        AetherSDR::ThemeManager::instance().applyStyleSheet(
            m_overviewTunnelLatencyLabel,
            "QLabel { color: {{color.canon.ink}}; font-weight: 600; font-size: 12px; }");
        m_overviewTunnelLatencyLabel->setVisible(false);
        latencyLayout->insertWidget(latencyLayout->count() - 1, m_overviewTunnelLatencyLabel);
    }
    overviewLayout->addWidget(latencyCard.first, 0, 1);
    const auto lossCard = makeHealthCard("Packet Loss", "Recent sequence gaps");
    m_overviewLossValue = lossCard.second;
    overviewLayout->addWidget(lossCard.first, 0, 2);
    const auto audioCard = makeHealthCard("Audio Buffer", "Current playback cushion");
    m_overviewAudioValue = audioCard.second;
    overviewLayout->addWidget(audioCard.first, 0, 3);

    // ── Network Status group ─────────────────────────────────────────────
    auto* statusGroup = makeDiagnosticsPanel("Network Status");
    statusGroup->setMinimumWidth(430);
    auto* statusGrid = new QGridLayout;
    statusGrid->setContentsMargins(0, 0, 0, 0);
    statusGrid->setColumnStretch(1, 1);
    statusGrid->setVerticalSpacing(2);
    statusGrid->setHorizontalSpacing(12);
    addDiagnosticsPanelContent(statusGroup, statusGrid);

    int row = 0;
    statusGrid->addWidget(makeNote(
        "Connection path and TCP latency. Use this to confirm the selected route "
        "to the radio is stable."), row++, 0, 1, 2);
    statusGrid->addWidget(new QLabel("Status:"), row, 0);
    m_statusLabel = makeVal();
    statusGrid->addWidget(m_statusLabel, row++, 1);

    statusGrid->addWidget(new QLabel("Target Radio IP:"), row, 0);
    m_targetIpLabel = makeVal();
    statusGrid->addWidget(m_targetIpLabel, row++, 1);

    statusGrid->addWidget(new QLabel("Selected Source:"), row, 0);
    m_sourcePathLabel = makeVal();
    m_sourcePathLabel->setWordWrap(true);
    statusGrid->addWidget(m_sourcePathLabel, row++, 1);

    statusGrid->addWidget(new QLabel("Local TCP:"), row, 0);
    m_tcpEndpointLabel = makeVal();
    statusGrid->addWidget(m_tcpEndpointLabel, row++, 1);

    statusGrid->addWidget(new QLabel("Local UDP:"), row, 0);
    m_udpEndpointLabel = makeVal();
    statusGrid->addWidget(m_udpEndpointLabel, row++, 1);

    statusGrid->addWidget(new QLabel("First UDP Packet:"), row, 0);
    m_udpSeenLabel = makeVal();
    statusGrid->addWidget(m_udpSeenLabel, row++, 1);

    statusGrid->addWidget(new QLabel("Latency (RTT):"), row, 0);
    m_rttLabel = makeVal();
    statusGrid->addWidget(m_rttLabel, row++, 1);

    statusGrid->addWidget(new QLabel("Max Latency (RTT):"), row, 0);
    m_maxRttLabel = makeVal();
    statusGrid->addWidget(m_maxRttLabel, row++, 1);

    // ── Stream Rates group ───────────────────────────────────────────────
    auto* rateGroup = makeDiagnosticsPanel("Incoming Stream Rates");
    rateGroup->setMinimumWidth(430);
    auto* rateGrid = new QGridLayout;
    rateGrid->setContentsMargins(0, 0, 0, 0);
    rateGrid->setColumnStretch(1, 1);
    rateGrid->setVerticalSpacing(2);
    rateGrid->setHorizontalSpacing(12);
    addDiagnosticsPanelContent(rateGroup, rateGrid);

    row = 0;
    rateGrid->addWidget(makeNote(
        "Current receive/transmit bitrates by stream type. Large swings can indicate "
        "bursty delivery even when no packets are lost."), row++, 0, 1, 2);
    rateGrid->addWidget(new QLabel("Audio:"), row, 0);
    m_audioRateLabel = makeVal();
    rateGrid->addWidget(m_audioRateLabel, row++, 1);

    rateGrid->addWidget(new QLabel("FFT:"), row, 0);
    m_fftRateLabel = makeVal();
    rateGrid->addWidget(m_fftRateLabel, row++, 1);

    rateGrid->addWidget(new QLabel("Waterfall:"), row, 0);
    m_wfRateLabel = makeVal();
    rateGrid->addWidget(m_wfRateLabel, row++, 1);

    rateGrid->addWidget(new QLabel("Meters:"), row, 0);
    m_meterRateLabel = makeVal();
    rateGrid->addWidget(m_meterRateLabel, row++, 1);

    rateGrid->addWidget(new QLabel("DAX:"), row, 0);
    m_daxRateLabel = makeDim();
    rateGrid->addWidget(m_daxRateLabel, row++, 1);

    rateGrid->addWidget(new QLabel("Total RX:"), row, 0);
    m_rxRateLabel = makeVal();
    rateGrid->addWidget(m_rxRateLabel, row++, 1);

    rateGrid->addWidget(new QLabel("Total TX:"), row, 0);
    m_txRateLabel = makeDim();
    rateGrid->addWidget(m_txRateLabel, row++, 1);

    // ── Packet Loss group ────────────────────────────────────────────────
    auto* dropGroup = makeDiagnosticsPanel("Packet Loss (Sequence Gaps)");
    dropGroup->setMinimumWidth(430);
    auto* dropGrid = new QGridLayout;
    dropGrid->setContentsMargins(0, 0, 0, 0);
    dropGrid->setColumnStretch(1, 1);
    dropGrid->setVerticalSpacing(2);
    dropGrid->setHorizontalSpacing(12);
    addDiagnosticsPanelContent(dropGroup, dropGrid);

    row = 0;
    dropGrid->addWidget(makeNote(
        "Audio, FFT, waterfall and meter loss is resolved after a short reorder wait. "
        "Reordered counts late arrivals separately. DAX still counts arrival-order "
        "breaks. Late counts display fragments discarded after their frame was replaced."), row++, 0, 1, 2);
    dropGrid->addWidget(new QLabel("Audio:"), row, 0);
    m_audioDropLabel = makeDim();
    dropGrid->addWidget(m_audioDropLabel, row++, 1);

    dropGrid->addWidget(new QLabel("FFT:"), row, 0);
    m_fftDropLabel = makeDim();
    dropGrid->addWidget(m_fftDropLabel, row++, 1);

    dropGrid->addWidget(new QLabel("Waterfall:"), row, 0);
    m_wfDropLabel = makeDim();
    dropGrid->addWidget(m_wfDropLabel, row++, 1);

    dropGrid->addWidget(new QLabel("Meters:"), row, 0);
    m_meterDropLabel = makeDim();
    dropGrid->addWidget(m_meterDropLabel, row++, 1);

    dropGrid->addWidget(new QLabel("DAX:"), row, 0);
    m_daxDropLabel = makeDim();
    dropGrid->addWidget(m_daxDropLabel, row++, 1);

    m_droppedLabel = new QLabel;
    m_droppedLabel->setAlignment(Qt::AlignCenter);
    m_droppedLabel->setWordWrap(true);
    m_droppedLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_droppedLabel, "QLabel { color: {{color.canon.inkSoft}}; font-weight: 600; }");
    dropGrid->addWidget(m_droppedLabel, row++, 0, 1, 2);

    // ── Audio Playback group ──────────────────────────────────────────────
    auto* audioGroup = makeDiagnosticsPanel("Audio Playback");
    audioGroup->setMinimumWidth(430);
    auto* audioGrid = new QGridLayout;
    audioGrid->setContentsMargins(0, 0, 0, 0);
    audioGrid->setColumnStretch(1, 1);
    audioGrid->setVerticalSpacing(2);
    audioGrid->setHorizontalSpacing(12);
    addDiagnosticsPanelContent(audioGroup, audioGrid);

    row = 0;
    audioGrid->addWidget(makeNote(
        "Radio-to-PC speaker audio health. The stream rate should stay near 24 kHz while audio is playing. "
        "The Audio Health page shows per-stream rows and timing trends."),
        row++, 0, 1, 2);

    audioGrid->addWidget(new QLabel("Health:"), row, 0);
    m_audioStreamHealthLabel = makeVal();
    m_audioStreamHealthLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_audioStreamHealthLabel->setWordWrap(true);
    m_audioStreamHealthLabel->setMinimumWidth(0);
    m_audioStreamHealthLabel->setMaximumWidth(QWIDGETSIZE_MAX);
    m_audioStreamHealthLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_audioStreamHealthLabel->setToolTip(
        "Possible values:\n"
        "- Healthy: stream is current, near 24 kHz, with no recent packet gaps or repeated late arrivals.\n"
        "- Measuring RX audio: waiting for enough packets to calculate timing.\n"
        "- No recent RX audio: the stream exists but packets stopped arriving.\n"
        "- Audio stream is arriving too slowly: feed rate is low or slow-delivery delay is building.\n"
        "- Audio packets are repeatedly late: late arrivals are recurring enough to threaten the playback buffer.\n"
        "- Audio packet gaps detected: VITA sequence numbers indicate missing audio packets.\n"
        "- Playback buffer ran low recently: local output briefly ran low, but the network stream may still be healthy.");
    audioGrid->addWidget(m_audioStreamHealthLabel, row++, 1);

    audioGrid->addWidget(new QLabel("Stream Status:"), row, 0);
    m_audioStreamLabel = makeVal();
    m_audioStreamLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_audioStreamLabel->setWordWrap(true);
    m_audioStreamLabel->setMinimumWidth(0);
    m_audioStreamLabel->setMaximumWidth(QWIDGETSIZE_MAX);
    m_audioStreamLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    audioGrid->addWidget(m_audioStreamLabel, row++, 1);

    audioGrid->addWidget(new QLabel("Avg Stream Rate:"), row, 0);
    m_audioFeedRateLabel = makeVal();
    audioGrid->addWidget(m_audioFeedRateLabel, row++, 1);

    audioGrid->addWidget(new QLabel("Worst Slow Delivery:"), row, 0);
    m_audioFeedDeficitLabel = makeVal();
    audioGrid->addWidget(m_audioFeedDeficitLabel, row++, 1);

    audioGrid->addWidget(new QLabel("Late Arrivals:"), row, 0);
    m_audioLateGapLabel = makeVal();
    audioGrid->addWidget(m_audioLateGapLabel, row++, 1);

    audioGrid->addWidget(new QLabel("Support Details:"), row, 0);
    m_audioStreamsDetailLabel = new QLabel;
    m_audioStreamsDetailLabel->setWordWrap(true);
    m_audioStreamsDetailLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_audioStreamsDetailLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_audioStreamsDetailLabel, "QLabel { color: {{color.canon.muted}}; font-size: 10px; }");
    m_audioStreamsDetailLabel->setToolTip(
        "The radio normally sends one mixed PC speaker stream. Use the Audio Health page for per-stream timing rows.");
    audioGrid->addWidget(m_audioStreamsDetailLabel, row++, 1);

    audioGrid->addWidget(new QLabel("RX Buffer Now:"), row, 0);
    m_audioBufferLabel = makeVal();
    audioGrid->addWidget(m_audioBufferLabel, row++, 1);

    audioGrid->addWidget(new QLabel("RX Buffer Peak:"), row, 0);
    m_audioBufferPeakLabel = makeVal();
    audioGrid->addWidget(m_audioBufferPeakLabel, row++, 1);

    audioGrid->addWidget(new QLabel("Playback Underruns:"), row, 0);
    m_audioUnderrunLabel = makeVal();
    audioGrid->addWidget(m_audioUnderrunLabel, row++, 1);

    audioGrid->addWidget(new QLabel("Underruns (last sec):"), row, 0);
    m_audioUnderrunRateLabel = makeVal();
    audioGrid->addWidget(m_audioUnderrunRateLabel, row++, 1);

    audioGrid->addWidget(new QLabel("Audio Arrival Gap:"), row, 0);
    m_audioPacketGapLabel = makeVal();
    audioGrid->addWidget(m_audioPacketGapLabel, row++, 1);

    audioGrid->addWidget(new QLabel("Max Arrival Gap:"), row, 0);
    m_audioPacketGapMaxLabel = makeVal();
    audioGrid->addWidget(m_audioPacketGapMaxLabel, row++, 1);

    audioGrid->addWidget(new QLabel("Network Jitter:"), row, 0);
    m_audioJitterLabel = makeVal();
    audioGrid->addWidget(m_audioJitterLabel, row++, 1);

    contentLayout->addWidget(statusGroup, 0, 0);
    contentLayout->addWidget(rateGroup, 0, 1);
    contentLayout->addWidget(dropGroup, 1, 0);
    contentLayout->addWidget(audioGroup, 1, 1);

    // ── Adaptive Throttle subsection ─────────────────────────────────────
    m_throttleSection = makeDiagnosticsPanel("Adaptive Frame-Rate Throttle");
    m_throttleSection->setVisible(false);
    auto* throttleGrid = new QGridLayout;
    throttleGrid->setContentsMargins(0, 0, 0, 0);
    throttleGrid->setColumnStretch(1, 1);
    throttleGrid->setVerticalSpacing(2);
    throttleGrid->setHorizontalSpacing(12);
    addDiagnosticsPanelContent(m_throttleSection, throttleGrid);

    int throttleRow = 0;
    throttleGrid->addWidget(makeNote(
        "Adaptive throttle reduces panadapter frame rates when latency or loss is detected. "
        "The cap lifts automatically once link quality stabilises."), throttleRow++, 0, 1, 2);

    throttleGrid->addWidget(new QLabel("Current State:"), throttleRow, 0);
    m_throttleStateLabel = makeVal();
    throttleGrid->addWidget(m_throttleStateLabel, throttleRow++, 1);

    throttleGrid->addWidget(new QLabel("Pending Lift:"), throttleRow, 0);
    m_throttleDwellLabel = makeVal();
    throttleGrid->addWidget(m_throttleDwellLabel, throttleRow++, 1);

    throttleGrid->addWidget(new QLabel("Sessions This Run:"), throttleRow, 0);
    m_throttleSessionLabel = makeVal();
    throttleGrid->addWidget(m_throttleSessionLabel, throttleRow++, 1);

    contentLayout->addWidget(m_throttleSection, 2, 0, 1, 2);

    // ── Remote Link (Tailscale) subsection ───────────────────────────────
    m_tunnelSection = makeDiagnosticsPanel("Remote Link (Tailscale)");
    m_tunnelSection->setVisible(false);
    auto* tunnelGrid = new QGridLayout;
    tunnelGrid->setContentsMargins(0, 0, 0, 0);
    tunnelGrid->setColumnStretch(1, 1);
    tunnelGrid->setVerticalSpacing(2);
    tunnelGrid->setHorizontalSpacing(12);
    addDiagnosticsPanelContent(m_tunnelSection, tunnelGrid);

    int tunnelRow = 0;
    tunnelGrid->addWidget(makeNote(
        "Reported by the remote-access container in the radio. Breaks before the tunnel "
        "happened inside the radio; breaks added by the tunnel happened between the radio "
        "and this computer."), tunnelRow++, 0, 1, 2);

    auto addTunnelRow = [&](const QString& name, QLabel** label) {
        tunnelGrid->addWidget(new QLabel(name), tunnelRow, 0);
        *label = makeVal(QStringLiteral("--"));
        (*label)->setTextFormat(Qt::PlainText);   // path, relay and version come from the shim
        (*label)->setAccessibleName(name.chopped(1));
        tunnelGrid->addWidget(*label, tunnelRow++, 1);
    };
    addTunnelRow(QStringLiteral("Path:"), &m_tunnelPathLabel);
    addTunnelRow(QStringLiteral("On This Path:"), &m_tunnelPathAgeLabel);
    addTunnelRow(QStringLiteral("Radio-Side RTT:"), &m_tunnelRttLabel);
    addTunnelRow(QStringLiteral("To / From This Client:"), &m_tunnelRatesLabel);
    addTunnelRow(QStringLiteral("Breaks Before Tunnel:"), &m_tunnelRadioBreaksLabel);
    addTunnelRow(QStringLiteral("Breaks Added by Tunnel:"), &m_tunnelAddedBreaksLabel);
    addTunnelRow(QStringLiteral("Send Failures:"), &m_tunnelSendFailuresLabel);
    addTunnelRow(QStringLiteral("Container:"), &m_tunnelShimLabel);

    contentLayout->addWidget(m_tunnelSection, 3, 0, 1, 2);

    m_overviewLatencyGraph = new TimeSeriesGraphWidget("Latency and Jitter", " ms");
    m_overviewLossGraph = new TimeSeriesGraphWidget("Recent Packet Loss", "%");
    m_overviewRatesGraph = new TimeSeriesGraphWidget("Total Stream Rates", " kbps");
    m_overviewRatesGraph->setLogScale(true);
    m_overviewAudioGraph = new TimeSeriesGraphWidget("RX Audio Timing", " ms");
    m_overviewAudioGraph->setPrimaryAxisSeries("Buffer");
    overviewLayout->addWidget(m_overviewLatencyGraph, 1, 0, 1, 2);
    overviewLayout->addWidget(m_overviewLossGraph, 1, 2, 1, 2);
    overviewLayout->addWidget(m_overviewRatesGraph, 2, 0, 1, 2);
    overviewLayout->addWidget(m_overviewAudioGraph, 2, 2, 1, 2);

    auto makeGraphPage = [&addPage, trendsCategory](const QString& pageName,
                                                    const QString& keywords,
                                                    TimeSeriesGraphWidget** graph,
                                                    const QString& title,
                                                    const QString& suffix) {
        auto* page = new QWidget;
        auto* layout = new QVBoxLayout(page);
        layout->setContentsMargins(8, 8, 8, 8);
        *graph = new TimeSeriesGraphWidget(title, suffix, page);
        layout->addWidget(*graph);
        addPage(trendsCategory, page, pageName, keywords);
        return page;
    };
    makeGraphPage(QStringLiteral("Latency & Jitter"),
        QStringLiteral("latency rtt jitter arrival gap delay slow connection ping"),
        &m_latencyGraph, QStringLiteral("Latency, Arrival Gap, and Jitter"), QStringLiteral(" ms"));
    QWidget* ratesPage = makeGraphPage(QStringLiteral("Stream Rates"),
        QStringLiteral("rates bitrate bandwidth throughput rx tx fft waterfall meters dax traffic"),
        &m_ratesGraph, QStringLiteral("Incoming Stream Rates"), QStringLiteral(" kbps"));
    m_ratesGraph->setLogScale(true);
    if (auto* ratesLayout = qobject_cast<QVBoxLayout*>(ratesPage->layout())) {
        m_fpsCapGraph = new TimeSeriesGraphWidget("Adaptive Throttle — FPS Cap", " fps", ratesPage);
        m_fpsCapGraph->setMinimumHeight(120);
        m_fpsCapGraph->setMaximumHeight(160);
        ratesLayout->addWidget(m_fpsCapGraph);
    }
    makeGraphPage(QStringLiteral("Packet Loss"),
        QStringLiteral("packet loss dropped missing sequence gaps vita udp network"),
        &m_lossGraph, QStringLiteral("Packet Loss by Stream"), QStringLiteral("%"));

    QWidget* audioPage = makeGraphPage(QStringLiteral("Audio Health"),
        QStringLiteral("audio speaker buffer underrun late packets gaps stream slow delivery feed rate"),
        &m_audioGraph, QStringLiteral("RX Audio Buffer and Timing"), QStringLiteral(" ms"));
    m_audioGraph->setPrimaryAxisSeries("Buffer");
    if (auto* audioLayout = qobject_cast<QVBoxLayout*>(audioPage->layout())) {
        audioLayout->setSpacing(8);
        auto* audioNote = new QLabel(
            "PC speaker audio is normally one radio-mixed stream. If more than one transport stream appears, "
            "each row below is shown separately; slice letters list the unmuted slices feeding the speaker mix.",
            audioPage);
        audioNote->setWordWrap(true);
        AetherSDR::ThemeManager::instance().applyStyleSheet(
            audioNote, "QLabel { color: {{color.canon.muted}}; font-size: 11px; }");
        audioLayout->insertWidget(0, audioNote);

        m_audioStreamsTable = new QTableWidget(0, 9, audioPage);
        m_audioStreamsTable->setObjectName(QStringLiteral("networkDiagnosticsAudioStreams"));
        m_audioStreamsTable->setHorizontalHeaderLabels({
            "Stream", "Source", "Format", "Rate", "Slow Delivery",
            "Late", "Packet Gaps", "Worst Gap", "Last Packet"
        });
        m_audioStreamsTable->verticalHeader()->setVisible(false);
        m_audioStreamsTable->horizontalHeader()->setStretchLastSection(false);
        m_audioStreamsTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        m_audioStreamsTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        m_audioStreamsTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
        m_audioStreamsTable->setSelectionMode(QAbstractItemView::NoSelection);
        m_audioStreamsTable->setFocusPolicy(Qt::NoFocus);
        m_audioStreamsTable->setAlternatingRowColors(true);
        m_audioStreamsTable->setMinimumHeight(136);
        m_audioStreamsTable->setMaximumHeight(190);
        audioLayout->insertWidget(1, m_audioStreamsTable);

        m_audioFeedGraph = new TimeSeriesGraphWidget("RX Audio Stream Rate vs Target", " Hz", audioPage);
        audioLayout->addWidget(m_audioFeedGraph, 1);
    }

    auto* waveformScroll = new QScrollArea(this);
    waveformScroll->setObjectName(QStringLiteral("DigitalVoiceWaveformDiagnosticsTab"));
    waveformScroll->setAccessibleName(QStringLiteral("Digital voice diagnostics"));
    waveformScroll->setWidgetResizable(true);
    waveformScroll->setFrameShape(QFrame::NoFrame);
    waveformScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    waveformScroll->verticalScrollBar()->setObjectName(
        QStringLiteral("DigitalVoiceWaveformScrollBar"));
    m_digitalVoiceWaveformTab = waveformScroll;

    auto* waveformContent = new QWidget(waveformScroll);
    waveformContent->setObjectName(QStringLiteral("DigitalVoiceWaveformDiagnosticsContent"));
    waveformScroll->setWidget(waveformContent);

    auto* waveformLayout = new QVBoxLayout(waveformContent);
    waveformLayout->setContentsMargins(8, 8, 8, 8);
    waveformLayout->setSpacing(8);
    waveformLayout->setSizeConstraint(QLayout::SetMinimumSize);

    auto* waveformSummary = makeDiagnosticsPanel("Digital Voice Delivery");
    auto* waveformSummaryGrid = new QGridLayout;
    waveformSummaryGrid->setContentsMargins(0, 0, 0, 0);
    waveformSummaryGrid->setHorizontalSpacing(24);
    waveformSummaryGrid->setVerticalSpacing(3);
    for (int column = 0; column < 3; ++column) {
        waveformSummaryGrid->setColumnStretch(column, 1);
    }
    addDiagnosticsPanelContent(waveformSummary, waveformSummaryGrid);

    auto addWaveformMetric = [waveformSummaryGrid](
                                 int metricRow,
                                 int column,
                                 const QString& title,
                                 const QString& accessibleName,
                                 QLabel** valueLabel,
                                 int valueLines = 1) {
        auto* titleLabel = new QLabel(title);
        AetherSDR::ThemeManager::instance().applyStyleSheet(
            titleLabel,
            "QLabel { color: {{color.canon.muted}}; font-size: 11px; }");
        *valueLabel = new QLabel(QStringLiteral("--"));
        (*valueLabel)->setAccessibleName(accessibleName);
        (*valueLabel)->setMinimumHeight(
            (*valueLabel)->fontMetrics().lineSpacing() * valueLines + 2);
        AetherSDR::ThemeManager::instance().applyStyleSheet(
            *valueLabel,
            "QLabel { color: {{color.canon.ink}}; font-weight: 700; }");
        const int row = metricRow * 2;
        waveformSummaryGrid->addWidget(titleLabel, row, column);
        waveformSummaryGrid->addWidget(*valueLabel, row + 1, column);
    };
    addWaveformMetric(0, 0, "Mode", "Active digital voice mode",
                      &m_digitalVoiceWaveformModeLabel);
    addWaveformMetric(0, 1, "Health", "Digital voice waveform health",
                      &m_digitalVoiceWaveformHealthLabel);
    addWaveformMetric(0, 2, "RX sample rate", "Digital voice waveform receive sample rate",
                      &m_digitalVoiceWaveformRateLabel);
    addWaveformMetric(1, 0, "VITA sequence gaps", "Digital voice VITA sequence gaps",
                      &m_digitalVoiceWaveformGapLabel);
    addWaveformMetric(1, 1, "Inferred source blocks", "D-STAR inferred missing source blocks",
                      &m_digitalVoiceWaveformSourceLabel);
    addWaveformMetric(1, 2, "Turnaround", "Digital voice waveform processing turnaround",
                      &m_digitalVoiceWaveformTurnaroundLabel);
    addWaveformMetric(2, 0, "RX queue depth", "Digital voice receive processing queue depth",
                      &m_digitalVoiceWaveformQueueLabel);
    addWaveformMetric(2, 1, "TX sample rate", "Digital voice transmit sample rate",
                      &m_digitalVoiceWaveformTxRateLabel);
    addWaveformMetric(2, 2, "TX encoding", "Digital voice transmit encoding quality",
                      &m_digitalVoiceWaveformTxQualityLabel, 2);
    addWaveformMetric(3, 0, "TX pre-roll / drain", "Digital voice transmit pre-roll and drain",
                      &m_digitalVoiceWaveformTxTailLabel, 2);
    waveformLayout->addWidget(waveformSummary);

    static constexpr int kDigitalVoiceGraphMinimumHeight = 190;
    m_digitalVoiceWaveformRateGraph = new TimeSeriesGraphWidget(
        "Digital Voice Waveform Rate", " ksps", waveformContent);
    m_digitalVoiceWaveformRateGraph->setMinimumHeight(kDigitalVoiceGraphMinimumHeight);
    m_digitalVoiceWaveformRateGraph->setFixedYRange(22.0, 24.5);
    m_digitalVoiceWaveformErrorGraph = new TimeSeriesGraphWidget(
        "Digital Voice Delivery Errors", "/s", waveformContent);
    m_digitalVoiceWaveformErrorGraph->setMinimumHeight(kDigitalVoiceGraphMinimumHeight);
    waveformLayout->addWidget(m_digitalVoiceWaveformRateGraph, 1);
    waveformLayout->addWidget(m_digitalVoiceWaveformErrorGraph, 1);
    m_digitalVoiceWaveformNavigationItem = addPage(
        trendsCategory,
        m_digitalVoiceWaveformTab,
        QStringLiteral("Digital Voice"),
        QStringLiteral("digital voice d-star waveform vita samples gaps delivery rx tx thumbdv"));
    m_digitalVoiceWaveformNavigationItem->setHidden(true);

#ifdef Q_OS_WIN
    addPage(statusCategory, buildFirewallPage(), QStringLiteral("Windows Firewall"),
        QStringLiteral("windows defender firewall blocked block allow rule prompt update "
                       "discovery qrz map kiwisdr update check external services norton antivirus"));
#endif

    QWidget* logsTab = buildLogsTab();
    addPage(supportCategory, logsTab, QStringLiteral("Application Logs"),
        QStringLiteral("logs errors warnings commands status discovery support export follow live filter"));

    // TCI client list — only when a TCI server instance is available.
    QWidget* tciTab = nullptr;
#ifdef HAVE_WEBSOCKETS
    if (m_tci) {
        tciTab = buildTciTab();
        addPage(supportCategory, tciTab, QStringLiteral("TCI Clients"),
            QStringLiteral("tci websocket clients wsjt-x skimmer iq audio monitor connections messages"));
    }
#endif

    // ── Close button ─────────────────────────────────────────────────────
    auto* closeBtn = new QPushButton("Close");
    closeBtn->setFixedWidth(80);
    auto* btnRow = new QHBoxLayout;
    btnRow->addStretch();
    btnRow->addWidget(closeBtn);
    body->addLayout(btnRow);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);

    // Refresh every second
    connect(m_rangeCombo, &QComboBox::currentIndexChanged, this, [this] {
        updateCharts();
    });
    connect(navigation, &QTreeWidget::currentItemChanged, this,
            [pages, pageTitle, rangeLabel, navigation, this, logsTab, tciTab](
                QTreeWidgetItem* current, QTreeWidgetItem* previous) {
        if (!current) {
            return;
        }
        if (!current->parent()) {
            const bool movingDown = previous && navigation->itemAbove(current) == previous;
            QTreeWidgetItem* next = movingDown ? navigation->itemBelow(current)
                                               : navigation->itemAbove(current);
            // At a list edge the directional neighbour is null (e.g. arrow-up
            // onto the first category, whose itemAbove() is null) — fall back
            // to the nearest page in the opposite direction so the highlight
            // never strands on a header with no page shown.
            if (!next || !next->parent()) {
                next = movingDown ? navigation->itemAbove(current)
                                  : navigation->itemBelow(current);
            }
            if (next && next->parent()) {
                navigation->setCurrentItem(next);
            }
            return;
        }
        const int index = current->data(0, Qt::UserRole).toInt();
        pages->setCurrentIndex(index);
        pageTitle->setText(current->text(0));
        const QWidget* page = pages->widget(index);
        const bool showTimeframe = page != logsTab && page != tciTab;
        rangeLabel->setVisible(showTimeframe);
        m_rangeCombo->setVisible(showTimeframe);
    });
    connect(search, &QLineEdit::textChanged, this, [navigation](const QString& text) {
        const QString needle = text.trimmed();
        QTreeWidgetItem* firstMatch = nullptr;
        for (int i = 0; i < navigation->topLevelItemCount(); ++i) {
            QTreeWidgetItem* category = navigation->topLevelItem(i);
            bool anyVisible = false;
            for (int j = 0; j < category->childCount(); ++j) {
                QTreeWidgetItem* item = category->child(j);
                const QString haystack = item->text(0) + QStringLiteral(" ")
                    + item->data(0, Qt::UserRole + 1).toString();
                const bool matches = needle.isEmpty()
                    || haystack.contains(needle, Qt::CaseInsensitive);
                item->setHidden(!matches);
                if (matches && !firstMatch) {
                    firstMatch = item;
                }
                anyVisible = anyVisible || matches;
            }
            category->setHidden(!anyVisible);
            category->setExpanded(true);
        }
        QTreeWidgetItem* current = navigation->currentItem();
        if (firstMatch && (!current || current->isHidden())) {
            navigation->setCurrentItem(firstMatch);
            navigation->scrollToItem(firstMatch, QAbstractItemView::PositionAtCenter);
        }
    });
    auto* findAction = new QAction(this);
    findAction->setShortcut(QKeySequence::Find);
    findAction->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    connect(findAction, &QAction::triggered, search, [search] {
        search->setFocus();
        search->selectAll();
    });
    addAction(findAction);
    navigation->expandAll();
    navigation->setCurrentItem(firstItem);
    connect(&m_refreshTimer, &QTimer::timeout, this, &NetworkDiagnosticsDialog::refresh);
    m_refreshTimer.start(1000);
    connect(&m_logRefreshTimer, &QTimer::timeout, this, &NetworkDiagnosticsDialog::appendNewLogData);
    m_logRefreshTimer.start(500);
    initializeLogTail();
    applyCanonChartColors();
    connect(&AetherSDR::ThemeManager::instance(), &AetherSDR::ThemeManager::themeChanged,
            this, &NetworkDiagnosticsDialog::applyCanonChartColors);
    refresh();
}

// The charts paint their own chrome; give every one the canon palette, so
// they sit on the window's ground like the panels around them.
void NetworkDiagnosticsDialog::applyCanonChartColors()
{
    auto& tm = AetherSDR::ThemeManager::instance();
    TimeSeriesGraphWidget::ChartColors colors;
    colors.ground = tm.color(this, QStringLiteral("color.canon.nested"));
    colors.line = tm.color(this, QStringLiteral("color.canon.line"));
    colors.title = tm.color(this, QStringLiteral("color.canon.ink"));
    colors.text = tm.color(this, QStringLiteral("color.canon.muted"));
    colors.legendOff = colors.text;
    colors.legendLineOff = colors.line;
    colors.radius = 12.0;
    colors.roundGround = true;
    // TimeSeriesGraphWidget has no Q_OBJECT, so findChildren<T> can't name it.
    for (QWidget* w : findChildren<QWidget*>()) {
        if (auto* graph = dynamic_cast<TimeSeriesGraphWidget*>(w)) {
            graph->setChartColors(colors);
        }
    }
}

#ifdef HAVE_WEBSOCKETS

// TCI carries no client-identity handshake — a client is only ever known
// by its endpoint plus the streams it subscribed to. Infer a friendly
// hint from those subscriptions rather than claiming a real identity.
static QString tciRoleHint(const TciClientInfo& c)
{
    if (c.audio) return QStringLiteral("Audio (WSJT-X / digital mode)");
    if (c.iq)    return QStringLiteral("IQ stream (panadapter / SDR client)");
    if (c.rxSensors || c.txSensors || c.hwSensors)
                 return QStringLiteral("Telemetry / monitor");
    return QStringLiteral("Control only");
}

// User-assigned client aliases are stored as ONE AppSettings value holding a
// JSON {ip: name} map. The IP must NOT be used as a settings key: AppSettings
// is XML/dotted-path backed, and an address like "10.0.0.78" is an invalid
// key (segments start with a digit, ':' in IPv6) — it gets silently dropped.
static const QString kTciAliasKey = QStringLiteral("TciClientAliases");

static QHash<QString, QString> tciAliasMap()
{
    const QString raw = AppSettings::instance()
        .value(kTciAliasKey, QString()).toString();
    QHash<QString, QString> m;
    const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8());
    if (doc.isObject()) {
        const QJsonObject o = doc.object();
        for (auto it = o.begin(); it != o.end(); ++it)
            m.insert(it.key(), it.value().toString());
    }
    return m;
}

static void tciAliasSet(const QString& ip, const QString& name)
{
    if (ip.isEmpty())
        return;
    QHash<QString, QString> m = tciAliasMap();
    if (name.isEmpty())
        m.remove(ip);
    else
        m.insert(ip, name);
    QJsonObject o;
    for (auto it = m.constBegin(); it != m.constEnd(); ++it)
        o.insert(it.key(), it.value());
    AppSettings::instance().setValue(kTciAliasKey,
        QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
    AppSettings::instance().save();
}

#ifdef Q_OS_WIN
QWidget* NetworkDiagnosticsDialog::buildFirewallPage()
{
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(10);

    auto* intro = new QLabel(QStringLiteral(
        "Windows Defender Firewall keeps rules per program. After an update, a dismissed "
        "firewall prompt can leave a rule that blocks AetherSDR, which stops radio discovery "
        "and streams. Another security product that manages the firewall can also block "
        "external services such as QRZ, maps, KiwiSDR and the update check."));
    intro->setWordWrap(true);
    AetherSDR::ThemeManager::instance().applyStyleSheet(
        intro, "QLabel { color: {{color.canon.muted}}; }");
    layout->addWidget(intro);

    m_firewallSummary = new QLabel(QStringLiteral("Checking Windows Firewall\u2026"));
    m_firewallSummary->setObjectName(QStringLiteral("networkDiagnosticsFirewallSummary"));
    m_firewallSummary->setWordWrap(true);
    m_firewallSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_firewallSummary->setAccessibleName(QStringLiteral("Windows Firewall status"));
    AetherSDR::ThemeManager::instance().applyStyleSheet(
        m_firewallSummary, "QLabel { color: {{color.canon.ink}}; font-weight: bold; }");
    layout->addWidget(m_firewallSummary);

    m_firewallDetails = new QLabel;
    m_firewallDetails->setObjectName(QStringLiteral("networkDiagnosticsFirewallDetails"));
    m_firewallDetails->setWordWrap(true);
    m_firewallDetails->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_firewallDetails->setAccessibleName(QStringLiteral("Windows Firewall rules for AetherSDR"));
    AetherSDR::ThemeManager::instance().applyStyleSheet(
        m_firewallDetails, "QLabel { color: {{color.canon.muted}}; }");
    layout->addWidget(m_firewallDetails);

    auto* buttons = new QHBoxLayout;
    m_firewallFixButton = new QPushButton(QStringLiteral("Fix\u2026"));
    m_firewallFixButton->setObjectName(QStringLiteral("networkDiagnosticsFirewallFix"));
    m_firewallFixButton->setAccessibleName(QStringLiteral("Fix Windows Firewall rules"));
    m_firewallFixButton->setAccessibleDescription(QStringLiteral(
        "Asks Windows for permission, then replaces AetherSDR's incoming firewall rules, "
        "including any block rule: UDP is allowed on every network, TCP on private and domain "
        "networks only. Outgoing rules are kept."));
    m_firewallFixButton->setToolTip(m_firewallFixButton->accessibleDescription());
    m_firewallFixButton->setEnabled(false);
    m_firewallRecheckButton = new QPushButton(QStringLiteral("Check again"));
    m_firewallRecheckButton->setObjectName(QStringLiteral("networkDiagnosticsFirewallRecheck"));
    m_firewallRecheckButton->setAccessibleName(QStringLiteral("Check Windows Firewall again"));
    buttons->addWidget(m_firewallFixButton);
    buttons->addWidget(m_firewallRecheckButton);
    buttons->addStretch();
    layout->addLayout(buttons);
    layout->addStretch();

    connect(m_firewallFixButton, &QPushButton::clicked, this, &NetworkDiagnosticsDialog::fixFirewall);
    connect(m_firewallRecheckButton, &QPushButton::clicked,
            this, &NetworkDiagnosticsDialog::inspectFirewall);
    inspectFirewall();
    return page;
}

void NetworkDiagnosticsDialog::inspectFirewall()
{
    if (m_firewallBusy) {
        return;
    }
    m_firewallBusy = true;
    m_firewallFixButton->setEnabled(false);
    m_firewallRecheckButton->setEnabled(false);
    m_firewallSummary->setText(QStringLiteral("Checking Windows Firewall\u2026"));
    const QString program = QCoreApplication::applicationFilePath();
    auto* watcher = new QFutureWatcher<AetherSDR::WindowsFirewall::Assessment>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        watcher->deleteLater();
        m_firewallBusy = false;
        const auto a = watcher->result();
        const QString fixError = std::exchange(m_firewallFixError, QString());
        m_firewallSummary->setText(fixError.isEmpty()
            ? a.summary
            : QStringLiteral("Fix did not complete: %1 Now: %2").arg(fixError, a.summary));
        m_firewallDetails->setText(a.details.join(QLatin1Char('\n')));
        m_firewallDetails->setVisible(!a.details.isEmpty());
        m_firewallFixButton->setEnabled(a.fixable);
        m_firewallRecheckButton->setEnabled(true);
    });
    watcher->setFuture(QtConcurrent::run([program] {
        return AetherSDR::WindowsFirewall::assess(AetherSDR::WindowsFirewall::inspect(program));
    }));
}

void NetworkDiagnosticsDialog::fixFirewall()
{
    if (m_firewallBusy) {
        return;
    }
    m_firewallBusy = true;
    m_firewallFixButton->setEnabled(false);
    m_firewallRecheckButton->setEnabled(false);
    m_firewallSummary->setText(QStringLiteral("Waiting for Windows permission\u2026"));
    const QString program = QCoreApplication::applicationFilePath();
    auto* watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        watcher->deleteLater();
        m_firewallBusy = false;
        // Re-read the firewall either way: a failed or timed-out Fix may
        // already have deleted the inbound rules, and the page must show
        // what is there now, with the failure in front of it.
        m_firewallFixError = watcher->result();
        inspectFirewall();
    });
    watcher->setFuture(QtConcurrent::run([program] {
        QString error;
        return AetherSDR::WindowsFirewall::runFix(program, &error) ? QString() : error;
    }));
}
#endif

QWidget* NetworkDiagnosticsDialog::buildTciTab()
{
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto* intro = new QLabel(
        "Applications currently connected to this radio's TCI server. "
        "TCI has no client-identity handshake, so clients are listed by "
        "network endpoint (a CTR2 on USB by its device) and the role is "
        "inferred from the streams each client has subscribed to. You can "
        "type your own label in the Name column — it is saved locally, "
        "keyed by IP address or USB device.");
    intro->setWordWrap(true);
    AetherSDR::ThemeManager::instance().applyStyleSheet(intro, "QLabel { color: {{color.canon.muted}}; }");
    layout->addWidget(intro);

    auto* clientsHdr = new QLabel(QStringLiteral("Connected clients"));
    AetherSDR::ThemeManager::instance().applyStyleSheet(clientsHdr, "QLabel { color: {{color.canon.muted}}; font-weight: bold; "
        "letter-spacing: 0.06em; }");
    layout->addWidget(clientsHdr);

    m_tciClientSummary = new QLabel;
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_tciClientSummary, "QLabel { color: {{color.canon.ink}}; font-weight: bold; }");
    layout->addWidget(m_tciClientSummary);

    m_tciClientTable = new QTableWidget(0, 8, this);
    m_tciClientTable->setObjectName(QStringLiteral("networkDiagnosticsTciClients"));
    m_tciClientTable->setHorizontalHeaderLabels(
        {QStringLiteral("Name"), QStringLiteral("Endpoint"),
         QStringLiteral("Likely role"),
         QStringLiteral("Audio"), QStringLiteral("IQ"),
         QStringLiteral("RX sensors"), QStringLiteral("TX sensors"),
         QStringLiteral("HW sensors")});
    m_tciClientTable->verticalHeader()->setVisible(false);
    // Only the Name column is editable (per-item flags set in
    // refreshTciClientTable); double-click or F2 to rename.
    m_tciClientTable->setEditTriggers(QAbstractItemView::DoubleClicked |
                                      QAbstractItemView::EditKeyPressed);
    m_tciClientTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_tciClientTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    auto* hh = m_tciClientTable->horizontalHeader();
    hh->setStretchLastSection(false);
    hh->setSectionResizeMode(0, QHeaderView::Stretch);            // Name
    hh->setSectionResizeMode(1, QHeaderView::ResizeToContents);   // Endpoint
    hh->setSectionResizeMode(2, QHeaderView::Stretch);            // Likely role
    for (int c = 3; c < 8; ++c)
        hh->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_tciClientTable, "QTableWidget { background: {{color.canon.nested}}; color: {{color.canon.ink}}; "
        "gridline-color: {{color.canon.line}}; border: 1px solid {{color.canon.line}}; }"
        "QTableWidget::item:selected { background: {{color.canon.control}}; }"
        "QHeaderView::section { background: {{color.canon.nested}}; color: {{color.canon.muted}}; "
        "border: 1px solid {{color.canon.line}}; padding: 3px 6px; font-weight: bold; }");
    // Keep the roster compact (~6 rows then scroll) so the monitor below
    // gets the bulk of the page.
    m_tciClientTable->setSizePolicy(QSizePolicy::Expanding,
                                    QSizePolicy::Fixed);
    m_tciClientTable->setMaximumHeight(196);
    layout->addWidget(m_tciClientTable, 0);

    // Persist a user-assigned alias when the Name cell is edited (stored in
    // the JSON map under one valid key: the client's IP, or usb:<label> for a
    // USB client, held in UserRole).
    // itemChanged also fires during programmatic repopulation —
    // refreshTciClientTable blocks this signal while it runs, so anything
    // arriving here is a genuine user edit.
    connect(m_tciClientTable, &QTableWidget::itemChanged, this,
            [](QTableWidgetItem* item) {
        if (!item || item->column() != 0)
            return;
        tciAliasSet(item->data(Qt::UserRole).toString(),
                    item->text().trimmed());
    });

    refreshTciClientTable();

    // Live updates while the dialog is open. Both ends are QObjects, so Qt
    // tears the connection down automatically if either is destroyed.
    if (m_tci)
        connect(m_tci, &TciServer::clientsChanged,
                this, &NetworkDiagnosticsDialog::refreshTciClientTable);

    // ── Live traffic monitor ──────────────────────────────────────────────
    auto* monHdr = new QLabel(QStringLiteral("TCI traffic monitor"));
    AetherSDR::ThemeManager::instance().applyStyleSheet(monHdr, "QLabel { color: {{color.canon.muted}}; font-weight: bold; "
        "letter-spacing: 0.06em; }");
    layout->addWidget(monHdr);

    auto* mHelp = new QLabel(QStringLiteral(
        "Live TCI traffic (both directions). Pause, then right-click a row "
        "to suppress all messages of that command — same as the standalone "
        "TCI Monitor."));
    mHelp->setWordWrap(true);
    AetherSDR::ThemeManager::instance().applyStyleSheet(mHelp, "QLabel { color: {{color.canon.muted}}; }");
    layout->addWidget(mHelp);

    // Compact canon buttons; a checked one (Pause) reads as a warning.
    const QString btnStyle = QStringLiteral(
        "QPushButton { padding: 3px 12px; }"
        "QPushButton:checked { color: {{color.accent.warning}}; "
        "border-color: {{color.accent.warning}}; }");

    auto* tools = new QHBoxLayout;
    tools->setSpacing(6);

    m_tciPauseBtn = new QPushButton(QStringLiteral("Pause"));
    m_tciPauseBtn->setCheckable(true);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_tciPauseBtn, btnStyle);
    connect(m_tciPauseBtn, &QPushButton::toggled, this, [this](bool on) {
        m_tciMonitorPaused = on;
        m_tciPauseBtn->setText(on ? QStringLiteral("Paused")
                                  : QStringLiteral("Pause"));
    });
    tools->addWidget(m_tciPauseBtn);

    auto* clearBtn = new QPushButton(QStringLiteral("Clear"));
    AetherSDR::ThemeManager::instance().applyStyleSheet(clearBtn, btnStyle);
    connect(clearBtn, &QPushButton::clicked, this, [this] {
        if (m_tciLogTable) m_tciLogTable->setRowCount(0);
    });
    tools->addWidget(clearBtn);

    auto* saveBtn = new QPushButton(QStringLiteral("Save log…"));
    AetherSDR::ThemeManager::instance().applyStyleSheet(saveBtn, btnStyle);
    connect(saveBtn, &QPushButton::clicked,
            this, &NetworkDiagnosticsDialog::onTciSaveLog);
    tools->addWidget(saveBtn);

    tools->addStretch(1);
    m_tciSuppressLabel = new QLabel;
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_tciSuppressLabel, "QLabel { color: {{color.accent.warning}}; }");
    tools->addWidget(m_tciSuppressLabel);
    auto* clrSupBtn = new QPushButton(QStringLiteral("Clear suppressions"));
    AetherSDR::ThemeManager::instance().applyStyleSheet(clrSupBtn, btnStyle);
    connect(clrSupBtn, &QPushButton::clicked, this, [this] {
        m_tciSuppressed.clear();
        AppSettings::instance().setValue(
            QStringLiteral("TciMonitorSuppressed"), QString());
        AppSettings::instance().save();
        refreshTciSuppressLabel();
    });
    tools->addWidget(clrSupBtn);
    layout->addLayout(tools);

    // Restore persisted suppressions (JSON array under one valid key).
    {
        const QJsonDocument d = QJsonDocument::fromJson(
            AppSettings::instance()
                .value(QStringLiteral("TciMonitorSuppressed"), QString())
                .toString().toUtf8());
        if (d.isArray())
            for (const QJsonValue& v : d.array())
                m_tciSuppressed.insert(v.toString());
    }

    m_tciLogTable = new QTableWidget(0, 3, this);
    m_tciLogTable->setObjectName(QStringLiteral("networkDiagnosticsTciLog"));
    m_tciLogTable->setHorizontalHeaderLabels(
        {QStringLiteral("Time"), QStringLiteral("Dir/Cmd"),
         QStringLiteral("Message")});
    m_tciLogTable->verticalHeader()->setVisible(false);
    m_tciLogTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_tciLogTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_tciLogTable->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_tciLogTable->setShowGrid(false);
    m_tciLogTable->horizontalHeader()->setStretchLastSection(true);
    m_tciLogTable->setColumnWidth(0, 96);
    m_tciLogTable->setColumnWidth(1, 150);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_tciLogTable, "QTableWidget { background: {{color.canon.nested}}; color: {{color.canon.inkSoft}}; "
        "border: 1px solid {{color.canon.line}}; font-family: Consolas, monospace; "
        "font-size: 11px; gridline-color: transparent; }"
        "QTableWidget::item:selected { background: {{color.canon.control}}; }"
        "QHeaderView::section { background: {{color.canon.nested}}; color: {{color.canon.muted}}; "
        "border: 1px solid {{color.canon.line}}; padding: 2px 6px; }");
    m_tciLogTable->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_tciLogTable, &QTableWidget::customContextMenuRequested,
            this, &NetworkDiagnosticsDialog::onTciLogContextMenu);
    layout->addWidget(m_tciLogTable, 1);

    refreshTciSuppressLabel();

    if (m_tci)
        connect(m_tci, &TciServer::tciMessage,
                this, &NetworkDiagnosticsDialog::appendTciMessage);

    return page;
}

void NetworkDiagnosticsDialog::refreshTciClientTable()
{
    if (!m_tci || !m_tciClientTable)
        return;

    const QVector<TciClientInfo> list = m_tci->connectedClients();

    // Repopulating fires itemChanged for every setItem — suppress it so the
    // alias-persist handler only ever sees real user edits.
    const QHash<QString, QString> aliases = tciAliasMap();

    QSignalBlocker block(m_tciClientTable);
    m_tciClientTable->setRowCount(list.size());

    auto readOnly = [](const QString& text, bool centre = false) {
        auto* it = new QTableWidgetItem(text);
        it->setFlags(it->flags() & ~Qt::ItemIsEditable);
        if (centre)
            it->setTextAlignment(Qt::AlignCenter);
        return it;
    };

    for (int r = 0; r < list.size(); ++r) {
        const TciClientInfo& c = list[r];

        // A USB client has no address to key its label by; its device does.
        const QString aliasKey = c.localLabel.isEmpty()
            ? c.peerAddress : QStringLiteral("usb:") + c.localLabel;
        auto* nameItem = new QTableWidgetItem(aliases.value(aliasKey));
        nameItem->setData(Qt::UserRole, aliasKey);
        nameItem->setFlags(nameItem->flags() | Qt::ItemIsEditable);
        nameItem->setToolTip(c.localLabel.isEmpty()
            ? QStringLiteral("Your own label for this client (saved locally, keyed by IP)")
            : QStringLiteral("Your own label for this client (saved locally, keyed by "
                             "its USB device)"));
        m_tciClientTable->setItem(r, 0, nameItem);

        // Endpoint, plus the owning local process when the OS could name it
        // (#5087): "127.0.0.1:51234 (wsjtx)", exe path + version in the tip.
        // An in-process client (a CTR2 USB link) has a label, not an address.
        QString endpoint = c.localLabel.isEmpty()
            ? c.peerAddress + QStringLiteral(":") + QString::number(c.peerPort)
            : tr("USB: %1").arg(c.localLabel);
        if (!c.processName.isEmpty())
            endpoint += QStringLiteral(" (%1)").arg(c.processName);
        auto* endpointItem = readOnly(endpoint);
        if (!c.processExe.isEmpty()) {
            endpointItem->setToolTip(c.processVersion.isEmpty()
                ? c.processExe
                : QStringLiteral("%1 — version %2").arg(c.processExe, c.processVersion));
        }
        m_tciClientTable->setItem(r, 1, endpointItem);
        m_tciClientTable->setItem(r, 2, readOnly(tciRoleHint(c)));
        const QString audio = c.audio
            ? (c.audioReceiver < 0
                   ? QStringLiteral("Yes (all RX)")
                   : QStringLiteral("Yes (RX %1)").arg(c.audioReceiver))
            : QStringLiteral("—");
        m_tciClientTable->setItem(r, 3, readOnly(audio, true));
        m_tciClientTable->setItem(r, 4, readOnly(c.iq        ? QStringLiteral("Yes") : QStringLiteral("—"), true));
        m_tciClientTable->setItem(r, 5, readOnly(c.rxSensors ? QStringLiteral("Yes") : QStringLiteral("—"), true));
        m_tciClientTable->setItem(r, 6, readOnly(c.txSensors ? QStringLiteral("Yes") : QStringLiteral("—"), true));
        m_tciClientTable->setItem(r, 7, readOnly(c.hwSensors ? QStringLiteral("Yes") : QStringLiteral("—"), true));
    }

    const int n = list.size();
    m_tciClientSummary->setText(
        n == 0 ? QStringLiteral("No TCI clients connected")
               : QStringLiteral("%1 client%2 connected")
                     .arg(n).arg(n == 1 ? QString() : QStringLiteral("s")));
}

// Colour a raw TCI line by its command family — same palette as the
// standalone TCI Monitor so the embedded view reads identically.
static QString tciLineColor(const QString& line)
{
    const int colon = line.indexOf(QLatin1Char(':'));
    const QString cmd =
        (colon < 0 ? line : line.left(colon)).trimmed().toLower();
    if (cmd == "vfo")                              return QStringLiteral("#00d8ef");
    if (cmd == "mode" || cmd == "modulation")      return QStringLiteral("#00d8ef");
    if (cmd == "spot")                             return QStringLiteral("#4cff7c");
    if (cmd == "spot_delete" || cmd == "spot_clear") return QStringLiteral("#ffaa00");
    if (cmd == "start" || cmd == "ready" || cmd == "protocol")
                                                   return QStringLiteral("#6b8099");
    if (cmd.contains("error"))                     return QStringLiteral("#ff5050");
    return QStringLiteral("#dde6f0");
}

static QString tciCmdOf(const QString& line)
{
    const int colon = line.indexOf(QLatin1Char(':'));
    return (colon < 0 ? line : line.left(colon)).trimmed().toLower();
}

void NetworkDiagnosticsDialog::appendTciMessage(const QString& direction,
                                                const QString& text)
{
    if (!m_tciLogTable || m_tciMonitorPaused)
        return;

    const QString stamp =
        QTime::currentTime().toString(QStringLiteral("HH:mm:ss.zzz"));
    const bool rx = (direction == QLatin1String("rx"));
    const QString dirTag = rx ? QStringLiteral("▶ ")   // ▶
                              : QStringLiteral("◀ ");   // ◀

    // One row per semicolon-delimited command so colour + suppression work
    // per command, exactly like the standalone monitor.
    const QStringList cmds = text.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    for (const QString& raw : cmds) {
        const QString cmd = raw.trimmed();
        if (cmd.isEmpty())
            continue;
        const QString prefix = tciCmdOf(cmd);
        if (m_tciSuppressed.contains(prefix))
            continue;

        constexpr int kMaxRows = 20000;   // rolling window, bound memory
        if (m_tciLogTable->rowCount() >= kMaxRows)
            m_tciLogTable->removeRow(0);

        const int row = m_tciLogTable->rowCount();
        m_tciLogTable->insertRow(row);
        const QColor colour(tciLineColor(cmd));

        auto* tItem = new QTableWidgetItem(stamp);
        tItem->setForeground(QColor(QStringLiteral("#6b8099")));
        auto* cItem = new QTableWidgetItem(dirTag + prefix);
        cItem->setForeground(rx ? QColor(QStringLiteral("#9cff00"))
                                : QColor(QStringLiteral("#7c9cff")));
        auto* mItem = new QTableWidgetItem(cmd);
        mItem->setForeground(colour);
        m_tciLogTable->setItem(row, 0, tItem);
        m_tciLogTable->setItem(row, 1, cItem);
        m_tciLogTable->setItem(row, 2, mItem);
    }
    m_tciLogTable->scrollToBottom();
}

void NetworkDiagnosticsDialog::onTciLogContextMenu(const QPoint& pos)
{
    if (!m_tciLogTable)
        return;
    const QModelIndex idx = m_tciLogTable->indexAt(pos);
    const auto selected = m_tciLogTable->selectionModel()->selectedRows();
    QList<QPersistentModelIndex> selectedRows;
    selectedRows.reserve(selected.size());
    for (const QModelIndex& row : selected) {
        selectedRows.append(QPersistentModelIndex(row));
    }

    QString cmdHere;
    if (idx.isValid()) {
        if (auto* it = m_tciLogTable->item(idx.row(), 2))
            cmdHere = tciCmdOf(it->text());
    }

    const QPointer<NetworkDiagnosticsDialog> self(this);
    const QPointer<QTableWidget> table(m_tciLogTable);
    ScopedChildWidget<QMenu> menuOwner(this);
    QMenu& menu = *menuOwner.get();
    QAction* removeAct = nullptr;
    if (!selectedRows.isEmpty()) {
        removeAct = menu.addAction(selectedRows.size() == 1
            ? QStringLiteral("Remove this row")
            : QStringLiteral("Remove %1 selected rows").arg(selectedRows.size()));
    }
    QAction* suppressAct = nullptr;
    if (!cmdHere.isEmpty())
        suppressAct = menu.addAction(
            QStringLiteral("Suppress all '%1' messages").arg(cmdHere));
    if (!menu.actions().isEmpty())
        menu.addSeparator();
    QAction* clearAct = menu.addAction(QStringLiteral("Clear log"));

    QAction* chosen = menu.exec(m_tciLogTable->viewport()->mapToGlobal(pos));
    if (!self || !menuOwner || !table
        || self->m_tciLogTable != table.data() || !chosen) {
        return;
    }
    if (chosen == clearAct) {
        table->setRowCount(0);
    } else if (removeAct && chosen == removeAct) {
        QList<int> rows;
        for (const QPersistentModelIndex& row : selectedRows) {
            if (row.isValid() && row.model() == table->model()) {
                rows << row.row();
            }
        }
        std::sort(rows.begin(), rows.end(), std::greater<int>());
        for (int r : rows) {
            if (r >= 0 && r < table->rowCount()) {
                table->removeRow(r);
            }
        }
    } else if (suppressAct && chosen == suppressAct) {
        self->tciSuppress(cmdHere);
    }
}

void NetworkDiagnosticsDialog::tciSuppress(const QString& cmd)
{
    if (cmd.isEmpty() || !m_tciLogTable)
        return;
    m_tciSuppressed.insert(cmd);
    // Drop existing rows of this command for instant relief.
    for (int r = m_tciLogTable->rowCount() - 1; r >= 0; --r) {
        auto* it = m_tciLogTable->item(r, 2);
        if (it && tciCmdOf(it->text()) == cmd)
            m_tciLogTable->removeRow(r);
    }
    // Serialise sorted so the on-disk JSON is stable across saves
    // (QSet iteration order is not deterministic).
    QStringList sorted(m_tciSuppressed.begin(), m_tciSuppressed.end());
    sorted.sort();
    QJsonArray arr;
    for (const QString& s : sorted) arr.append(s);
    AppSettings::instance().setValue(QStringLiteral("TciMonitorSuppressed"),
        QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact)));
    AppSettings::instance().save();
    refreshTciSuppressLabel();
}

void NetworkDiagnosticsDialog::refreshTciSuppressLabel()
{
    if (!m_tciSuppressLabel)
        return;
    if (m_tciSuppressed.isEmpty()) {
        m_tciSuppressLabel->clear();
        return;
    }
    QStringList s(m_tciSuppressed.begin(), m_tciSuppressed.end());
    s.sort();
    m_tciSuppressLabel->setText(
        QStringLiteral("Suppressed: %1").arg(s.join(QStringLiteral(", "))));
}

void NetworkDiagnosticsDialog::onTciSaveLog()
{
    if (!m_tciLogTable)
        return;
    const QPointer<NetworkDiagnosticsDialog> self(this);
    const QPointer<QTableWidget> table(m_tciLogTable);
    const QString stamp =
        QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString suggested =
        QStringLiteral("%1/tci-monitor-%2.log").arg(dir, stamp);
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("Save TCI log"), suggested,
        QStringLiteral("Log files (*.log);;All files (*)"));
    if (!self || !table || self->m_tciLogTable != table.data() || path.isEmpty()) {
        return;
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
        qWarning() << "TCI monitor: cannot write" << path;
        return;
    }
    QTextStream ts(&f);
    for (int r = 0; r < table->rowCount(); ++r) {
        const auto* t = table->item(r, 0);
        const auto* c = table->item(r, 1);
        const auto* m = table->item(r, 2);
        ts << (t ? t->text() : QString()) << '\t'
           << (c ? c->text() : QString()) << '\t'
           << (m ? m->text() : QString()) << '\n';
    }
}

#else  // !HAVE_WEBSOCKETS — keep symbols defined for the linker

QWidget* NetworkDiagnosticsDialog::buildTciTab() { return new QWidget(this); }
void     NetworkDiagnosticsDialog::refreshTciClientTable() {}
void     NetworkDiagnosticsDialog::appendTciMessage(const QString&,
                                                    const QString&) {}
void     NetworkDiagnosticsDialog::onTciSaveLog() {}
void     NetworkDiagnosticsDialog::onTciLogContextMenu(const QPoint&) {}
void     NetworkDiagnosticsDialog::tciSuppress(const QString&) {}
void     NetworkDiagnosticsDialog::refreshTciSuppressLabel() {}

#endif

QWidget* NetworkDiagnosticsDialog::buildLogsTab()
{
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto* filterGroup = makeDiagnosticsPanel("Filter Categories", page);
    auto* filterGrid = new QGridLayout;
    filterGrid->setContentsMargins(0, 0, 0, 0);
    filterGrid->setHorizontalSpacing(12);
    filterGrid->setVerticalSpacing(4);
    addDiagnosticsPanelContent(filterGroup, filterGrid);

    auto* allCategories = new QCheckBox("General", filterGroup);
    allCategories->setProperty("logCategory", QStringLiteral("default"));
    allCategories->setChecked(true);
    allCategories->setToolTip("Uncategorized Qt log output");
    filterGrid->addWidget(allCategories, 0, 0);
    m_logCategoryCheckboxes.push_back(allCategories);
    m_visibleLogCategories.insert(QStringLiteral("default"));
    connect(allCategories, &QCheckBox::toggled, this, [this](bool on) {
        if (on) {
            m_visibleLogCategories.insert(QStringLiteral("default"));
        } else {
            m_visibleLogCategories.remove(QStringLiteral("default"));
        }
        rebuildLogView();
    });

    const QList<LogManager::Category> categories = LogManager::instance().categories();
    constexpr int kColumns = 4;
    int index = 1;
    for (const LogManager::Category& category : categories) {
        auto* checkbox = new QCheckBox(category.label, filterGroup);
        checkbox->setProperty("logCategory", category.id);
        checkbox->setChecked(true);
        checkbox->setToolTip(QString("%1\nCategory: %2").arg(category.description, category.id));
        m_logCategoryCheckboxes.push_back(checkbox);
        m_visibleLogCategories.insert(category.id);
        filterGrid->addWidget(checkbox, index / kColumns, index % kColumns);
        connect(checkbox, &QCheckBox::toggled, this, [this, id = category.id](bool on) {
            if (on) {
                m_visibleLogCategories.insert(id);
            } else {
                m_visibleLogCategories.remove(id);
            }
            rebuildLogView();
        });
        ++index;
    }
    layout->addWidget(filterGroup);

    auto* filterButtonRow = new QHBoxLayout;
    auto* selectAllBtn = new QPushButton("Select All", page);
    auto* deselectAllBtn = new QPushButton("Deselect All", page);
    selectAllBtn->setMinimumHeight(32);
    deselectAllBtn->setMinimumHeight(32);
    connect(selectAllBtn, &QPushButton::clicked, this, [this]() {
        setAllLogCategoriesVisible(true);
    });
    connect(deselectAllBtn, &QPushButton::clicked, this, [this]() {
        setAllLogCategoriesVisible(false);
    });
    filterButtonRow->addWidget(selectAllBtn);
    filterButtonRow->addWidget(deselectAllBtn);
    filterButtonRow->addStretch();
    layout->addLayout(filterButtonRow);

    auto* infoRow = new QHBoxLayout;
    m_logPathLabel = new QLabel(page);
    m_logPathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_logPathLabel, "QLabel { color: {{color.canon.muted}}; font-size: 11px; }");
    infoRow->addWidget(m_logPathLabel, 1);

    m_logLiveToggle = new QPushButton("Live", page);
    m_logLiveToggle->setCheckable(true);
    m_logLiveToggle->setChecked(true);
    m_logLiveToggle->setFixedWidth(92);
    m_logLiveToggle->setToolTip("Live follows the newest log output. Turn it off to inspect older lines.");
    connect(m_logLiveToggle, &QPushButton::toggled, this, [this](bool live) {
        setLogFollowLive(live);
    });
    infoRow->addWidget(m_logLiveToggle);
    layout->addLayout(infoRow);

    m_logViewer = new QPlainTextEdit(page);
    m_logViewer->setReadOnly(true);
    m_logViewer->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_logViewer->setMaximumBlockCount(2500);
    new LogSyntaxHighlighter(m_logViewer->document(), m_logViewer);
    layout->addWidget(m_logViewer, 1);

    connect(m_logViewer->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        if (m_handlingLogScroll || !m_logViewer) {
            return;
        }
        if (value < m_logViewer->verticalScrollBar()->maximum()) {
            setLogFollowLive(false);
        }
    });

    return page;
}

void NetworkDiagnosticsDialog::initializeLogTail()
{
    const QString logPath = LogManager::instance().logFilePath();
    if (m_logPathLabel) {
        m_logPathLabel->setText(QString("Log: %1").arg(
            QDir::toNativeSeparators(ExternalFilePath::resolve(logPath))));
    }

    m_logFile.close();
    m_logFile.setFileName(logPath);
    m_logOffset = 0;
    m_logPartialLine.clear();
    m_logLines.clear();

    if (!reopenLogFile(false)) {
        rebuildLogView();
        return;
    }

    static constexpr qint64 kInitialTailBytes = 128 * 1024;
    const qint64 size = m_logFile.size();
    if (size > kInitialTailBytes) {
        m_logFile.seek(size - kInitialTailBytes);
        m_logFile.readLine();
    }
    m_logOffset = m_logFile.pos();
    appendNewLogData();
}

bool NetworkDiagnosticsDialog::reopenLogFile(bool keepExistingLines)
{
    const QString logPath = LogManager::instance().logFilePath();
    if (m_logPathLabel) {
        m_logPathLabel->setText(QString("Log: %1").arg(
            QDir::toNativeSeparators(ExternalFilePath::resolve(logPath))));
    }

    m_logFile.close();
    m_logFile.setFileName(logPath);
    m_logOffset = 0;
    m_logPartialLine.clear();
    if (!keepExistingLines) {
        m_logLines.clear();
        if (m_logViewer) {
            m_logViewer->clear();
        }
    }

    if (!m_logFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (m_lastReopenFailurePath != logPath) {
            addLogLine(QString("[--:--:--.---] WRN default: Unable to open log file: %1").arg(logPath));
            m_lastReopenFailurePath = logPath;
        }
        return false;
    }

    m_lastReopenFailurePath.clear();
    return true;
}

void NetworkDiagnosticsDialog::appendNewLogData()
{
    if (!m_logViewer) {
        return;
    }

    const QString currentLogPath = LogManager::instance().logFilePath();
    if (!m_logFile.isOpen() || m_logFile.fileName() != currentLogPath) {
        if (!reopenLogFile(true)) {
            rebuildLogView();
            return;
        }
    }

    const QFileInfo pathInfo(currentLogPath);
    if (!pathInfo.exists()) {
        if (!reopenLogFile(true)) {
            rebuildLogView();
            return;
        }
    }

    const qint64 size = pathInfo.exists() ? pathInfo.size() : m_logFile.size();
    if (size < m_logOffset) {
        if (!reopenLogFile(false)) {
            rebuildLogView();
            return;
        }
        m_logFile.seek(0);
        m_logOffset = 0;
        m_logPartialLine.clear();
        addLogLine(QString("[--:--:--.---] INF default: Log file was reset; following from the beginning"));
    } else if (m_logFile.pos() != m_logOffset) {
        m_logFile.seek(m_logOffset);
    }

    const QByteArray bytes = m_logFile.readAll();
    if (bytes.isEmpty()) {
        return;
    }
    m_logOffset = m_logFile.pos();
    appendLogText(QString::fromUtf8(bytes));
}

void NetworkDiagnosticsDialog::appendLogText(const QString& text)
{
    QString pending = QString::fromUtf8(m_logPartialLine) + text;
    m_logPartialLine.clear();

    int start = 0;
    while (start < pending.size()) {
        const int newline = pending.indexOf('\n', start);
        if (newline < 0) {
            m_logPartialLine = pending.mid(start).toUtf8();
            break;
        }
        addLogLine(pending.mid(start, newline - start).trimmed());
        start = newline + 1;
    }
}

void NetworkDiagnosticsDialog::addLogLine(const QString& line)
{
    if (line.isEmpty()) {
        return;
    }

    const LogLine logLine{line, logCategoryFromLine(line)};
    m_logLines.push_back(logLine);
    static constexpr qsizetype kMaxStoredLines = 5000;
    while (m_logLines.size() > kMaxStoredLines) {
        m_logLines.removeFirst();
    }

    if (!m_logFollowLive || !logLineVisible(logLine) || !m_logViewer) {
        return;
    }

    m_logViewer->appendPlainText(logLine.text);
    m_handlingLogScroll = true;
    m_logViewer->verticalScrollBar()->setValue(m_logViewer->verticalScrollBar()->maximum());
    m_handlingLogScroll = false;
}

void NetworkDiagnosticsDialog::rebuildLogView()
{
    if (!m_logViewer) {
        return;
    }

    const bool wasFollowing = m_logFollowLive;
    m_handlingLogScroll = true;
    m_logViewer->clear();
    QStringList visibleLines;
    visibleLines.reserve(m_logLines.size());
    for (const LogLine& line : m_logLines) {
        if (logLineVisible(line)) {
            visibleLines.push_back(line.text);
        }
    }
    m_logViewer->setPlainText(visibleLines.join('\n'));
    if (wasFollowing) {
        m_logViewer->verticalScrollBar()->setValue(m_logViewer->verticalScrollBar()->maximum());
    }
    m_handlingLogScroll = false;
}

bool NetworkDiagnosticsDialog::logLineVisible(const LogLine& line) const
{
    return m_visibleLogCategories.contains(line.category);
}

QString NetworkDiagnosticsDialog::logCategoryFromLine(const QString& line) const
{
    static const QRegularExpression categoryRe(QStringLiteral("^\\[[^\\]]+\\]\\s+\\S+\\s+([^:]+):"));
    const QRegularExpressionMatch match = categoryRe.match(line);
    if (!match.hasMatch()) {
        return QStringLiteral("default");
    }

    QString category = match.captured(1).trimmed();
    if (category.isEmpty()) {
        return QStringLiteral("default");
    }
    return category;
}

void NetworkDiagnosticsDialog::setLogFollowLive(bool on)
{
    m_logFollowLive = on;
    if (m_logLiveToggle) {
        const QSignalBlocker blocker(m_logLiveToggle);
        m_logLiveToggle->setChecked(on);
        m_logLiveToggle->setText(on ? "Live" : "Paused");
        m_logLiveToggle->setToolTip(on
            ? "Live follows the newest log output. Turn it off to inspect older lines."
            : "Paused. Turn Live back on to jump to the newest log output.");
    }
    if (on && m_logViewer) {
        rebuildLogView();
        m_handlingLogScroll = true;
        m_logViewer->verticalScrollBar()->setValue(m_logViewer->verticalScrollBar()->maximum());
        m_handlingLogScroll = false;
    }
}

void NetworkDiagnosticsDialog::setAllLogCategoriesVisible(bool visible)
{
    m_visibleLogCategories.clear();
    for (QCheckBox* checkbox : m_logCategoryCheckboxes) {
        if (!checkbox) {
            continue;
        }
        const QString category = checkbox->property("logCategory").toString();
        if (visible && !category.isEmpty()) {
            m_visibleLogCategories.insert(category);
        }
        const QSignalBlocker blocker(checkbox);
        checkbox->setChecked(visible);
    }
    rebuildLogView();
}

static QString formatDrop(const ReceiveStreamStats::Counters& cs,
                          ReceiveStreamStats::Category category)
{
    return QString("%1 / %2 (%3%)").arg(cs.errors).arg(cs.expectedPackets(category))
        .arg(cs.lossPercent(category), 0, 'f', 2);
}

static double kbpsFromBytes(qint64 bytesDelta, double elapsedSeconds)
{
    if (bytesDelta <= 0 || elapsedSeconds <= 0.0) {
        return 0.0;
    }
    return (bytesDelta * 8.0) / (1000.0 * elapsedSeconds);
}

static QString formatAudioBuffer(qsizetype bytes, double ms)
{
    return QString("%1 bytes (%2 ms)").arg(bytes).arg(ms, 0, 'f', 1);
}

// The peak row pairs two INDEPENDENT maxima: peak bytes and peak duration are
// tracked separately on purpose, so that a later rate change cannot reinterpret
// historical bytes through the current rate. They therefore need not come from
// the same instant, and rendering them as "N bytes (M ms)" would assert that M
// is N's duration. Show them as two separate maxima instead.
static QString formatAudioBufferPeaks(qsizetype bytes, double ms)
{
    return QString("%1 bytes peak / %2 ms peak").arg(bytes).arg(ms, 0, 'f', 1);
}

static QString formatMsValue(int value)
{
    return value < 1 ? "< 1 ms" : QString("%1 ms").arg(value);
}

static QString formatPacketClassCode(quint16 pcc)
{
    return QStringLiteral("0x%1")
        .arg(QString::number(pcc, 16).toUpper().rightJustified(4, QLatin1Char('0')));
}

static QString formatAudioCodec(quint16 pcc)
{
    switch (pcc) {
    case 0x03E3u:
        return "Stereo PCM";
    case 0x0123u:
        return "Reduced PCM";
    case 0x8005u:
        return "Opus";
    default:
        return "Unknown audio";
    }
}

static QString formatStreamId(quint32 streamId)
{
    return QStringLiteral("0x%1")
        .arg(QString::number(streamId, 16).toUpper().rightJustified(8, QLatin1Char('0')));
}

static QString formatFeedRate(double hz, int streamCount = 1)
{
    if (hz <= 0.0) {
        return "Waiting for audio";
    }
    QString suffix;
    if (streamCount > 1) {
        suffix = " avg / stream";
    }
    if (hz >= 1000.0) {
        return QString("%1 kHz%2").arg(hz / 1000.0, 0, 'f', 1).arg(suffix);
    }
    return QString("%1 Hz%2").arg(hz, 0, 'f', 1).arg(suffix);
}

static QString formatFeedDeficit(double deficitMs)
{
    if (std::abs(deficitMs) < 1.0) {
        return "On time";
    }
    if (deficitMs < 0.0) {
        return QString("%1 ms ahead").arg(std::abs(deficitMs), 0, 'f', 1);
    }
    return QString("%1 ms behind").arg(deficitMs, 0, 'f', 1);
}

static QString formatLateArrivals(qint64 latePackets, double latePacketsPerSecond)
{
    if (latePackets <= 0 && latePacketsPerSecond <= 0.0) {
        return "None";
    }
    return QString("%1 late (%2/s)")
        .arg(latePackets)
        .arg(latePacketsPerSecond, 0, 'f', 1);
}

static QStringList audibleSliceLabels(const RadioModel* model)
{
    QStringList labels;
    if (!model) {
        return labels;
    }

    const QList<SliceModel*> slices = model->slices();
    for (const SliceModel* slice : slices) {
        if (!slice || slice->audioMute() || slice->audioGain() <= 0.5f) {
            continue;
        }
        labels.push_back(slice->letter());
    }
    labels.removeDuplicates();
    std::sort(labels.begin(), labels.end(), [](const QString& a, const QString& b) {
        return QString::localeAwareCompare(a, b) < 0;
    });
    return labels;
}

static QString formatSliceMix(const QStringList& sliceLabels)
{
    if (sliceLabels.isEmpty()) {
        return "no unmuted slices";
    }
    return QString("slice%1 %2")
        .arg(sliceLabels.size() == 1 ? "" : "s")
        .arg(sliceLabels.join(", "));
}

static QString formatAudioStream(const NetworkDiagnosticsSample& sample,
                                 const QStringList& sliceLabels)
{
    if (sample.audioStreamCount <= 0) {
        return "Waiting for RX audio";
    }

    const QString streamText = QString("%1 speaker stream%2")
        .arg(sample.audioStreamCount)
        .arg(sample.audioStreamCount == 1 ? "" : "s");
    return QString("%1 carrying %2, %3")
        .arg(streamText,
             formatSliceMix(sliceLabels),
             formatAudioCodec(sample.audioPacketClassCode));
}

static QString formatAudioSupportDetails(int streamCount, const QStringList& sliceLabels)
{
    if (streamCount <= 0) {
        return "No RX audio packets seen yet.";
    }
    return QString("The radio sends PC speaker audio as a mixed remote_audio_rx stream. "
                   "Slice audio is mixed before the packet stream, so per-slice packet timing is not available here. "
                   "The Audio Health page shows the transport stream rows; current mix: %1.")
        .arg(formatSliceMix(sliceLabels));
}

static QString formatAudioStreamSource(const QStringList& sliceLabels)
{
    if (sliceLabels.isEmpty()) {
        return "Speaker mix (no unmuted slices)";
    }
    return QString("Speaker mix: %1").arg(formatSliceMix(sliceLabels));
}

static QString formatAudioStreamFormat(quint16 pcc)
{
    return QString("%1 (%2)")
        .arg(formatAudioCodec(pcc),
             formatPacketClassCode(pcc));
}

enum class AudioHealthState {
    Waiting,
    NoRecentAudio,
    Measuring,
    SlowDelivery,
    RepeatedLatePackets,
    PacketGaps,
    BufferLow,
    Healthy,
};

struct AudioHealthStatus {
    AudioHealthState state{AudioHealthState::Waiting};
    QString text;
};

static AudioHealthStatus formatAudioHealth(const NetworkDiagnosticsSample& sample)
{
    if (sample.audioStreamCount <= 0) {
        return {AudioHealthState::Waiting, "Waiting for RX audio"};
    }
    if (sample.audioLastPacketAgeMs > 1000) {
        return {AudioHealthState::NoRecentAudio, "No recent RX audio"};
    }
    if (sample.audioFeedRateHz <= 0.0) {
        return {AudioHealthState::Measuring, "Measuring RX audio"};
    }

    const bool underfed = sample.audioFeedDeficitMs >= 20.0
        || sample.audioFeedRateHz < AudioEngine::DEFAULT_SAMPLE_RATE * 0.95;
    if (underfed) {
        return {AudioHealthState::SlowDelivery, "Audio stream is arriving too slowly"};
    }
    const bool recurringLatePackets = sample.audioLatePacketsPerSecond >= 2.0
        || (sample.audioLatePacketsPerSecond >= 1.0 && sample.audioFeedDeficitMs >= 10.0);
    if (recurringLatePackets) {
        return {AudioHealthState::RepeatedLatePackets, "Audio packets are repeatedly late"};
    }
    if (sample.audioPacketGaps > 0) {
        return {AudioHealthState::PacketGaps, "Audio packet gaps detected"};
    }
    if (sample.underrunsPerSecond > 0.0) {
        return {AudioHealthState::BufferLow, "Playback buffer ran low recently"};
    }
    return {AudioHealthState::Healthy, "Healthy"};
}

static QString audioHealthStyle(AudioHealthState state)
{
    switch (state) {
    case AudioHealthState::Healthy:
        return "QLabel { color: {{color.accent.success}}; font-weight: 700; }";
    case AudioHealthState::SlowDelivery:
    case AudioHealthState::PacketGaps:
        return "QLabel { color: {{color.accent.danger}}; font-weight: 700; }";
    case AudioHealthState::Waiting:
    case AudioHealthState::NoRecentAudio:
    case AudioHealthState::Measuring:
        return "QLabel { color: {{color.canon.muted}}; font-weight: 700; }";
    case AudioHealthState::RepeatedLatePackets:
    case AudioHealthState::BufferLow:
        return "QLabel { color: {{color.accent.warning}}; font-weight: 700; }";
    }
    return "QLabel { color: {{color.canon.muted}}; font-weight: 700; }";
}

NetworkDiagnosticsHistory::NetworkDiagnosticsHistory(RadioModel* model, AudioEngine* audio, QObject* parent)
    : QObject(parent)
    , m_model(model)
    , m_audio(audio)
{
    m_lastRxBytes = m_model->rxBytes();
    m_lastTxBytes = m_model->txBytes();
    m_lastSampleMs = QDateTime::currentMSecsSinceEpoch();
    m_lastAudioUnderrunCount = m_audio ? m_audio->rxBufferUnderrunCount() : 0;
    for (int i = 0; i < ReceiveStreamStats::Count; ++i) {
        m_lastCatBytes[i] = m_model->categoryStats(static_cast<ReceiveStreamStats::Category>(i)).bytes;
    }

    connect(&m_sampleTimer, &QTimer::timeout, this, [this] {
        sampleNow();
    });
    m_sampleTimer.start(1000);

    // The in-radio shim's view of the link, polled only while the radio is
    // reached over the tailnet; a LAN or SmartLink session leaves it idle.
    auto followRadio = [this](bool connected) {
        m_tunnel.setRadioAddress(connected && !m_model->isWan() ? m_model->radioAddress()
                                                                : QHostAddress());
        m_tunnelClientPackets = -1;
        m_tunnelSessionPort = 0;
        m_tunnelSendFailures = -1;
    };
    connect(m_model, &RadioModel::connectionStateChanged, this, followRadio);
    followRadio(m_model->isConnected());

    connect(m_model, &RadioModel::adaptiveThrottleChanged,
            this, [this](bool active, int fpsCap) {
        m_currentFpsCap = active ? fpsCap : 0;
        ThrottleEvent ev;
        ev.timestampMs = QDateTime::currentMSecsSinceEpoch();
        ev.active      = active;
        ev.fpsCap      = fpsCap;
        m_throttleEvents.push_back(ev);
        if (active) ++m_throttleSessionCount;
    });

    // Seed adaptive-throttle state from the model in case the dialog opens
    // while throttle is already engaged; without this seed the badge,
    // step graph, and Details subsection would stay empty until the next
    // adaptiveThrottleChanged transition — which may not arrive for a while
    // on a stably-degraded link.
    m_currentFpsCap = m_model->currentAdaptiveFpsCap();
    if (m_currentFpsCap > 0) {
        ThrottleEvent ev;
        ev.timestampMs = QDateTime::currentMSecsSinceEpoch();
        ev.active      = true;
        ev.fpsCap      = m_currentFpsCap;
        m_throttleEvents.push_back(ev);
        ++m_throttleSessionCount;
    }

    sampleNow();
}

NetworkDiagnosticsSample NetworkDiagnosticsHistory::latestSample() const
{
    return m_samples.isEmpty() ? NetworkDiagnosticsSample{} : m_samples.last();
}

void NetworkDiagnosticsHistory::sampleNow()
{
    NetworkDiagnosticsSample sample;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const double elapsedSeconds = std::max(0.001, (nowMs - m_lastSampleMs) / 1000.0);
    sample.timestampMs = nowMs;
    // -1 means "this transport has no round trip to time", so the trace can be
    // omitted rather than drawn as a flat 0 ms line. See the latency series.
    sample.rttMs = m_model->hasLinkRtt() ? m_model->lastPingRtt() : -1;

    static constexpr ReceiveStreamStats::Category cats[] = {
        ReceiveStreamStats::Audio, ReceiveStreamStats::Spectrum,
        ReceiveStreamStats::Waterfall, ReceiveStreamStats::Meter
    };

    for (ReceiveStreamStats::Category cat : cats) {
        ReceiveStreamStats::Counters cs = m_model->categoryStats(cat);
        const qint64 delta = std::max<qint64>(0, cs.bytes - m_lastCatBytes[cat]);
        m_lastCatBytes[cat] = cs.bytes;
        const double rateKbps = kbpsFromBytes(delta, elapsedSeconds);
        if (cat == ReceiveStreamStats::Audio) {
            sample.audioKbps = rateKbps;
            sample.audioLossPct = cs.lossPercent(cat);
        } else if (cat == ReceiveStreamStats::Spectrum) {
            sample.fftKbps = rateKbps;
            sample.fftLossPct = cs.lossPercent(cat);
        } else if (cat == ReceiveStreamStats::Waterfall) {
            sample.waterfallKbps = rateKbps;
            sample.waterfallLossPct = cs.lossPercent(cat);
        } else if (cat == ReceiveStreamStats::Meter) {
            sample.meterKbps = rateKbps;
            sample.meterLossPct = cs.lossPercent(cat);
        }
    }

    {
        ReceiveStreamStats::Counters cs = m_model->categoryStats(ReceiveStreamStats::Dax);
        const qint64 delta = std::max<qint64>(0, cs.bytes - m_lastCatBytes[ReceiveStreamStats::Dax]);
        m_lastCatBytes[ReceiveStreamStats::Dax] = cs.bytes;
        sample.daxKbps = kbpsFromBytes(delta, elapsedSeconds);
        sample.daxLossPct = cs.lossPercent(ReceiveStreamStats::Dax);
    }

    const qint64 curRx = m_model->rxBytes();
    sample.rxKbps = kbpsFromBytes(std::max<qint64>(0, curRx - m_lastRxBytes), elapsedSeconds);
    m_lastRxBytes = curRx;
    const qint64 curTx = m_model->txBytes();
    sample.txKbps = kbpsFromBytes(std::max<qint64>(0, curTx - m_lastTxBytes), elapsedSeconds);
    m_lastTxBytes = curTx;

    sample.packetLossPct = m_model->packetLossPercent();

    if (m_audio) {
        const quint64 underruns = m_audio->rxBufferUnderrunCount();
        quint64 underrunDelta = 0;
        if (underruns >= m_lastAudioUnderrunCount) {
            underrunDelta = underruns - m_lastAudioUnderrunCount;
        }
        m_lastAudioUnderrunCount = underruns;
        sample.audioGapMs = m_model->audioPacketGapMs();
        sample.audioJitterMs = m_model->audioPacketJitterMs();
        sample.audioBufferMs = m_audio->rxBufferMs();
        sample.underrunsPerSecond = static_cast<double>(underrunDelta) / elapsedSeconds;
    }

    const QVector<AudioStreamDiagnostics> audioStreams =
        m_model->audioStreamDiagnostics();
    sample.audioStreamCount = audioStreams.size();
    qint64 totalLatePackets = 0;
    for (const AudioStreamDiagnostics& stream : audioStreams) {
        totalLatePackets += stream.latePackets;
    }
    if (totalLatePackets >= m_lastAudioLatePackets) {
        sample.audioLatePacketsPerSecond =
            (totalLatePackets - m_lastAudioLatePackets) / elapsedSeconds;
    }
    m_lastAudioLatePackets = totalLatePackets;

    if (!audioStreams.isEmpty()) {
        double feedRateSum = 0.0;
        int feedRateCount = 0;
        qint64 primaryPackets = -1;
        sample.audioLastPacketAgeMs = std::numeric_limits<qint64>::max();
        for (const AudioStreamDiagnostics& stream : audioStreams) {
            if (stream.feedRateHz > 0.0) {
                feedRateSum += stream.feedRateHz;
                ++feedRateCount;
            }
            sample.audioFeedDeficitMs = std::max(sample.audioFeedDeficitMs,
                                                 std::max(0.0, stream.deficitMs));
            sample.audioLatePackets += stream.latePackets;
            sample.audioPacketGaps += stream.sequenceErrors;
            sample.audioLastPacketAgeMs = std::min(sample.audioLastPacketAgeMs,
                                                   stream.lastPacketAgeMs);
            if (stream.packets > primaryPackets) {
                primaryPackets = stream.packets;
                sample.audioPacketClassCode = stream.packetClassCode;
            }
        }
        if (feedRateCount > 0) {
            sample.audioFeedRateHz = feedRateSum / feedRateCount;
        }
        if (sample.audioLastPacketAgeMs == std::numeric_limits<qint64>::max()) {
            sample.audioLastPacketAgeMs = 0;
        }
    }
    sample.adaptiveFpsCap = m_currentFpsCap;

    const DigitalVoiceWaveformHistoryReading waveformReading =
        m_digitalVoiceWaveformHistory.sample(
            m_model->digitalVoiceWaveformMetrics(), nowMs, elapsedSeconds);
    sample.digitalVoiceWaveformValid = waveformReading.valid;
    sample.digitalVoiceRxValid = waveformReading.rxValid;
    sample.digitalVoiceTxValid = waveformReading.txValid;
    if (waveformReading.rxValid) {
        sample.digitalVoiceWaveformObservationCount = 1;
        sample.digitalVoiceRxSampleRateHz = waveformReading.rxSampleRateHz;
        sample.digitalVoiceVitaGapsPerSecond = waveformReading.vitaSequenceGapsPerSecond;
        sample.digitalVoiceSourceBlocksPerSecond =
            waveformReading.sourceBlockDeficitsPerSecond;
        sample.digitalVoiceTurnaroundMeanUs = waveformReading.turnaroundMeanUs;
        sample.digitalVoiceTurnaroundMaxUs = waveformReading.turnaroundMaxUs;
        sample.digitalVoiceQueueMax = waveformReading.queueMax;
    }
    if (waveformReading.txValid) {
        sample.digitalVoiceTxObservationCount = 1;
        sample.digitalVoiceTxSampleRateHz = waveformReading.txSampleRateHz;
        sample.digitalVoiceTxVitaGapsPerSecond =
            waveformReading.txVitaSequenceGapsPerSecond;
        sample.digitalVoiceTxNullFrames = waveformReading.txNullFrames;
        sample.digitalVoiceTxPcmClips = waveformReading.txPcmClips;
        sample.digitalVoiceTxPcmInvalid = waveformReading.txPcmInvalid;
        sample.digitalVoiceTxSendFailures = waveformReading.txSendFailures;
        sample.digitalVoiceTxQueueMax = waveformReading.txQueueMax;
        sample.digitalVoiceTxTailSamples = waveformReading.txTailSamples;
        sample.digitalVoiceTxTailUs = waveformReading.txTailUs;
    }
    if (waveformReading.valid) {
        m_hasDigitalVoiceWaveformTelemetry = true;
    }

    sampleTunnel(sample);

    m_lastSampleMs = nowMs;

    m_samples.push_back(sample);
    pruneSamples(nowMs);
}

void NetworkDiagnosticsHistory::sampleTunnel(NetworkDiagnosticsSample& sample)
{
    const std::optional<TailnetSessionReport> report = m_tunnel.current();
    if (!report) {
        return;
    }
    m_hasTunnelTelemetry = true;
    sample.tunnelValid = true;
    sample.tunnelRttMs = report->rttMs;
    sample.tunnelToClientKbps = report->toClientKbps;
    sample.tunnelFromClientKbps = report->fromClientKbps;

    // Break rates over the window between two shim reports, so the radio's
    // count and this client's cover the same packets (to within one RTT).
    // Only this AetherSDR's own relay session is compared with its own
    // stream counters: the report also carries any other client on this
    // computer (a second AetherSDR, SmartSDR), whose losses aren't ours.
    if (m_tunnel.reportSerial() != m_tunnelSerial) {
        m_tunnelSerial = m_tunnel.reportSerial();
        const quint16 ourPort = tailnetshim::portOfEndpoint(m_model->localUdpEndpoint());
        const TailnetRelaySession* ours = report->sessionForUdpPort(ourPort);
        m_tunnelSendFailures = ours ? static_cast<qint64>(ours->sendFailures) : -1;
        if (!ours || ourPort != m_tunnelSessionPort) {
            // Not streaming yet, or a different session than last time:
            // its counters start a new baseline.
            m_tunnelSessionPort = ours ? ourPort : 0;
            m_tunnelClientPackets = -1;
        }
        if (!ours) {
            m_tunnelRadioBreakPct = 0.0;
            m_tunnelAddedBreakPct = 0.0;
            sample.tunnelRadioBreakPct = 0.0;
            sample.tunnelAddedBreakPct = 0.0;
            return;
        }
        qint64 clientPackets = 0;
        qint64 clientBreaks = 0;
        for (int i = 0; i < ReceiveStreamStats::Count; ++i) {
            const ReceiveStreamStats::Counters cs =
                m_model->categoryStats(static_cast<ReceiveStreamStats::Category>(i));
            clientPackets += cs.packets;
            clientBreaks += cs.breaks;
        }
        const qint64 radioPackets = static_cast<qint64>(ours->radioPackets);
        const qint64 radioBreaks = static_cast<qint64>(ours->radioBreaks);
        // A new session (or a restarted shim or stream) resets a counter:
        // take a fresh baseline rather than a negative window.
        const bool reset = m_tunnelClientPackets < 0 || clientPackets < m_tunnelClientPackets
            || radioPackets < m_tunnelRadioPackets || clientBreaks < m_tunnelClientBreaks
            || radioBreaks < m_tunnelRadioBreaks;
        if (reset) {
            m_tunnelRadioBreakPct = 0.0;
            m_tunnelAddedBreakPct = 0.0;
        } else {
            const qint64 dRadioPackets = radioPackets - m_tunnelRadioPackets;
            const qint64 dRadioBreaks = radioBreaks - m_tunnelRadioBreaks;
            m_tunnelRadioBreakPct = dRadioPackets > 0 ? dRadioBreaks * 100.0 / dRadioPackets : 0.0;
            m_tunnelAddedBreakPct = tailnetshim::tunnelBreakPercent(
                clientPackets - m_tunnelClientPackets, clientBreaks - m_tunnelClientBreaks,
                dRadioPackets, dRadioBreaks);
        }
        m_tunnelClientPackets = clientPackets;
        m_tunnelClientBreaks = clientBreaks;
        m_tunnelRadioPackets = radioPackets;
        m_tunnelRadioBreaks = radioBreaks;
    }
    sample.tunnelRadioBreakPct = m_tunnelRadioBreakPct;
    sample.tunnelAddedBreakPct = m_tunnelAddedBreakPct;
}

void NetworkDiagnosticsHistory::pruneSamples(qint64 nowMs)
{
    static constexpr qint64 kMaxHistoryMs = 7LL * 24 * 60 * 60 * 1000;
    static constexpr qint64 kRawHistoryMs = 60LL * 60 * 1000;
    const qint64 cutoff = nowMs - kMaxHistoryMs;
    const qint64 rawCutoff = nowMs - kRawHistoryMs;
    QVector<NetworkDiagnosticsSample> compacted;
    compacted.reserve(m_samples.size());

    qint64 lastMinuteBucket = -1;
    int bucketSampleCount = 0;
    auto mergeAverage = [](double current, double incoming, int currentCount) {
        return ((current * currentCount) + incoming) / (currentCount + 1);
    };
    auto mergeWeightedAverage = [](double current,
                                   int currentCount,
                                   double incoming,
                                   int incomingCount) {
        const int totalCount = currentCount + incomingCount;
        return totalCount <= 0
            ? 0.0
            : ((current * currentCount) + (incoming * incomingCount))
                / totalCount;
    };
    for (const NetworkDiagnosticsSample& sample : m_samples) {
        if (sample.timestampMs < cutoff) {
            continue;
        }
        if (sample.timestampMs >= rawCutoff) {
            compacted.push_back(sample);
            lastMinuteBucket = -1;
            bucketSampleCount = 0;
            continue;
        }

        const qint64 minuteBucket = sample.timestampMs / 60000;
        if (minuteBucket != lastMinuteBucket) {
            compacted.push_back(sample);
            lastMinuteBucket = minuteBucket;
            bucketSampleCount = 1;
        } else if (!compacted.isEmpty()) {
            NetworkDiagnosticsSample& bucket = compacted.last();
            bucket.rxKbps = mergeAverage(bucket.rxKbps, sample.rxKbps, bucketSampleCount);
            bucket.txKbps = mergeAverage(bucket.txKbps, sample.txKbps, bucketSampleCount);
            bucket.audioKbps = mergeAverage(bucket.audioKbps, sample.audioKbps, bucketSampleCount);
            bucket.fftKbps = mergeAverage(bucket.fftKbps, sample.fftKbps, bucketSampleCount);
            bucket.waterfallKbps = mergeAverage(bucket.waterfallKbps, sample.waterfallKbps, bucketSampleCount);
            bucket.meterKbps = mergeAverage(bucket.meterKbps, sample.meterKbps, bucketSampleCount);
            bucket.daxKbps = mergeAverage(bucket.daxKbps, sample.daxKbps, bucketSampleCount);
            bucket.rttMs = std::max(bucket.rttMs, sample.rttMs);
            bucket.audioGapMs = std::max(bucket.audioGapMs, sample.audioGapMs);
            bucket.audioJitterMs = std::max(bucket.audioJitterMs, sample.audioJitterMs);
            bucket.packetLossPct = std::max(bucket.packetLossPct, sample.packetLossPct);
            bucket.audioLossPct = std::max(bucket.audioLossPct, sample.audioLossPct);
            bucket.fftLossPct = std::max(bucket.fftLossPct, sample.fftLossPct);
            bucket.waterfallLossPct = std::max(bucket.waterfallLossPct, sample.waterfallLossPct);
            bucket.meterLossPct = std::max(bucket.meterLossPct, sample.meterLossPct);
            bucket.daxLossPct = std::max(bucket.daxLossPct, sample.daxLossPct);
            bucket.audioBufferMs = sample.audioBufferMs;
            bucket.underrunsPerSecond = std::max(bucket.underrunsPerSecond, sample.underrunsPerSecond);
            bucket.audioFeedRateHz =
                mergeAverage(bucket.audioFeedRateHz, sample.audioFeedRateHz, bucketSampleCount);
            bucket.audioFeedDeficitMs = std::max(bucket.audioFeedDeficitMs, sample.audioFeedDeficitMs);
            bucket.audioLatePacketsPerSecond =
                std::max(bucket.audioLatePacketsPerSecond, sample.audioLatePacketsPerSecond);
            bucket.audioLatePackets = sample.audioLatePackets;
            bucket.audioPacketGaps = sample.audioPacketGaps;
            bucket.audioLastPacketAgeMs = sample.audioLastPacketAgeMs;
            bucket.audioPacketClassCode = sample.audioPacketClassCode;
            bucket.audioStreamCount = sample.audioStreamCount;
            if (sample.tunnelValid) {
                // Rates average over the minute; RTT and breaks keep the worst case,
                // like the link RTT and loss above.
                if (!bucket.tunnelValid) {
                    bucket.tunnelValid = true;
                    bucket.tunnelRttMs = sample.tunnelRttMs;
                    bucket.tunnelToClientKbps = sample.tunnelToClientKbps;
                    bucket.tunnelFromClientKbps = sample.tunnelFromClientKbps;
                    bucket.tunnelRadioBreakPct = sample.tunnelRadioBreakPct;
                    bucket.tunnelAddedBreakPct = sample.tunnelAddedBreakPct;
                } else {
                    bucket.tunnelRttMs = std::max(bucket.tunnelRttMs, sample.tunnelRttMs);
                    bucket.tunnelToClientKbps = mergeAverage(
                        bucket.tunnelToClientKbps, sample.tunnelToClientKbps, bucketSampleCount);
                    bucket.tunnelFromClientKbps = mergeAverage(
                        bucket.tunnelFromClientKbps, sample.tunnelFromClientKbps, bucketSampleCount);
                    bucket.tunnelRadioBreakPct = std::max(bucket.tunnelRadioBreakPct,
                                                          sample.tunnelRadioBreakPct);
                    bucket.tunnelAddedBreakPct = std::max(bucket.tunnelAddedBreakPct,
                                                          sample.tunnelAddedBreakPct);
                }
            }
            if (sample.digitalVoiceRxValid) {
                const int incomingCount =
                    std::max(1, sample.digitalVoiceWaveformObservationCount);
                if (!bucket.digitalVoiceRxValid) {
                    bucket.digitalVoiceWaveformValid = true;
                    bucket.digitalVoiceRxValid = true;
                    bucket.digitalVoiceWaveformObservationCount = incomingCount;
                    bucket.digitalVoiceRxSampleRateHz = sample.digitalVoiceRxSampleRateHz;
                    bucket.digitalVoiceVitaGapsPerSecond = sample.digitalVoiceVitaGapsPerSecond;
                    bucket.digitalVoiceSourceBlocksPerSecond = sample.digitalVoiceSourceBlocksPerSecond;
                    bucket.digitalVoiceTurnaroundMeanUs = sample.digitalVoiceTurnaroundMeanUs;
                    bucket.digitalVoiceTurnaroundMaxUs = sample.digitalVoiceTurnaroundMaxUs;
                    bucket.digitalVoiceQueueMax = sample.digitalVoiceQueueMax;
                } else {
                    const int currentCount =
                        std::max(1, bucket.digitalVoiceWaveformObservationCount);
                    bucket.digitalVoiceRxSampleRateHz = mergeWeightedAverage(
                        bucket.digitalVoiceRxSampleRateHz,
                        currentCount,
                        sample.digitalVoiceRxSampleRateHz,
                        incomingCount);
                    bucket.digitalVoiceVitaGapsPerSecond = mergeWeightedAverage(
                        bucket.digitalVoiceVitaGapsPerSecond,
                        currentCount,
                        sample.digitalVoiceVitaGapsPerSecond,
                        incomingCount);
                    bucket.digitalVoiceSourceBlocksPerSecond = mergeWeightedAverage(
                        bucket.digitalVoiceSourceBlocksPerSecond,
                        currentCount,
                        sample.digitalVoiceSourceBlocksPerSecond,
                        incomingCount);
                    bucket.digitalVoiceTurnaroundMeanUs = mergeWeightedAverage(
                        bucket.digitalVoiceTurnaroundMeanUs,
                        currentCount,
                        sample.digitalVoiceTurnaroundMeanUs,
                        incomingCount);
                    bucket.digitalVoiceTurnaroundMaxUs = std::max(
                        bucket.digitalVoiceTurnaroundMaxUs,
                        sample.digitalVoiceTurnaroundMaxUs);
                    bucket.digitalVoiceQueueMax = std::max(
                        bucket.digitalVoiceQueueMax,
                        sample.digitalVoiceQueueMax);
                    bucket.digitalVoiceWaveformObservationCount =
                        currentCount + incomingCount;
                }
            }
            if (sample.digitalVoiceTxValid) {
                const int incomingCount =
                    std::max(1, sample.digitalVoiceTxObservationCount);
                if (!bucket.digitalVoiceTxValid) {
                    bucket.digitalVoiceWaveformValid = true;
                    bucket.digitalVoiceTxValid = true;
                    bucket.digitalVoiceTxObservationCount = incomingCount;
                    bucket.digitalVoiceTxSampleRateHz =
                        sample.digitalVoiceTxSampleRateHz;
                    bucket.digitalVoiceTxVitaGapsPerSecond =
                        sample.digitalVoiceTxVitaGapsPerSecond;
                    bucket.digitalVoiceTxNullFrames =
                        sample.digitalVoiceTxNullFrames;
                    bucket.digitalVoiceTxPcmClips =
                        sample.digitalVoiceTxPcmClips;
                    bucket.digitalVoiceTxPcmInvalid =
                        sample.digitalVoiceTxPcmInvalid;
                    bucket.digitalVoiceTxSendFailures =
                        sample.digitalVoiceTxSendFailures;
                    bucket.digitalVoiceTxQueueMax =
                        sample.digitalVoiceTxQueueMax;
                    bucket.digitalVoiceTxTailSamples =
                        sample.digitalVoiceTxTailSamples;
                    bucket.digitalVoiceTxTailUs = sample.digitalVoiceTxTailUs;
                } else {
                    const int currentCount =
                        std::max(1, bucket.digitalVoiceTxObservationCount);
                    bucket.digitalVoiceTxSampleRateHz = mergeWeightedAverage(
                        bucket.digitalVoiceTxSampleRateHz,
                        currentCount,
                        sample.digitalVoiceTxSampleRateHz,
                        incomingCount);
                    bucket.digitalVoiceTxVitaGapsPerSecond =
                        mergeWeightedAverage(
                            bucket.digitalVoiceTxVitaGapsPerSecond,
                            currentCount,
                            sample.digitalVoiceTxVitaGapsPerSecond,
                            incomingCount);
                    bucket.digitalVoiceTxNullFrames = std::max(
                        bucket.digitalVoiceTxNullFrames,
                        sample.digitalVoiceTxNullFrames);
                    bucket.digitalVoiceTxPcmClips = std::max(
                        bucket.digitalVoiceTxPcmClips,
                        sample.digitalVoiceTxPcmClips);
                    bucket.digitalVoiceTxPcmInvalid = std::max(
                        bucket.digitalVoiceTxPcmInvalid,
                        sample.digitalVoiceTxPcmInvalid);
                    bucket.digitalVoiceTxSendFailures = std::max(
                        bucket.digitalVoiceTxSendFailures,
                        sample.digitalVoiceTxSendFailures);
                    bucket.digitalVoiceTxQueueMax = std::max(
                        bucket.digitalVoiceTxQueueMax,
                        sample.digitalVoiceTxQueueMax);
                    bucket.digitalVoiceTxTailSamples = std::max(
                        bucket.digitalVoiceTxTailSamples,
                        sample.digitalVoiceTxTailSamples);
                    bucket.digitalVoiceTxTailUs = std::max(
                        bucket.digitalVoiceTxTailUs,
                        sample.digitalVoiceTxTailUs);
                    bucket.digitalVoiceTxObservationCount =
                        currentCount + incomingCount;
                }
            }
            ++bucketSampleCount;
        }
    }
    m_samples = std::move(compacted);

    // Prune throttle events on the same window as the sample history so the
    // event vector doesn't grow unbounded during long-running sessions.
    const qint64 eventCutoff = nowMs - kMaxHistoryMs;
    m_throttleEvents.erase(
        std::remove_if(m_throttleEvents.begin(), m_throttleEvents.end(),
                       [eventCutoff](const ThrottleEvent& ev) {
                           return ev.timestampMs < eventCutoff;
                       }),
        m_throttleEvents.end());
    // Drop any leading close-events left orphaned by the pruning above.
    // This happens when a throttle session started before the cutoff (open
    // pruned) but ended after it (close survives).  The span builder skips
    // unmatched close events, but removing them keeps the vector clean and
    // the intent explicit.
    while (!m_throttleEvents.isEmpty() && !m_throttleEvents.first().active)
        m_throttleEvents.removeFirst();
}

static void updateAudioStreamTable(QTableWidget* table,
                                   const RadioModel* model,
                                   const QVector<AudioStreamDiagnostics>& audioStreams)
{
    if (!table) {
        return;
    }

    auto& tm = AetherSDR::ThemeManager::instance();
    const QColor itemColor = tm.color(table, QStringLiteral("color.canon.inkSoft"));
    const QColor warnColor = tm.color(table, QStringLiteral("color.accent.warning"));
    const QColor dimColor = tm.color(table, QStringLiteral("color.canon.muted"));
    auto makeItem = [itemColor](const QString& text, const QColor& color = QColor()) {
        auto* item = new QTableWidgetItem(text);
        item->setForeground(color.isValid() ? color : itemColor);
        return item;
    };
    auto makeNumberItem = [&](const QString& text, bool warning = false) {
        auto* item = makeItem(text, warning ? warnColor : itemColor);
        item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        return item;
    };

    const QStringList sliceLabels = audibleSliceLabels(model);
    table->setRowCount(audioStreams.isEmpty()
                       ? 1
                       : static_cast<int>(audioStreams.size()));
    table->clearContents();

    if (audioStreams.isEmpty()) {
        table->setItem(0, 0, makeItem("Waiting"));
        table->setItem(0, 1, makeItem(formatAudioStreamSource(sliceLabels), dimColor));
        for (int col = 2; col < table->columnCount(); ++col) {
            table->setItem(0, col, makeItem("--", dimColor));
        }
        table->resizeRowsToContents();
        return;
    }

    for (int row = 0; row < static_cast<int>(audioStreams.size()); ++row) {
        const AudioStreamDiagnostics& stream = audioStreams.at(row);
        const bool late = stream.latePackets > 0;
        const bool gaps = stream.sequenceErrors > 0;
        table->setItem(row, 0, makeItem(formatStreamId(stream.streamId)));
        table->setItem(row, 1, makeItem(formatAudioStreamSource(sliceLabels)));
        table->setItem(row, 2, makeItem(formatAudioStreamFormat(stream.packetClassCode)));
        table->setItem(row, 3, makeNumberItem(formatFeedRate(stream.feedRateHz)));
        table->setItem(row, 4, makeNumberItem(formatFeedDeficit(std::max(0.0, stream.deficitMs)),
                                              stream.deficitMs >= 20.0));
        table->setItem(row, 5, makeNumberItem(QString::number(stream.latePackets), late));
        table->setItem(row, 6, makeNumberItem(QString::number(stream.sequenceErrors), gaps));
        table->setItem(row, 7, makeNumberItem(QString("%1 ms").arg(stream.maxGapMs),
                                              stream.maxGapMs > stream.expectedPacketMs * 2.0));
        table->setItem(row, 8, makeNumberItem(QString("%1 ms ago").arg(stream.lastPacketAgeMs),
                                              stream.lastPacketAgeMs > 1000));
    }

    table->resizeRowsToContents();
}

void NetworkDiagnosticsDialog::refresh()
{
    const NetworkDiagnosticsSample sample = m_history ? m_history->latestSample() : NetworkDiagnosticsSample{};

    const bool waveformSeen =
        (m_history && m_history->hasDigitalVoiceWaveformTelemetry())
        || m_model->digitalVoiceWaveformHealth() != DigitalVoiceWaveformHealth::Inactive;
    if (m_digitalVoiceWaveformNavigationItem) {
        m_digitalVoiceWaveformNavigationItem->setHidden(!waveformSeen);
    }
    if (waveformSeen) {
        const DigitalVoiceWaveformMetrics& metrics = m_model->digitalVoiceWaveformMetrics();
        const DigitalVoiceWaveformHealth health = m_model->digitalVoiceWaveformHealth();
        const std::optional<DigitalVoiceModeId> mode =
            DigitalVoiceModeRegistry::modeForRadioMode(metrics.mode);
        m_digitalVoiceWaveformModeLabel->setText(
            mode.has_value()
                ? DigitalVoiceModeRegistry::descriptor(mode.value()).displayName
                : (metrics.mode.isEmpty() ? QStringLiteral("--") : metrics.mode));
        m_digitalVoiceWaveformHealthLabel->setText(m_model->digitalVoiceWaveformHealthName());
        if (isDegradedDigitalVoiceWaveformHealth(health)) {
            AetherSDR::ThemeManager::instance().applyStyleSheet(
                m_digitalVoiceWaveformHealthLabel,
                "QLabel { color: {{color.accent.warning}}; font-weight: 700; }");
        } else {
            AetherSDR::ThemeManager::instance().applyStyleSheet(
                m_digitalVoiceWaveformHealthLabel,
                "QLabel { color: {{color.canon.ink}}; font-weight: 700; }");
        }

        if (sample.digitalVoiceRxValid) {
            m_digitalVoiceWaveformRateLabel->setText(
                QStringLiteral("%1 ksps")
                    .arg(sample.digitalVoiceRxSampleRateHz / 1000.0, 0, 'f', 2));
            m_digitalVoiceWaveformGapLabel->setText(
                QStringLiteral("%1 total  |  %2/s")
                    .arg(metrics.vitaSequenceGapsTotal)
                    .arg(sample.digitalVoiceVitaGapsPerSecond, 0, 'f', 1));
            m_digitalVoiceWaveformSourceLabel->setText(
                QStringLiteral("%1 total  |  %2/s")
                    .arg(metrics.sourceBlockDeficitsTotal)
                    .arg(sample.digitalVoiceSourceBlocksPerSecond, 0, 'f', 1));
            m_digitalVoiceWaveformTurnaroundLabel->setText(
                QStringLiteral("%1 us mean  |  %2 us max")
                    .arg(sample.digitalVoiceTurnaroundMeanUs, 0, 'f', 1)
                    .arg(sample.digitalVoiceTurnaroundMaxUs));
            m_digitalVoiceWaveformQueueLabel->setText(
                QString::number(sample.digitalVoiceQueueMax));
        } else {
            m_digitalVoiceWaveformRateLabel->setText(QStringLiteral("No recent data"));
            m_digitalVoiceWaveformGapLabel->setText(QStringLiteral("--"));
            m_digitalVoiceWaveformSourceLabel->setText(QStringLiteral("--"));
            m_digitalVoiceWaveformTurnaroundLabel->setText(QStringLiteral("--"));
            m_digitalVoiceWaveformQueueLabel->setText(QStringLiteral("--"));
        }
        if (sample.digitalVoiceTxValid) {
            m_digitalVoiceWaveformTxRateLabel->setText(
                sample.digitalVoiceTxSampleRateHz > 0.0
                    ? QStringLiteral("%1 ksps")
                          .arg(sample.digitalVoiceTxSampleRateHz / 1000.0,
                               0, 'f', 2)
                    : QStringLiteral("Measuring"));
            m_digitalVoiceWaveformTxQualityLabel->setText(
                QStringLiteral("%1 null  |  %2 underflow  |  %3 overflow\n"
                               "%4 clipped  |  %5 invalid  |  %6 sequence")
                    .arg(sample.digitalVoiceTxNullFrames)
                    .arg(metrics.txAmbeUnderflows)
                    .arg(metrics.txAmbeOverflows)
                    .arg(sample.digitalVoiceTxPcmClips)
                    .arg(sample.digitalVoiceTxPcmInvalid)
                    .arg(metrics.txAmbeSequenceErrors));
            m_digitalVoiceWaveformTxTailLabel->setText(
                QStringLiteral("%1 frames / %2 ms pre-roll\n"
                               "%3 frames / %4 ms drain  |  %5 timeout  |  %6 dropped")
                    .arg(metrics.txPreRollFrames)
                    .arg(metrics.txPreRollDelayMs)
                    .arg(metrics.txDrainFrames)
                    .arg(sample.digitalVoiceTxTailUs / 1000.0, 0, 'f', 1)
                    .arg(metrics.txDrainTimeouts)
                    .arg(metrics.txDrainDiscardedFrames));
        } else {
            m_digitalVoiceWaveformTxRateLabel->setText(QStringLiteral("No recent data"));
            m_digitalVoiceWaveformTxQualityLabel->setText(QStringLiteral("--"));
            m_digitalVoiceWaveformTxTailLabel->setText(QStringLiteral("--"));
        }
    }

    // Status and RTT
    m_statusLabel->setText(m_model->networkQuality());
    m_targetIpLabel->setText(m_model->targetRadioIp().isEmpty()
                                 ? "Not connected"
                                 : m_model->targetRadioIp());
    m_sourcePathLabel->setText(m_model->selectedSourcePath());
    m_tcpEndpointLabel->setText(m_model->localTcpEndpoint());
    m_udpEndpointLabel->setText(m_model->localUdpEndpoint());
    m_udpSeenLabel->setText(m_model->firstUdpPacketSeen() ? "Yes" : "No");

    // "< 1 ms" is what a zero RTT formats to, so on a transport that has no
    // round trip to time these three would advertise the best latency the app
    // can display — from a measurement nothing ever took. Say so instead.
    const bool haveRtt = m_model->hasLinkRtt();
    const int rtt = m_model->lastPingRtt();
    const QString rttText = haveRtt
        ? (rtt < 1 ? QStringLiteral("< 1 ms") : QStringLiteral("%1 ms").arg(rtt))
        : kNotMeasuredOnLink;
    m_rttLabel->setText(rttText);
    m_overviewStatusValue->setText(m_model->networkQuality());
    m_overviewLatencyValue->setText(haveRtt ? rttText : QStringLiteral("n/a"));

    const int maxRtt = m_model->maxPingRtt();
    m_maxRttLabel->setText(
        haveRtt ? (maxRtt < 1 ? QStringLiteral("< 1 ms") : QStringLiteral("%1 ms").arg(maxRtt))
                : kNotMeasuredOnLink);

    // Per-category rates
    static constexpr ReceiveStreamStats::Category cats[] = {
        ReceiveStreamStats::Audio, ReceiveStreamStats::Spectrum,
        ReceiveStreamStats::Waterfall, ReceiveStreamStats::Meter
    };
    QLabel* rateLabels[] = { m_audioRateLabel, m_fftRateLabel, m_wfRateLabel, m_meterRateLabel };
    QLabel* dropLabels[] = { m_audioDropLabel, m_fftDropLabel, m_wfDropLabel, m_meterDropLabel };

    // The per-category breakdown describes the VITA-49 multiplex: five
    // separately-sequenced streams sharing one socket. A transport that carries
    // everything in a single stream has no such split, and printing "0 kbps ·
    // 0 / 0 packets" on five rows reads as five dead streams rather than as a
    // distinction that does not apply to this radio. The TOTAL rx/tx rows below
    // are real on both and are left alone.
    const bool perStream = m_model->hasStreamCategoryStats();
    const QString notApplicable = QStringLiteral("n/a");

    for (int i = 0; i < 4; ++i) {
        if (!perStream) {
            rateLabels[i]->setText(notApplicable);
            dropLabels[i]->setText(notApplicable);
            continue;
        }
        ReceiveStreamStats::Counters cs = m_model->categoryStats(cats[i]);
        double rateKbps = 0.0;
        if (cats[i] == ReceiveStreamStats::Audio) {
            rateKbps = sample.audioKbps;
        } else if (cats[i] == ReceiveStreamStats::Spectrum) {
            rateKbps = sample.fftKbps;
        } else if (cats[i] == ReceiveStreamStats::Waterfall) {
            rateKbps = sample.waterfallKbps;
        } else if (cats[i] == ReceiveStreamStats::Meter) {
            rateKbps = sample.meterKbps;
        }
        rateLabels[i]->setText(QString("%1 kbps").arg(static_cast<int>(rateKbps)));
        QString drop = formatDrop(cs, cats[i]);
        drop += QStringLiteral(" · %1 reordered").arg(cs.reordered);
        if (cats[i] == ReceiveStreamStats::Spectrum
            || cats[i] == ReceiveStreamStats::Waterfall) {
            drop += QStringLiteral(" \u00b7 %1 late").arg(cs.late);
        }
        dropLabels[i]->setText(drop);
    }

    // DAX traffic
    if (!perStream) {
        m_daxRateLabel->setText(notApplicable);
        m_daxDropLabel->setText(notApplicable);
    } else {
        ReceiveStreamStats::Counters cs = m_model->categoryStats(ReceiveStreamStats::Dax);
        m_daxRateLabel->setText(QString("%1 kbps").arg(static_cast<int>(sample.daxKbps)));
        m_daxDropLabel->setText(formatDrop(cs, ReceiveStreamStats::Dax));
    }

    // Total RX: all UDP bytes received on our VITA-49 socket
    m_rxRateLabel->setText(QString("%1 kbps").arg(static_cast<int>(sample.rxKbps)));
    m_txRateLabel->setText(QString("%1 kbps").arg(static_cast<int>(sample.txKbps)));

    // Total dropped (across all owned streams)
    const int dropped = m_model->packetDropCount();
    const int total = m_model->packetTotalCount();
    if (total > 0) {
        const int windowPackets = m_model->packetLossWindowPackets();
        const int windowDrops = m_model->packetLossWindowDrops();
        const double windowPct = m_model->packetLossPercent();
        m_overviewLossValue->setText(QString("%1%").arg(windowPct, 0, 'f', 2));
        m_droppedLabel->setText(
            QString("Last %1s gap events: %2 / %3 (%4%)   Total missing / DAX breaks: %5 (%6 received)")
                .arg(m_model->packetLossWindowSeconds())
                .arg(windowDrops)
                .arg(windowPackets)
                .arg(windowPct, 0, 'f', 2)
                .arg(dropped).arg(total));
    } else {
        m_droppedLabel->setText("No packets received yet");
        m_overviewLossValue->setText("0.00%");
    }

    if (m_audio) {
        const quint64 underruns = m_audio->rxBufferUnderrunCount();
        const QVector<AudioStreamDiagnostics> audioStreams =
            m_model->audioStreamDiagnostics();
        const QStringList sliceLabels = audibleSliceLabels(m_model);
        m_audioBufferLabel->setText(formatAudioBuffer(m_audio->rxBufferBytes(), m_audio->rxBufferMs()));
        m_overviewAudioValue->setText(QString("%1 ms").arg(m_audio->rxBufferMs(), 0, 'f', 1));
        m_audioBufferPeakLabel->setText(formatAudioBufferPeaks(m_audio->rxBufferPeakBytes(), m_audio->rxBufferPeakMs()));
        m_audioUnderrunLabel->setText(QString::number(underruns));
        m_audioUnderrunRateLabel->setText(QString::number(sample.underrunsPerSecond, 'f', 0));

        // formatMsValue(0) is "< 1 ms", and the model clamps the seam's
        // "not measured" sentinel to 0 so the charts stay numeric — so these
        // three ask the same question the RTT rows above do before printing.
        // A backend is `reported` from its first tick, a second before its first
        // delivery-timing window closes.
        const bool haveTiming = m_model->hasLinkTiming();
        m_audioPacketGapLabel->setText(
            haveTiming ? formatMsValue(m_model->audioPacketGapMs()) : kNotMeasuredOnLink);
        m_audioPacketGapMaxLabel->setText(
            haveTiming ? formatMsValue(m_model->audioPacketGapMaxMs()) : kNotMeasuredOnLink);
        m_audioJitterLabel->setText(
            haveTiming ? formatMsValue(m_model->audioPacketJitterMs()) : kNotMeasuredOnLink);
        m_audioStreamLabel->setText(formatAudioStream(sample, sliceLabels));
        m_audioFeedRateLabel->setText(formatFeedRate(sample.audioFeedRateHz, sample.audioStreamCount));
        m_audioFeedDeficitLabel->setText(formatFeedDeficit(sample.audioFeedDeficitMs));
        m_audioLateGapLabel->setText(formatLateArrivals(sample.audioLatePackets,
                                                        sample.audioLatePacketsPerSecond));
        const AudioHealthStatus audioHealth = formatAudioHealth(sample);
        m_audioStreamHealthLabel->setText(audioHealth.text);
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_audioStreamHealthLabel, audioHealthStyle(audioHealth.state));
        m_audioStreamsDetailLabel->setText(formatAudioSupportDetails(sample.audioStreamCount,
                                                                     sliceLabels));
        updateAudioStreamTable(m_audioStreamsTable, m_model, audioStreams);
    } else {
        m_audioBufferLabel->setText("Unavailable");
        m_audioBufferPeakLabel->setText("Unavailable");
        m_audioUnderrunLabel->setText("Unavailable");
        m_audioUnderrunRateLabel->setText("Unavailable");
        m_audioPacketGapLabel->setText("Unavailable");
        m_audioPacketGapMaxLabel->setText("Unavailable");
        m_audioJitterLabel->setText("Unavailable");
        m_audioStreamLabel->setText("Unavailable");
        m_audioFeedRateLabel->setText("Unavailable");
        m_audioFeedDeficitLabel->setText("Unavailable");
        m_audioLateGapLabel->setText("Unavailable");
        m_audioStreamHealthLabel->setText("Unavailable");
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_audioStreamHealthLabel, "QLabel { color: {{color.canon.muted}}; font-weight: 700; }");
        m_audioStreamsDetailLabel->setText("Unavailable");
        updateAudioStreamTable(m_audioStreamsTable, m_model, {});
        m_overviewAudioValue->setText("Unavailable");
    }

    // Color the status label
    const QString q = m_model->networkQuality();
    if (q == "Excellent" || q == "Very Good") {
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_statusLabel, "QLabel { color: {{color.accent.success}}; font-weight: 700; }");
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_overviewStatusValue, "QLabel { color: {{color.accent.success}}; font-weight: 700; font-size: 18px; }");
    } else if (q == "Good") {
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_statusLabel, "QLabel { color: {{color.canon.aqua}}; font-weight: 700; }");
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_overviewStatusValue, "QLabel { color: {{color.canon.aqua}}; font-weight: 700; font-size: 18px; }");
    } else if (q == "Fair") {
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_statusLabel, "QLabel { color: {{color.accent.warning}}; font-weight: 700; }");
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_overviewStatusValue, "QLabel { color: {{color.accent.warning}}; font-weight: 700; font-size: 18px; }");
    } else if (q == "Poor") {
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_statusLabel, "QLabel { color: {{color.accent.danger}}; font-weight: 700; }");
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_overviewStatusValue, "QLabel { color: {{color.accent.danger}}; font-weight: 700; font-size: 18px; }");
    } else {
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_statusLabel, "QLabel { color: {{color.canon.ink}}; font-weight: 700; }");
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_overviewStatusValue, "QLabel { color: {{color.canon.ink}}; font-weight: 700; font-size: 18px; }");
    }

    // ── Adaptive throttle badge and Details subsection ───────────────────
    {
        // sampledFpsCap is up-to-1s stale (read from the 1 Hz sample history);
        // pendingLift below is read live from the model because it can flip
        // between sample boundaries.
        const int  sampledFpsCap = sample.adaptiveFpsCap;
        const bool throttleActive = sampledFpsCap > 0;
        const bool pendingLift  = throttleActive && m_model->pendingThrottleLift();

        if (m_throttleBadge) {
            m_throttleBadge->setVisible(throttleActive);
            if (throttleActive) {
                m_throttleBadge->setText(
                    QString("Adaptive throttle: %1 fps cap%2")
                        .arg(sampledFpsCap)
                        .arg(pendingLift ? QStringLiteral(" (restoring)") : QString{}));
            }
        }

        const bool everThrottled = m_history && m_history->throttleSessionCount() > 0;
        if (m_throttleSection)
            m_throttleSection->setVisible(throttleActive || everThrottled);

        if (throttleActive || everThrottled) {
            if (m_throttleStateLabel) {
                if (throttleActive) {
                    m_throttleStateLabel->setText(QString("%1 fps cap").arg(sampledFpsCap));
                    m_throttleStateLabel->setStyleSheet(
                        QStringLiteral("QLabel { color: %1; font-weight: 600; }").arg(kThrottleAmber));
                } else {
                    m_throttleStateLabel->setText("Inactive");
                    AetherSDR::ThemeManager::instance().applyStyleSheet(m_throttleStateLabel, "QLabel { color: {{color.canon.inkSoft}}; font-weight: 600; }");
                }
            }
            if (m_throttleDwellLabel)
                m_throttleDwellLabel->setText(pendingLift ? "Yes — stabilising" : (throttleActive ? "No" : "--"));
            if (m_throttleSessionLabel && m_history)
                m_throttleSessionLabel->setText(QString::number(m_history->throttleSessionCount()));
        }
    }

    refreshTunnel(sample);
    updateCharts();
}

static QString formatTunnelDuration(double seconds)
{
    const qint64 s = static_cast<qint64>(std::max(0.0, seconds));
    if (s < 60) {
        return QStringLiteral("%1 s").arg(s);
    }
    if (s < 3600) {
        return QStringLiteral("%1 min").arg(s / 60);
    }
    return QStringLiteral("%1 h %2 min").arg(s / 3600).arg((s % 3600) / 60);
}

void NetworkDiagnosticsDialog::refreshTunnel(const NetworkDiagnosticsSample& sample)
{
    if (!m_tunnelSection || !m_history) {
        return;
    }
    // The trend traces keep the history; the panel describes this session only.
    const bool show = m_history->hasTunnelTelemetry() && m_history->isTunnelPolling();
    m_tunnelSection->setVisible(show);
    if (m_overviewTunnelLatencyLabel) {
        m_overviewTunnelLatencyLabel->setVisible(show);
    }
    if (!show) {
        return;
    }
    const std::optional<TailnetSessionReport> report = m_history->tunnelReport();
    if (m_overviewTunnelLatencyLabel) {
        QString where;
        if (report) {
            if (report->path == QLatin1String("direct")) {
                where = QStringLiteral("direct");
            } else if (report->path == QLatin1String("peer-relay")) {
                where = QStringLiteral("peer relay");
            } else if (report->path == QLatin1String("relay")) {
                where = report->relay.isEmpty() ? QStringLiteral("DERP")
                                                : QStringLiteral("DERP %1").arg(report->relay);
            }
        }
        QString text;
        if (!report) {
            text = QStringLiteral("Tunnel: no report");
        } else if (report->rttMs >= 0.0 && report->rttAgeS <= 60.0) {
            text = where.isEmpty()
                ? QStringLiteral("Tunnel %1 ms").arg(report->rttMs, 0, 'f', 0)
                : QStringLiteral("Tunnel %1 ms, %2").arg(report->rttMs, 0, 'f', 0).arg(where);
        } else {
            text = where.isEmpty() ? QStringLiteral("Tunnel: measuring")
                                   : QStringLiteral("Tunnel: %1, measuring").arg(where);
        }
        m_overviewTunnelLatencyLabel->setText(text);
        m_overviewTunnelLatencyLabel->setAccessibleDescription(
            QStringLiteral("Round trip measured by the radio's remote-access container"));
    }
    if (!report) {
        const QString dash = QStringLiteral("--");
        m_tunnelPathLabel->setText(QStringLiteral("No report"));
        m_tunnelPathLabel->setToolTip(
            QStringLiteral("The radio's remote-access container has stopped answering, "
                           "or this session no longer runs over the tailnet."));
        for (QLabel* l : {m_tunnelPathAgeLabel, m_tunnelRttLabel, m_tunnelRatesLabel,
                          m_tunnelRadioBreaksLabel, m_tunnelAddedBreaksLabel,
                          m_tunnelSendFailuresLabel, m_tunnelShimLabel}) {
            l->setText(dash);
        }
        return;
    }
    QString path;
    if (report->path == QLatin1String("direct")) {
        path = report->endpoint.isEmpty()
            ? QStringLiteral("Direct")
            : QStringLiteral("Direct (%1)").arg(report->endpoint);
    } else if (report->path == QLatin1String("peer-relay")) {
        path = QStringLiteral("Peer relay");
    } else if (report->path == QLatin1String("relay")) {
        path = report->relay.isEmpty() ? QStringLiteral("Relayed (DERP)")
                                       : QStringLiteral("Relayed (DERP %1)").arg(report->relay);
    } else {
        path = QStringLiteral("Unknown");
    }
    m_tunnelPathLabel->setText(path);
    m_tunnelPathLabel->setToolTip(report->path == QLatin1String("relay")
        ? QStringLiteral("Traffic goes through a Tailscale relay server; a direct path is "
                         "usually faster. Opening UDP on either side's firewall can help.")
        : QString());
    m_tunnelPathAgeLabel->setText(report->pathChanges > 0
        ? QStringLiteral("%1 (%2 changes)").arg(formatTunnelDuration(report->pathSinceS))
              .arg(report->pathChanges)
        : formatTunnelDuration(report->pathSinceS));
    // The shim keeps its last successful ping; past a minute it says nothing
    // about the link now, and past 10 s it says how old it is.
    if (report->rttMs < 0.0 || report->rttAgeS > 60.0) {
        m_tunnelRttLabel->setText(QStringLiteral("--"));
    } else {
        const QString via = report->rttVia.isEmpty() ? QStringLiteral("disco") : report->rttVia;
        m_tunnelRttLabel->setText(report->rttAgeS > 10.0
            ? QStringLiteral("%1 ms (%2, %3 s ago)").arg(report->rttMs, 0, 'f', 1).arg(via)
                  .arg(static_cast<int>(report->rttAgeS))
            : QStringLiteral("%1 ms (%2)").arg(report->rttMs, 0, 'f', 1).arg(via));
    }
    m_tunnelRatesLabel->setText(QStringLiteral("%1 / %2 kbps")
        .arg(report->toClientKbps, 0, 'f', 0).arg(report->fromClientKbps, 0, 'f', 0));
    m_tunnelRadioBreaksLabel->setText(
        QStringLiteral("%1%").arg(sample.tunnelRadioBreakPct, 0, 'f', 2));
    m_tunnelAddedBreaksLabel->setText(
        QStringLiteral("%1%").arg(sample.tunnelAddedBreakPct, 0, 'f', 2));
    const qint64 failures = m_history->tunnelSendFailures();
    m_tunnelSendFailuresLabel->setText(failures >= 0 ? QString::number(failures)
                                                     : QStringLiteral("--"));
    m_tunnelShimLabel->setText(QStringLiteral("v%1, %2% CPU, %3 MB, MTU %4")
        .arg(report->version)
        .arg(report->shimCpuPct, 0, 'f', 1)
        .arg(report->shimRssKb / 1024)
        .arg(report->mtuClamp));
}

int NetworkDiagnosticsDialog::selectedRangeSeconds() const
{
    if (!m_rangeCombo) {
        return 5 * 60;
    }
    return m_rangeCombo->currentData().toInt();
}

void NetworkDiagnosticsDialog::updateCharts()
{
    const int rangeSeconds = selectedRangeSeconds();
    const qint64 bucketMs = rangeSeconds <= 5 * 60
        ? 1000
        : std::max<qint64>(5000, (static_cast<qint64>(rangeSeconds) * 1000) / 300);
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const qint64 endMs = rangeSeconds <= 5 * 60 ? nowMs : (nowMs / bucketMs) * bucketMs;
    const qint64 cutoffMs = endMs - static_cast<qint64>(rangeSeconds) * 1000;
    static const QVector<NetworkDiagnosticsSample> kEmptySamples;
    const QVector<NetworkDiagnosticsSample>& samples = m_history ? m_history->samples() : kEmptySamples;

    auto buildSeries = [&](const QString& label, const QColor& color, auto valueFor) {
        TimeSeriesGraphWidget::Series series{label, color, {}, {}};
        series.points.reserve(samples.size());
        if (bucketMs <= 1000) {
            for (const NetworkDiagnosticsSample& sample : samples) {
                if (sample.timestampMs < cutoffMs || sample.timestampMs > endMs) {
                    continue;
                }
                const double secondsFromStart = (sample.timestampMs - cutoffMs) / 1000.0;
                series.points.push_back(QPointF(secondsFromStart,
                                               std::max(0.0, static_cast<double>(valueFor(sample)))));
            }
        } else {
            qint64 currentBucket = -1;
            double bucketSum = 0.0;
            int bucketCount = 0;
            auto flushBucket = [&] {
                if (currentBucket < 0 || bucketCount <= 0) {
                    return;
                }
                const qint64 bucketCenterMs = currentBucket * bucketMs + bucketMs / 2;
                const double secondsFromStart = (bucketCenterMs - cutoffMs) / 1000.0;
                series.points.push_back(QPointF(secondsFromStart, bucketSum / bucketCount));
                bucketSum = 0.0;
                bucketCount = 0;
            };
            for (const NetworkDiagnosticsSample& sample : samples) {
                if (sample.timestampMs < cutoffMs || sample.timestampMs > endMs) {
                    continue;
                }
                const qint64 sampleBucket = sample.timestampMs / bucketMs;
                if (currentBucket != sampleBucket) {
                    flushBucket();
                    currentBucket = sampleBucket;
                }
                bucketSum += std::max(0.0, static_cast<double>(valueFor(sample)));
                ++bucketCount;
            }
            flushBucket();
        }
        return series;
    };
    auto buildSeriesWithUnit = [&](const QString& label,
                                   const QColor& color,
                                   const QString& unitSuffix,
                                   auto valueFor) {
        TimeSeriesGraphWidget::Series series = buildSeries(label, color, valueFor);
        series.unitSuffix = unitSuffix;
        return series;
    };
    auto buildWaveformSeries = [&](const QString& label,
                                   const QColor& color,
                                   const QString& unitSuffix,
                                   auto validFor,
                                   auto valueFor) {
        TimeSeriesGraphWidget::Series series{label, color, {}, unitSuffix};
        series.points.reserve(samples.size());
        series.maxConnectGapSeconds = std::max(
            2.5, static_cast<double>(bucketMs) / 1000.0 * 1.5);
        if (bucketMs <= 1000) {
            for (const NetworkDiagnosticsSample& sample : samples) {
                if (!validFor(sample)
                    || sample.timestampMs < cutoffMs
                    || sample.timestampMs > endMs) {
                    continue;
                }
                const double secondsFromStart =
                    (sample.timestampMs - cutoffMs) / 1000.0;
                series.points.push_back(QPointF(
                    secondsFromStart,
                    std::max(0.0, static_cast<double>(valueFor(sample)))));
            }
        } else {
            qint64 currentBucket = -1;
            double bucketSum = 0.0;
            int bucketCount = 0;
            auto flushBucket = [&] {
                if (currentBucket < 0 || bucketCount <= 0) {
                    return;
                }
                const qint64 bucketCenterMs = currentBucket * bucketMs + bucketMs / 2;
                const double secondsFromStart =
                    (bucketCenterMs - cutoffMs) / 1000.0;
                series.points.push_back(
                    QPointF(secondsFromStart, bucketSum / bucketCount));
                bucketSum = 0.0;
                bucketCount = 0;
            };
            for (const NetworkDiagnosticsSample& sample : samples) {
                if (!validFor(sample)
                    || sample.timestampMs < cutoffMs
                    || sample.timestampMs > endMs) {
                    continue;
                }
                const qint64 sampleBucket = sample.timestampMs / bucketMs;
                if (currentBucket != sampleBucket) {
                    flushBucket();
                    currentBucket = sampleBucket;
                }
                bucketSum += std::max(
                    0.0, static_cast<double>(valueFor(sample)));
                ++bucketCount;
            }
            flushBucket();
        }
        return series;
    };

    // The RTT trace is OMITTED, not zeroed, on a transport with no round trip to
    // time. Samples carry -1 for "not measured", and std::max(0.0, …) inside the
    // series builders would flatten that to a confident 0 ms line running under
    // the real traces — the chart contradicting the "n/a" the latency tile
    // already shows, and the more believable of the two because it is drawn.
    QVector<TimeSeriesGraphWidget::Series> latencySeries;
    if (m_model->hasLinkRtt()) {
        latencySeries.push_back(buildSeriesWithUnit("RTT", QColor("#00b4d8"), " ms", [](const NetworkDiagnosticsSample& s) { return static_cast<double>(s.rttMs); }));
    }
    latencySeries.push_back(buildSeriesWithUnit("Arrival gap", QColor("#f2c94c"), " ms", [](const NetworkDiagnosticsSample& s) { return static_cast<double>(s.audioGapMs); }));
    latencySeries.push_back(buildSeriesWithUnit("Jitter", QColor("#eb5757"), " ms", [](const NetworkDiagnosticsSample& s) { return static_cast<double>(s.audioJitterMs); }));
    // The radio side's own ping to this client over the tailnet, drawn only
    // where the shim reported one, for the same reason as the RTT trace.
    const QColor tunnelColor =
        AetherSDR::ThemeManager::instance().color(this, "color.canon.aqua");
    if (m_history && m_history->hasTunnelTelemetry()) {
        latencySeries.push_back(buildWaveformSeries(
            "Tunnel RTT", tunnelColor, " ms",
            [](const NetworkDiagnosticsSample& s) { return s.tunnelValid && s.tunnelRttMs >= 0.0; },
            [](const NetworkDiagnosticsSample& s) { return s.tunnelRttMs; }));
    }

    // Same reasoning for the per-category rate traces: five flat zero lines
    // would claim five dead streams on a transport that never had five.
    QVector<TimeSeriesGraphWidget::Series> rateSeries{
        buildSeriesWithUnit("RX total", QColor("#00b4d8"), " kbps", [](const NetworkDiagnosticsSample& s) { return s.rxKbps; })
    };
    if (m_model->hasStreamCategoryStats()) {
        rateSeries.push_back(buildSeriesWithUnit("Audio", QColor("#6fcf97"), " kbps", [](const NetworkDiagnosticsSample& s) { return s.audioKbps; }));
        rateSeries.push_back(buildSeriesWithUnit("FFT", QColor("#bb6bd9"), " kbps", [](const NetworkDiagnosticsSample& s) { return s.fftKbps; }));
        rateSeries.push_back(buildSeriesWithUnit("Waterfall", QColor("#f2994a"), " kbps", [](const NetworkDiagnosticsSample& s) { return s.waterfallKbps; }));
        rateSeries.push_back(buildSeriesWithUnit("Meters", QColor("#56ccf2"), " kbps", [](const NetworkDiagnosticsSample& s) { return s.meterKbps; }));
        rateSeries.push_back(buildSeriesWithUnit("DAX", QColor("#bdbdbd"), " kbps", [](const NetworkDiagnosticsSample& s) { return s.daxKbps; }));
    }
    // The TOTAL loss trace is real on both transports — it is the per-category
    // breakdown underneath it that only the VITA-49 multiplex has.
    QVector<TimeSeriesGraphWidget::Series> lossSeries{
        buildSeriesWithUnit("Recent total", QColor("#eb5757"), "%", [](const NetworkDiagnosticsSample& s) { return s.packetLossPct; })
    };
    if (m_history && m_history->hasTunnelTelemetry()) {
        lossSeries.push_back(buildWaveformSeries(
            "Added by tunnel", tunnelColor, "%",
            [](const NetworkDiagnosticsSample& s) { return s.tunnelValid; },
            [](const NetworkDiagnosticsSample& s) { return s.tunnelAddedBreakPct; }));
    }
    if (m_model->hasStreamCategoryStats()) {
        lossSeries.push_back(buildSeriesWithUnit("Audio", QColor("#6fcf97"), "%", [](const NetworkDiagnosticsSample& s) { return s.audioLossPct; }));
        lossSeries.push_back(buildSeriesWithUnit("FFT", QColor("#bb6bd9"), "%", [](const NetworkDiagnosticsSample& s) { return s.fftLossPct; }));
        lossSeries.push_back(buildSeriesWithUnit("Waterfall", QColor("#f2994a"), "%", [](const NetworkDiagnosticsSample& s) { return s.waterfallLossPct; }));
        lossSeries.push_back(buildSeriesWithUnit("Meters", QColor("#56ccf2"), "%", [](const NetworkDiagnosticsSample& s) { return s.meterLossPct; }));
        lossSeries.push_back(buildSeriesWithUnit("DAX", QColor("#bdbdbd"), "%", [](const NetworkDiagnosticsSample& s) { return s.daxLossPct; }));
    }
    QVector<TimeSeriesGraphWidget::Series> audioBufferSeries{
        buildSeriesWithUnit("Buffer", QColor("#00b4d8"), " ms", [](const NetworkDiagnosticsSample& s) { return s.audioBufferMs; }),
        buildSeriesWithUnit("Slow delivery", QColor("#f2c94c"), " ms", [](const NetworkDiagnosticsSample& s) { return s.audioFeedDeficitMs; }),
        buildSeriesWithUnit("Playback underruns", QColor("#eb5757"), "/s", [](const NetworkDiagnosticsSample& s) { return s.underrunsPerSecond; }),
        buildSeriesWithUnit("Late arrivals", QColor("#bb6bd9"), "/s", [](const NetworkDiagnosticsSample& s) { return s.audioLatePacketsPerSecond; })
    };
    QVector<TimeSeriesGraphWidget::Series> audioFeedSeries{
        buildSeriesWithUnit("Avg stream rate", QColor("#6fcf97"), " Hz", [](const NetworkDiagnosticsSample& s) { return s.audioFeedRateHz; }),
        buildSeriesWithUnit("Target", QColor("#8aa8c0"), " Hz", [](const NetworkDiagnosticsSample&) {
            return static_cast<double>(AudioEngine::DEFAULT_SAMPLE_RATE);
        })
    };
    QVector<TimeSeriesGraphWidget::Series> waveformRateSeries{
        buildWaveformSeries(
            "Actual RX",
            QColor("#56ccf2"),
            " ksps",
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceRxValid;
            },
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceRxSampleRateHz / 1000.0;
            }),
        buildWaveformSeries(
            "Actual TX",
            QColor("#f2c94c"),
            " ksps",
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceTxValid
                    && s.digitalVoiceTxSampleRateHz > 0.0;
            },
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceTxSampleRateHz / 1000.0;
            }),
        buildWaveformSeries(
            "24.00 ksps target",
            QColor("#8aa8c0"),
            " ksps",
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceWaveformValid;
            },
            [](const NetworkDiagnosticsSample&) { return 24.0; })
    };
    QVector<TimeSeriesGraphWidget::Series> waveformErrorSeries{
        buildWaveformSeries(
            "VITA sequence gaps",
            QColor("#f2c94c"),
            "/s",
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceRxValid;
            },
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceVitaGapsPerSecond;
            }),
        buildWaveformSeries(
            "Inferred source blocks",
            QColor("#56ccf2"),
            "/s",
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceRxValid;
            },
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceSourceBlocksPerSecond;
            }),
        buildWaveformSeries(
            "TX VITA sequence gaps",
            QColor("#eb5757"),
            "/s",
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceTxValid;
            },
            [](const NetworkDiagnosticsSample& s) {
                return s.digitalVoiceTxVitaGapsPerSecond;
            })
    };

    // ── Adaptive throttle spans for amber band ───────────────────────────
    QVector<QPair<double,double>> throttleSpans;
    if (m_history) {
        const auto& events = m_history->throttleEvents();
        double spanStart = -1.0;
        for (const auto& ev : events) {
            const double tSec = (ev.timestampMs - cutoffMs) / 1000.0;
            if (ev.active) {
                spanStart = std::clamp(tSec, 0.0, static_cast<double>(rangeSeconds));
            } else if (spanStart >= 0.0) {
                const double tEnd = std::clamp(tSec, 0.0, static_cast<double>(rangeSeconds));
                throttleSpans.push_back({spanStart / rangeSeconds, tEnd / rangeSeconds});
                spanStart = -1.0;
            }
        }
        // Throttle still active at "now" — span extends to right edge
        if (spanStart >= 0.0)
            throttleSpans.push_back({spanStart / rangeSeconds, 1.0});
    }

    // ── fps-cap step-function series ─────────────────────────────────────
    TimeSeriesGraphWidget::Series fpsCapSeries{"FPS cap", QColor(kThrottleAmber), {}, " fps"};
    fpsCapSeries.stepFunction = true;
    if (m_history) {
        for (const NetworkDiagnosticsSample& s : m_history->samples()) {
            if (s.timestampMs < cutoffMs || s.timestampMs > endMs) continue;
            const double x = (s.timestampMs - cutoffMs) / 1000.0;
            fpsCapSeries.points.push_back(QPointF(x, static_cast<double>(s.adaptiveFpsCap)));
        }
    }

    m_overviewLatencyGraph->setSeries(latencySeries, rangeSeconds);
    m_overviewLatencyGraph->setThrottleSpans(throttleSpans);
    m_overviewLossGraph->setSeries({lossSeries.first()}, rangeSeconds);
    m_overviewLossGraph->setThrottleSpans(throttleSpans);
    m_overviewRatesGraph->setSeries({
        buildSeriesWithUnit("RX total", QColor("#00b4d8"), " kbps", [](const NetworkDiagnosticsSample& s) { return s.rxKbps; }),
        buildSeriesWithUnit("TX total", QColor("#f2c94c"), " kbps", [](const NetworkDiagnosticsSample& s) { return s.txKbps; })
    }, rangeSeconds);
    m_overviewRatesGraph->setThrottleSpans(throttleSpans);
    m_overviewAudioGraph->setSeries(audioBufferSeries, rangeSeconds);
    m_overviewAudioGraph->setThrottleSpans(throttleSpans);
    m_latencyGraph->setSeries(latencySeries, rangeSeconds);
    m_latencyGraph->setThrottleSpans(throttleSpans);
    m_ratesGraph->setSeries(rateSeries, rangeSeconds);
    m_ratesGraph->setThrottleSpans(throttleSpans);
    m_lossGraph->setSeries(lossSeries, rangeSeconds);
    m_lossGraph->setThrottleSpans(throttleSpans);
    m_audioGraph->setSeries(audioBufferSeries, rangeSeconds);
    m_audioGraph->setThrottleSpans(throttleSpans);
    m_audioFeedGraph->setSeries(audioFeedSeries, rangeSeconds);
    m_audioFeedGraph->setThrottleSpans(throttleSpans);
    if (m_fpsCapGraph) {
        m_fpsCapGraph->setSeries({fpsCapSeries}, rangeSeconds);
    }
    if (m_digitalVoiceWaveformRateGraph) {
        m_digitalVoiceWaveformRateGraph->setSeries(waveformRateSeries, rangeSeconds);
    }
    if (m_digitalVoiceWaveformErrorGraph) {
        m_digitalVoiceWaveformErrorGraph->setSeries(waveformErrorSeries, rangeSeconds);
    }
}

} // namespace AetherSDR
