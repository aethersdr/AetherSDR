#include "Ax25HfPacketDecodeDialog.h"
#include "ModemReceiveAction.h"
#include <QScopeGuard>
#include <utility>

#include "core/AudioEngine.h"
#include "core/AppSettings.h"
#include "core/DigitalVoiceFeature.h"
#include "core/DaxTxPolicy.h"
#include "core/TxKeyingMarker.h"
#include "core/LogManager.h"
#include "core/MaidenheadLocator.h"
#include "core/ThemeManager.h"
#include "core/aprs/AprsBeacon.h"
#include "models/AprsDigipeaterModel.h"
#include "models/Data2gReceiveModel.h"
#include "core/aprs/AprsMessenger.h"
#include "core/aprs/AprsPacket.h"
#include "core/aprs/AprsSettings.h"
#include "core/aprs/AprsStationList.h"
#include "gui/AprsMessagesDialog.h"
#include "gui/CanonIndicators.h"
#include "gui/CanonScrollBarStyle.h"
#include "gui/DecimalPointValidator.h"
#include "gui/FramelessResizer.h"
#include "gui/AprsRateGraph.h"
#include "gui/AprsSymbolIcons.h"
#include "core/tnc/Ax25.h"
#include "core/tnc/Ax25AudioCapture.h"
#include "core/tnc/Ax25FrameFormatter.h"
#include "core/tnc/HeardList.h"
#include "core/tnc/KissTncServer.h"
#include "core/tnc/AgwpeServer.h"
#include "core/tnc/AgwpeService.h"
#include "core/tnc/Ax25Connection.h" // link snapshots for the automation bridge
#include "core/tnc/TncTerminal.h"
#include "core/pms/PmsMailbox.h"
#include "gui/DStarModemPage.h"
#include "gui/Data2gMonitorPage.h"
#include "gui/HfGatewayPage.h"
#include "gui/DStarAvailabilityGate.h"
#include "gui/TncTerminalWidget.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"
#ifdef HAVE_MQTT
#include "core/MqttClient.h"
#include "core/MqttSettings.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#endif

#include <QAction>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QFont>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHideEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QResizeEvent>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyle>
#include <QTableWidget>
#include <QTimeZone>
#include <QToolButton>
#include <QUrl>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QTimer>
#include <QVector>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>

namespace AetherSDR {

namespace {

constexpr auto kPacketDecoderProfileSetting  = "Ax25PacketDecoderProfile";
constexpr auto kPacketDecoderDebugSetting    = "Ax25PacketDecoderDiagnosticsDebug";
// TNC settings live as nested JSON under "AetherModemKissTnc" — see
// TncSettings class in the header. Legacy flat-key migration in
// TncSettings::migrateLegacy() is run from MainWindow at startup.
constexpr auto kTncSettingsKey   = "AetherModemKissTnc";

// Maximum 250 ms radio-busy retries per head-of-queue frame before we
// abandon it and try the next one. 60 × 250 ms = 15 s — long enough to
// ride out an ATU tune or a long voice transmission, short enough that a
// stuck-PTT radio doesn't permanently jam the queue.
constexpr int kMaxKissTxBusyRetries  = 60;

// Personal Mailbox System (PMS) settings keys.
// TODO(Principle V): migrate these to a nested-JSON blob alongside TncSettings
// before this becomes the established pattern. Filed as a follow-up to issue #3424.
constexpr auto kPmsEnabledSetting = "AetherModemPmsEnabled";
constexpr auto kPmsListenCallSetting = "AetherModemPmsListenCallsign";
constexpr auto kPmsAliasCallSetting = "AetherModemPmsAliasCallsign";
constexpr auto kPmsWelcomeSetting = "AetherModemPmsWelcome";
constexpr auto kPmsBeaconEnabledSetting = "AetherModemPmsBeaconEnabled";
constexpr auto kPmsBeaconTextSetting = "AetherModemPmsBeaconText";

// TNC Terminal settings live as ONE nested-JSON object under this key — see
// TerminalSettings in the header (Principle V). The seven legacy flat keys it
// replaced are read once by TerminalSettings::migrateLegacy() and then unused.
constexpr auto kTerminalSettingsKey = "AetherModemTerminal";

// 0 = Auto: derive T1 and paclen from the modem profile via Ax25LinkTiming.h.
// Auto is the default because the previous fixed values (T1 6 s, paclen 128)
// were sized for 1200-baud VHF and are physically impossible at 300 baud — T1
// expired before the frame it was timing had finished transmitting. A non-zero
// value is an explicit operator override and is honoured as-is, except when it
// is below the modelled round trip for the active profile (see
// overrideImpossibleT1ForProfile). See docs/HFMODEM.md §1.
static_assert(TerminalSettings::kDefaultMaxTries == ax25::kAx25DefaultRetries);
constexpr int kTerminalAutoTiming = 0;

constexpr int kAudioCaptureSeconds = 180;
constexpr int kTxDaxSettleMs = 150;
constexpr int kTxLeadMs = 200;
constexpr int kIcomPttConfirmTimeoutMs = 2000;
constexpr int kTxChunkMs = 20;
// TX jitter buffer: how far ahead of real time we keep the radio's TX FIFO.
// The pacer runs on the GUI thread, which jitters under RX-decode / diagnostics
// / render load (measured stalls of 40-55 ms). Front-loading this much audio
// and then catch-up pacing keeps the FIFO from underrunning during those
// stalls. Must comfortably exceed the worst pacer gap, and stay within the
// radio's DAX TX buffer depth. Raise if clipping persists; lower if the FIFO
// overflows.
constexpr int kTxLeadBufferMs = 120;
// How long a transmit may wait for a DAX TX stream before giving up. Generous
// against a slow Flex `stream create` round trip, short enough that a backend
// which silently drops the command does not strand the TX queue.
constexpr int kTxStreamWaitTimeoutMs = 5000;

// The style guide's canon vocabulary (RFC #6226), as Network Diagnostics uses
// it: everything is transparent over CanonWindow's ground except the surfaces
// that hold content, which sit on canon raised / nested / control. Selection
// and focus are canon cyan; status keeps its green / amber / red meaning.
constexpr const char* kAetherModemStyle = R"(
QWidget {
    color: {{color.canon.inkSoft}};
    background: transparent;
    font-size: 14px;
}
QLabel {
    background: transparent;
}
QMenu {
    background: {{color.canon.raised}};
}
QFrame#TabsFrame,
QFrame#ControlsFrame,
QFrame#LogFrame,
QFrame#ActionFrame,
QFrame#StatusFrame {
    background: {{color.canon.raised}};
    border: 1px solid {{color.canon.line}};
    border-radius: 7px;
}
QFrame#TabCell {
    background: transparent;
    border-right: 1px solid {{color.canon.line}};
}
QFrame#ControlCell {
    background: transparent;
    border-right: 1px solid {{color.canon.line}};
}
QLabel#SectionLabel {
    background: transparent;
    color: {{color.canon.muted}};
    font-size: 11px;
    font-weight: 700;
}
QLabel#StatusValue {
    background: transparent;
    color: {{color.canon.ink}};
    font-size: 14px;
    font-weight: 600;
}
QLabel#StatusDot {
    background: {{color.accent.success}};
    border-radius: 6px;
    min-width: 12px;
    max-width: 12px;
    min-height: 12px;
    max-height: 12px;
}
QRadioButton,
QCheckBox {
    background: transparent;
    color: {{color.canon.inkSoft}};
    spacing: 9px;
}
QPushButton {
    color: {{color.canon.keyInk|color.canon.cyan}};
    background: {{color.canon.key|color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 7px;
    padding: 10px 18px;
    font-weight: 600;
}
QPushButton:hover {
    background: {{color.canon.key|color.canon.nested}};
    color: {{color.canon.aqua}};
}
QPushButton:focus {
    border-color: {{color.canon.aqua}};
}
QPushButton:disabled {
    color: {{color.canon.muted}};
    border-color: {{color.canon.line}};
    background: transparent;
}
QPushButton#TabButton {
    color: {{color.canon.inkSoft}};
    border-radius: 5px;
    border: 1px solid transparent;
    background: transparent;
    min-height: 20px;
    padding: 4px 12px;
    font-size: 13px;
}
QPushButton#TabButton:hover {
    color: {{color.canon.ink}};
    background: {{color.canon.key|color.canon.control}};
}
QPushButton#TabButton:checked {
    color: {{color.canon.keyOnInk|color.canon.aqua}};
    border-color: {{color.canon.cyan}};
    background: {{color.canon.keyOn|color.canon.nested}};
}
QPushButton#TabButton:disabled {
    color: {{color.canon.muted}};
}
QComboBox {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 5px;
    padding: 6px 28px 6px 10px;
}
QComboBox:focus {
    border-color: {{color.canon.aqua}};
}
QComboBox QAbstractItemView {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.lineHi}};
    selection-background-color: {{color.canon.cyan}};
    selection-color: {{color.canon.onAccent}};
}
QLineEdit {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 7px;
    padding: 10px 12px;
    selection-background-color: {{color.canon.cyan}};
    selection-color: {{color.canon.onAccent}};
    font-family: "SF Mono", "Menlo", "Consolas", monospace;
    font-size: 13px;
}
QLineEdit:focus {
    border-color: {{color.canon.aqua}};
}
QTextEdit {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.nested}};
    border: none;
    selection-background-color: {{color.canon.cyan}};
    selection-color: {{color.canon.onAccent}};
    font-family: "SF Mono", "Menlo", "Consolas", monospace;
    font-size: 13px;
}
QLabel#ExperimentalBanner {
    background: {{color.background.warning}};
    color: {{color.accent.warning}};
    border: 1px solid {{color.accent.warning}};
    border-radius: 6px;
    padding: 8px 12px;
    font-size: 13px;
}
QFrame#TerminalCard {
    background: {{color.terminal.background}};
    border: 1px solid {{color.canon.line}};
    border-radius: 8px;
}
QFrame#TerminalCard[focused="true"] {
    border: 1px solid {{color.canon.cyan}};
}
QFrame#TerminalHeader {
    background: {{color.canon.raised}};
    border: none;
    border-bottom: 1px solid {{color.canon.line}};
    border-top-left-radius: 7px;
    border-top-right-radius: 7px;
}
QFrame#TerminalFooter {
    background: {{color.canon.raised}};
    border: none;
    border-top: 1px solid {{color.canon.line}};
    border-bottom-left-radius: 7px;
    border-bottom-right-radius: 7px;
}
QFrame#TerminalModePill {
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 5px;
}
QLabel#TerminalModeText {
    color: {{color.canon.cyan}};
    font-size: 11px;
    font-weight: 700;
}
QLabel#TerminalMyCallValue {
    color: {{color.canon.ink}};
    font-family: "SF Mono", "Menlo", "Consolas", monospace;
    font-size: 12px;
    font-weight: 600;
}
QLabel#TerminalConnValue {
    color: {{color.canon.muted}};
    font-size: 12px;
    font-weight: 600;
}
QLabel#TerminalTelemetry {
    color: {{color.canon.muted}};
    font-family: "SF Mono", "Menlo", "Consolas", monospace;
    font-size: 11px;
}
QLabel#TerminalFooterHint {
    color: {{color.canon.muted}};
    font-size: 11px;
}
QPushButton#TerminalPill {
    color: {{color.canon.keyInk|color.canon.muted}};
    background: {{color.canon.key|color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 5px;
    padding: 2px 8px;
    min-height: 20px;
    font-size: 11px;
    font-weight: 700;
}
QPushButton#TerminalPill:hover {
    color: {{color.canon.ink}};
    border-color: {{color.canon.lineHi}};
}
QPushButton#TerminalPill:checked {
    color: {{color.canon.keyOnInk|color.canon.aqua}};
    background: {{color.canon.keyOn|color.canon.control}};
    border-color: {{color.canon.cyan}};
}
QPushButton#TerminalHelpPill {
    color: {{color.canon.keyInk|color.canon.muted}};
    background: {{color.canon.key|color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 11px;
    padding: 0px;
    min-width: 22px;
    max-width: 22px;
    min-height: 22px;
    max-height: 22px;
    font-size: 11px;
    font-weight: 700;
}
QPushButton#TerminalHelpPill:hover {
    color: {{color.canon.aqua}};
    border-color: {{color.canon.cyan}};
}
QTableWidget {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.nested}};
    alternate-background-color: {{color.canon.raised}};
    border: none;
    gridline-color: {{color.canon.line}};
    font-family: "SF Mono", "Menlo", "Consolas", monospace;
    font-size: 13px;
    selection-background-color: {{color.canon.control}};
    selection-color: {{color.canon.ink}};
}
QTableWidget::item {
    padding: 2px 10px;
}
QHeaderView::section {
    color: {{color.canon.muted}};
    background: {{color.canon.raised}};
    border: none;
    border-bottom: 1px solid {{color.canon.line}};
    padding: 5px 8px;
    font-size: 11px;
    font-weight: 700;
}
QTableCornerButton::section {
    background: {{color.canon.raised}};
    border: none;
}
QSpinBox {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 5px;
    padding: 6px 8px;
}
QSpinBox:focus {
    border-color: {{color.canon.aqua}};
}
QPushButton#EnvelopeButton[hasUnread="true"] {
    color: {{color.canon.aqua}};
    border-color: {{color.canon.cyan}};
}
)";

// A theme colour as a "#rrggbb" string for the log's rich text, which a
// stylesheet token cannot reach; resolved through the window's canon scope.
QString themeHex(const QWidget* w, const QString& token)
{
    return ThemeManager::instance().color(w, token).name();
}

// One log line: the time, a kind tag, then an optional route and the text.
// Every argument except the colours is plain text and is escaped here.
QString logLineHtml(const QWidget* w, const QString& time, const QString& kind,
                    const QString& kindToken, const QString& route, const QString& text)
{
    const auto span = [w](const QString& token, const QString& body) {
        return QStringLiteral("<span style=\"color:%1;\">%2</span>")
            .arg(themeHex(w, token), body.toHtmlEscaped());
    };
    const QString gap = QStringLiteral("&nbsp;&nbsp;");
    QString html = span(QStringLiteral("color.canon.muted"), time) + gap
        + span(kindToken, kind) + gap;
    if (!route.isEmpty())
        html += span(QStringLiteral("color.canon.ink"), route + QLatin1Char(':')) + gap;
    return html + span(QStringLiteral("color.canon.inkSoft"), text);
}

QString profileSettingsValue(Ax25ModemProfile profile)
{
    switch (profile) {
    case Ax25ModemProfile::Hf300:
        return QStringLiteral("Hf300");
    case Ax25ModemProfile::Vhf1200:
        return QStringLiteral("Vhf1200");
    }
    return QStringLiteral("Hf300");
}

Ax25ModemProfile profileFromSettingsValue(const QString& value)
{
    if (value == QStringLiteral("Vhf1200"))
        return Ax25ModemProfile::Vhf1200;
    return Ax25ModemProfile::Hf300;
}

QLabel* sectionLabel(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    label->setObjectName(QStringLiteral("SectionLabel"));
    return label;
}

QFrame* panel(const QString& objectName, QWidget* parent)
{
    auto* frame = new QFrame(parent);
    frame->setObjectName(objectName);
    frame->setAttribute(Qt::WA_StyledBackground, true);
    return frame;
}

QPushButton* tabButton(const QString& text, bool active, QWidget* parent)
{
    auto* button = new QPushButton(text, parent);
    button->setObjectName(QStringLiteral("TabButton"));
    button->setCheckable(true);
    button->setChecked(active);
    button->setEnabled(active);
    button->setFlat(true);
    button->setMinimumWidth(0);
    button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    return button;
}

QFrame* statusPanel(const QString& title, QLabel** dot, QLabel** value, QWidget* parent)
{
    auto* frame = panel(QStringLiteral("StatusFrame"), parent);
    auto* layout = new QVBoxLayout(frame);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(10);
    layout->addWidget(sectionLabel(title, frame));

    auto* row = new QHBoxLayout;
    row->setSpacing(10);
    if (dot) {
        *dot = new QLabel(frame);
        (*dot)->setObjectName(QStringLiteral("StatusDot"));
        row->addWidget(*dot);
    }
    if (value) {
        *value = new QLabel(frame);
        (*value)->setObjectName(QStringLiteral("StatusValue"));
        row->addWidget(*value);
    }
    row->addStretch(1);
    layout->addLayout(row);
    return frame;
}

QString utcClock()
{
    return QDateTime::currentDateTimeUtc().toString(QStringLiteral("HH:mm:ss"));
}

} // namespace

// ─────────────────────────────────────────────────────────────────────────
// TncSettings — nested-JSON persistence (Constitution Principle V).
// ─────────────────────────────────────────────────────────────────────────

QJsonObject TncSettings::readObj()
{
    const QString json =
        AppSettings::instance().value(kTncSettingsKey, QString{}).toString();
    if (json.isEmpty()) return {};
    return QJsonDocument::fromJson(json.toUtf8()).object();
}

void TncSettings::write(const QJsonObject& o)
{
    auto& s = AppSettings::instance();
    s.setValue(kTncSettingsKey,
               QString::fromUtf8(
                   QJsonDocument(o).toJson(QJsonDocument::Compact)));
    s.save();
}

void TncSettings::setEnabled(bool on)
{
    QJsonObject o = readObj();
    o["enabled"] = on ? QStringLiteral("True") : QStringLiteral("False");
    write(o);
}

void TncSettings::setStartOnStartup(bool on)
{
    QJsonObject o = readObj();
    o["startOnStartup"] = on ? QStringLiteral("True") : QStringLiteral("False");
    write(o);
}

void TncSettings::setPort(int p)
{
    if (p < kMinPort || p > kMaxPort) p = kDefaultPort;
    QJsonObject o = readObj();
    o["port"] = QString::number(p);
    write(o);
}

// ---------------------------------------------------------------------------
// TerminalSettings — the terminal's configuration as one nested object
// ---------------------------------------------------------------------------

TerminalSettings TerminalSettings::load()
{
    const QString json =
        AppSettings::instance().value(kTerminalSettingsKey, QString{}).toString();
    const QJsonObject o = json.isEmpty()
        ? QJsonObject{}
        : QJsonDocument::fromJson(json.toUtf8()).object();

    TerminalSettings s;
    s.myCall = o.value("myCall").toString(QString{});
    s.lastCall = o.value("lastCall").toString(QString{});
    s.retrySecs = o.value("retrySecs").toString(QString::number(kAuto)).toInt();
    s.maxTries = o.value("maxTries").toString(QString::number(kDefaultMaxTries)).toInt();
    s.paclen = o.value("paclen").toString(QString::number(kAuto)).toInt();
    s.txTailMs = o.value("txTailMs").toString(QString::number(kDefaultTxTailMs)).toInt();
    s.txPreambleFlags = o.value("txPreambleFlags").toString(QString::number(kAuto)).toInt();
    s.logEnabled = o.value("logEnabled").toString(QStringLiteral("False"))
        == QLatin1String("True");
    s.monitorEnabled = o.value("monitorEnabled").toString(QStringLiteral("False"))
        == QLatin1String("True");
    s.ansiEnabled = o.value("ansiEnabled").toString(QStringLiteral("True"))
        != QLatin1String("False");
    s.charset = o.value("charset").toString(QStringLiteral("CP437"));
    return s;
}

void TerminalSettings::save() const
{
    QJsonObject o;
    o["myCall"] = myCall;
    o["lastCall"] = lastCall;
    o["retrySecs"] = QString::number(retrySecs);
    o["maxTries"] = QString::number(maxTries);
    o["paclen"] = QString::number(paclen);
    o["txTailMs"] = QString::number(txTailMs);
    o["txPreambleFlags"] = QString::number(txPreambleFlags);
    o["logEnabled"] = logEnabled ? QStringLiteral("True") : QStringLiteral("False");
    o["monitorEnabled"] = monitorEnabled ? QStringLiteral("True") : QStringLiteral("False");
    o["ansiEnabled"] = ansiEnabled ? QStringLiteral("True") : QStringLiteral("False");
    o["charset"] = charset.isEmpty() ? QStringLiteral("CP437") : charset;

    auto& app = AppSettings::instance();
    app.setValue(kTerminalSettingsKey,
                 QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
    app.save();
}

void TerminalSettings::migrateLegacy()
{
    auto& app = AppSettings::instance();
    if (app.contains(kTerminalSettingsKey))
        return; // already migrated

    // Read the legacy flat keys with the defaults the old code used. Note
    // retrySecs and paclen migrate their OLD defaults (6 s / 128) rather than
    // the new Auto: a stored value is an operator's value and is carried across
    // as-is. A fresh profile has no flat keys at all and simply lands on the
    // struct's Auto defaults, which is where we want new installs.
    TerminalSettings s;
    s.myCall = app.value("AetherModemTerminalMyCall", QString{}).toString();
    s.lastCall = app.value("AetherModemTerminalLastCall", QString{}).toString();
    s.retrySecs = app.value("AetherModemTerminalRetrySecs",
                            QString::number(kAuto)).toString().toInt();
    s.maxTries = app.value("AetherModemTerminalMaxTries",
                           QString::number(kDefaultMaxTries)).toString().toInt();
    s.paclen = app.value("AetherModemTerminalPaclen",
                         QString::number(kAuto)).toString().toInt();
    s.txTailMs = app.value("AetherModemTerminalTxTailMs",
                           QString::number(kDefaultTxTailMs)).toString().toInt();
    s.logEnabled = app.value("AetherModemTerminalLogEnabled",
                             QStringLiteral("False")).toString() == QLatin1String("True");
    // txPreambleFlags has no legacy key — it is new with the nested blob.
    s.save();

    // The legacy flat keys are left in place, exactly as TncSettings::
    // migrateLegacy() does: AppSettings is XML and a future cleanup PR can drop
    // them once no other reader touches them. The nested object is authoritative.
}

void TncSettings::migrateLegacy()
{
    auto& s = AppSettings::instance();
    if (s.contains(kTncSettingsKey)) return;  // already migrated

    // Read the three legacy flat keys with the same defaults the old code used.
    const QString enabledStr        = s.value("AetherModemKissTncEnabled",        "False").toString();
    const QString startOnStartupStr = s.value("AetherModemKissTncStartOnStartup", "False").toString();
    const int     portInt           = s.value("AetherModemKissTncPort",
                                              QString::number(kDefaultPort)).toString().toInt();

    QJsonObject o;
    o["enabled"]        = enabledStr;
    o["startOnStartup"] = startOnStartupStr;
    o["port"]           = QString::number(
        (portInt >= kMinPort && portInt <= kMaxPort) ? portInt : kDefaultPort);
    write(o);

    // The legacy flat keys are left in place — AppSettings is XML and
    // a future cleanup PR can drop them once we know no other reader
    // still touches them. The nested blob is now authoritative.
}

class PacketActivityWidget final : public QWidget {
public:
    // An EKG-style sweep trace, in the spirit of a hospital heart monitor:
    // a cursor sweeps continuously across the strip and every decoded frame
    // draws a sharp QRS-like spike in green. HDLC candidates that failed the
    // FCS draw smaller amber bumps, and an open receive gate (signal above
    // squelch) lifts and slightly agitates the baseline. The trail fades with
    // age, so the strip reads as "the last few seconds of the channel" — at
    // typical APRS rates of 1-3 packets/s each packet is an individually
    // countable heartbeat, where the old per-second bar graph mushed them
    // into near-identical columns.
    explicit PacketActivityWidget(QWidget* parent = nullptr)
        : QWidget(parent)
    {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setCursor(Qt::PointingHandCursor);
        updateToolTip();
        m_sweep.setInterval(kFrameMs);
        connect(&m_sweep, &QTimer::timeout, this, [this] { advanceSweep(); });
        resizeBuffers(220);
    }

    void setDebugEnabled(bool enabled)
    {
        if (m_debugEnabled == enabled)
            return;
        m_debugEnabled = enabled;
        updateToolTip();
        update();
    }

    void setClickHandler(std::function<void()> handler)
    {
        m_clickHandler = std::move(handler);
    }

    // One accepted (FCS-good) frame: queue a QRS complex for the pen to draw
    // as the cursor sweeps over the next ~quarter second.
    void recordFrame()
    {
        // P bump, Q dip, tall R, S undershoot, T recovery.
        static constexpr float kQrs[] = {
            0.10f, 0.16f, 0.10f, -0.10f, 0.55f, 1.00f, 0.45f,
            -0.30f, -0.12f, 0.08f, 0.20f, 0.16f, 0.06f,
        };
        enqueue(kQrs, int(sizeof(kQrs) / sizeof(kQrs[0])), SampleKind::Decode);
        wake();
    }

    // Once-per-second channel health from the decoder diagnostics.
    void tick(int hdlcCandidates, int acceptedFrames, bool receiveGateOpen)
    {
        m_gateOpen = receiveGateOpen;
        m_lastTick.restart();
        // Accepted frames already spiked via recordFrame(); what's left here
        // is candidates that never passed the FCS — the "almost" bumps.
        static constexpr float kBump[] = { 0.12f, 0.30f, 0.45f, 0.30f, 0.12f };
        const int failed = qMin(3, qMax(0, hdlcCandidates - acceptedFrames));
        for (int i = 0; i < failed; ++i)
            enqueue(kBump, int(sizeof(kBump) / sizeof(kBump[0])), SampleKind::Candidate);
        wake();
    }

    void reset()
    {
        m_pending.clear();
        std::fill(m_values.begin(), m_values.end(), 0.0f);
        std::fill(m_kinds.begin(), m_kinds.end(), quint8(SampleKind::Idle));
        m_cursor = 0;
        update();
    }

protected:
    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton && m_clickHandler) {
            m_clickHandler();
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

    void resizeEvent(QResizeEvent* event) override
    {
        QWidget::resizeEvent(event);
        resizeBuffers(width());
    }

    void hideEvent(QHideEvent* event) override
    {
        m_sweep.stop();
        QWidget::hideEvent(event);
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        const QRectF frame = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);

        // Scope bed: near-black panel with a faint phosphor baseline.
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(QPen(QColor(0x23, 0x32, 0x46), 1));
        painter.setBrush(QColor(0x03, 0x08, 0x0e));
        painter.drawRoundedRect(frame, 4, 4);

        const int n = m_values.size();
        if (n < 8)
            return;
        const float base = height() - 6.0f;
        const float usable = height() - 10.0f;
        auto yFor = [&](float v) {
            return qBound(2.0f, base - v * usable, float(height() - 2));
        };

        painter.setClipRect(frame);
        // The trace, oldest-to-newest behind the cursor, alpha fading with
        // age like phosphor afterglow. A short blank gap rides ahead of the
        // cursor, as on a real monitor.
        constexpr int kGapPx = 12;
        for (int age = n - kGapPx; age >= 1; --age) {
            const int i1 = (m_cursor - age + 1 + n) % n;
            const int i0 = (i1 - 1 + n) % n;
            const float fade = 1.0f - float(age) / float(n);
            const int alpha = int(40 + 215 * fade * fade);
            QColor color;
            switch (SampleKind(m_kinds[i1])) {
            case SampleKind::Decode:    color = QColor(0x80, 0xed, 0x91); break;
            case SampleKind::Candidate: color = QColor(0xd2, 0xa4, 0x48); break;
            case SampleKind::Idle:
            default:
                color = m_gateOpen ? QColor(0x4d, 0x86, 0xa8)
                                   : QColor(0x35, 0x4a, 0x63);
                break;
            }
            color.setAlpha(alpha);
            painter.setPen(QPen(color, SampleKind(m_kinds[i1]) == SampleKind::Idle
                                    ? 1.0 : 1.6));
            painter.drawLine(QPointF(i0, yFor(m_values[i0])),
                             QPointF(i1, yFor(m_values[i1])));
        }

        // Cursor head: a bright dot with a soft glow.
        const QPointF head(m_cursor, yFor(m_values[m_cursor]));
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0x80, 0xed, 0x91, 70));
        painter.drawEllipse(head, 4.0, 4.0);
        painter.setBrush(QColor(0xd6, 0xff, 0xdd));
        painter.drawEllipse(head, 1.6, 1.6);
        painter.setClipping(false);

        if (m_debugEnabled) {
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(QColor(210, 164, 72), 1));
            painter.drawRoundedRect(frame, 4, 4);
        }
    }

private:
    enum class SampleKind : quint8 { Idle = 0, Candidate = 1, Decode = 2 };

    static constexpr int kFrameMs = 33;     // ~30 fps sweep animation
    static constexpr int kPxPerFrame = 2;   // ~60 px/s; a 220 px strip ≈ 3.6 s

    void resizeBuffers(int w)
    {
        const int n = qBound(60, w, 2000);
        if (n == m_values.size())
            return;
        m_values = QVector<float>(n, 0.0f);
        m_kinds = QVector<quint8>(n, quint8(SampleKind::Idle));
        m_cursor = qMin(m_cursor, n - 1);
    }

    void enqueue(const float* shape, int count, SampleKind kind)
    {
        // Bound the backlog so a burst can't lag the pen seconds behind
        // real time; newest data wins, matching the TX queue philosophy.
        if (m_pending.size() > 96)
            m_pending.clear();
        for (int i = 0; i < count; ++i)
            m_pending.append({ shape[i], quint8(kind) });
    }

    void wake()
    {
        if (!m_sweep.isActive() && isVisible())
            m_sweep.start();
    }

    void advanceSweep()
    {
        const int n = m_values.size();
        if (n <= 0)
            return;
        for (int step = 0; step < kPxPerFrame; ++step) {
            m_cursor = (m_cursor + 1) % n;
            if (!m_pending.isEmpty()) {
                const PendingSample s = m_pending.takeFirst();
                m_values[m_cursor] = s.value;
                m_kinds[m_cursor] = s.kind;
            } else {
                // Idle pen: flat when squelched, a restless 1-2 px shimmer
                // while the receive gate is open ("there is RF here").
                const float wiggle = m_gateOpen
                    ? 0.05f + 0.04f * float((m_cursor * 7) % 3)
                    : 0.0f;
                m_values[m_cursor] = wiggle;
                m_kinds[m_cursor] = quint8(SampleKind::Idle);
            }
        }
        // Freeze the trace (and stop repainting) once the modem stops
        // delivering diagnostics and the backlog has drained.
        if (m_pending.isEmpty() && m_lastTick.isValid()
            && m_lastTick.elapsed() > 3000)
            m_sweep.stop();
        update();
    }

    void updateToolTip()
    {
        setToolTip(m_debugEnabled
            ? QStringLiteral("Packet activity debug is on: raw decode log, AX.25 TX "
                             "row and diagnostics are shown. Click to turn it off.")
            : QStringLiteral("Each green heartbeat is a decoded packet; amber bumps "
                             "are frames that failed the FCS. Click to show the raw "
                             "decode log, AX.25 TX row and diagnostics."));
    }

    struct PendingSample {
        float value;
        quint8 kind;
    };

    QVector<float> m_values;
    QVector<quint8> m_kinds;
    QList<PendingSample> m_pending;
    QTimer m_sweep;
    QElapsedTimer m_lastTick;
    int m_cursor{0};
    bool m_gateOpen{false};
    bool m_debugEnabled{false};
    std::function<void()> m_clickHandler;
};

Ax25HfPacketDecodeDialog::Ax25HfPacketDecodeDialog(AudioEngine* audio,
                                                   RadioModel* radio,
                                                   SliceModel* initialSlice,
                                                   QWidget* parent)
    : CanonWindow(QStringLiteral("AetherModem"), parent, Kind::Workspace)
    , m_audio(audio)
    , m_radio(radio)
{
    theme::setContainer(this, QStringLiteral("canon/aetherModem"));
    // Size and position persist under the key it used as a PersistentDialog,
    // so saved geometry carries over; it resizes from every edge.
    setGeometryKey(QStringLiteral("Ax25HfPacketDecodeDialogGeometry"));
    // 680 was the content's minimum under a title bar; the canon header in
    // its place is about 40 px taller.
    setMinimumSize(1080, 720);
    FramelessResizer::install(this);

    if (m_radio) {
        m_receive = std::make_unique<Ax25ReceiveModel>(*m_radio);
    }
    m_kissServer = new KissTncServer(this);
    m_agwpe = new AgwpeService(this);
    // Same per-client producer the native KISS TNC mints; the arm gates it.
    m_agwpe->setTxControllerFactory([radio = QPointer<RadioModel>(m_radio)] {
        return radio ? std::make_shared<TxController>(radio, TransmitModel::PttSource::Dax)
                     : std::shared_ptr<TxController>{};
    });
    // The host keys only while the attached slice is already the TX slice;
    // the TX path would otherwise move the TX slice to it unannounced.
    m_agwpe->setTxSliceProvider([this] {
        AgwpeTxSlice s;
        if (SliceModel* slice = m_attachedSlice) {
            s.attached = true;
            s.isTxSlice = slice->isTxSlice();
            s.letter = slice->letter();
            s.frequencyMhz = slice->frequency();
            s.mode = slice->mode();
            s.xitHz = slice->xitOn() ? slice->xitFreq() : 0;
        }
        s.baud = m_shimConfig.baud;
        return s;
    });
    // The Terminal and the Mailbox share this modem and slice with the AGWPE
    // host (RFC #7715 ruling, condition 2): while either has a session, the
    // host's connects are refused before any setup.
    m_agwpe->setOtherSessionCheck([this]() -> QString {
        if (m_terminal && m_terminal->isConnecting())
            return QStringLiteral("the Terminal is connecting");
        // Anything but Disconnected, as for the Mailbox below: a link still
        // retrying its DISC must not have the baud and mode changed under it.
        if (m_terminal && m_terminal->link()) {
            switch (m_terminal->link()->state()) {
            case Ax25Connection::State::Disconnected:
                break;
            case Ax25Connection::State::Disconnecting:
                return QStringLiteral("the Terminal is disconnecting");
            default:
                return QStringLiteral("the Terminal has a session");
            }
        }
        if (m_pms && m_pms->link()
            && m_pms->link()->state() != Ax25Connection::State::Disconnected) {
            return QStringLiteral("the Mailbox has a session with %1")
                .arg(m_pms->link()->remoteAddress().toString());
        }
        return {};
    });
    // One responder per callsign (condition 4): a callsign the Mailbox answers,
    // or the Terminal while CONOK is on, is not answered for the AGWPE host.
    m_agwpe->setInboundOwner([this](const ax25::Address& call) -> QString {
        if (m_pms && m_pms->answersTo(call))
            return QStringLiteral("the Mailbox");
        if (m_terminal && m_terminal->isConokEnabled()
            && m_terminal->myCall().compare(call.toString(), Qt::CaseInsensitive) == 0) {
            return QStringLiteral("the Terminal (CONOK is on)");
        }
        return {};
    });
    configureTncAuthority(true);
    m_heard = new HeardList(this);
    m_terminal = new TncTerminal(this);
    m_pms = new PmsMailbox(this);
    m_aprsStations = new AprsStationList(this);
    m_aprsMessenger = new AprsMessenger(this);
    m_aprsBeacon = new AprsBeacon(this);
    m_digi = m_radio ? m_radio->aprsDigipeater() : new AprsDigipeaterModel(this);
    m_digi->setEnabled(false);
    dropAllQueuedTx();
    connect(m_digi, &AprsDigipeaterModel::queued, this,
            &Ax25HfPacketDecodeDialog::maybeStartNextKissTx, Qt::QueuedConnection);
    connect(m_digi, &AprsDigipeaterModel::discarded, this,
            &Ax25HfPacketDecodeDialog::notifyLinksTxDropped);
    connect(m_digi, &AprsDigipeaterModel::disarmed, this, [this] {
        (void)setTxProgram(TxProgram::Digi, false);
        if (m_digiEnable) {
            const QSignalBlocker blocker(m_digiEnable);
            m_digiEnable->setChecked(false);
        }
        if (m_digiBeaconNow) { m_digiBeaconNow->setEnabled(false); }
        if (m_txFromDigi && (m_txActive || m_txPendingStream)) {
            finishTransmit(true, QStringLiteral("fill-in disabled"), true);
        }
        refreshDigiStatus();
    });
    connect(m_digi, &AprsDigipeaterModel::heard, this,
            [this](const QString& source, const QString& line) {
        if (m_digiHeardGraph) { m_digiHeardGraph->recordEvent(); }
        m_digiUniqueSources.insert(source);
        appendDigiLog(QStringLiteral("RX"), line);
    });
    connect(m_digi, &AprsDigipeaterModel::repeated, this, [this](const QString& line) {
        appendDigiLog(QStringLiteral("DIGI"), line);
        m_digiLastRepeatUtc = QDateTime::currentDateTimeUtc();
        if (m_digiRepeatGraph) { m_digiRepeatGraph->recordEvent(); }
        refreshDigiStatus();
    });
    connect(m_digi, &AprsDigipeaterModel::dropped, this, [this] {
        if (m_digiDropGraph) { m_digiDropGraph->recordEvent(); }
        refreshDigiStatus();
    });

    // The TNC store lives next to the app settings (heard log + session logs).
    const QString tncDir =
        QFileInfo(AppSettings::instance().filePath()).absolutePath()
        + QStringLiteral("/tnc");
    m_heard->setPersistencePath(tncDir + QStringLiteral("/heard.json"));
    m_aprsStations->setPersistencePath(tncDir + QStringLiteral("/aprs-stations.json"));
    m_aprsMessenger->setPersistencePath(tncDir + QStringLiteral("/aprs-messages.json"));
    m_terminal->setHeardList(m_heard);
    m_terminal->setLogDirectory(tncDir + QStringLiteral("/logs"));
    m_heartbeatTimer = new QTimer(this);
    m_heartbeatTimer->setInterval(1000);
    // Free-running (not gated on the modem): updateHeartbeat() also ticks the
    // APRS station-table ages, which must stay honest while the modem is off.
    // The modem-health portion of the heartbeat early-outs when disabled.
    m_heartbeatTimer->start();
    m_txPaceTimer = new QTimer(this);
    m_txPaceTimer->setInterval(kTxChunkMs);
    applyCanonSheet(bodyWidget(), [] {
        return QString::fromLatin1(kAetherModemStyle) + canonScrollBarRules() + canonIndicatorRules();
    });

    auto* root = new QVBoxLayout(bodyWidget());
    root->setContentsMargins(14, 12, 14, 14);
    root->setSpacing(10);
    root->addWidget(makeCanonHeader(QStringLiteral("AetherModem")));

    auto* tabsFrame = panel(QStringLiteral("TabsFrame"), bodyWidget());
    auto* tabs = new QHBoxLayout(tabsFrame);
    tabs->setContentsMargins(0, 0, 0, 0);
    tabs->setSpacing(0);
    m_ax25Tab = tabButton(QStringLiteral("APRS"), true, tabsFrame);
    m_digiTab = tabButton(QStringLiteral("Digipeater"), false, tabsFrame);
    m_kissTab = tabButton(QStringLiteral("KISS TNC"), false, tabsFrame);
    m_terminalTab = tabButton(QStringLiteral("Terminal"), false, tabsFrame);
    m_mailboxTab = tabButton(QStringLiteral("Mailbox"), false, tabsFrame);
    m_dstarTab = tabButton(QStringLiteral("D-STAR"), false, tabsFrame);
    m_ax25Tab->setEnabled(true);
    m_digiTab->setEnabled(true);
    m_kissTab->setEnabled(true);
    m_terminalTab->setEnabled(true);
    m_mailboxTab->setEnabled(true);
    m_dstarTab->setEnabled(true);
    // Never advertise the tab in a build without the decoder.
    if (Data2gReceiveModel::available()) {
        m_data2gTab = tabButton(QStringLiteral("HF Data"), false, tabsFrame);
        m_data2gTab->setEnabled(true);
    }
    m_gatewayTab = tabButton(QStringLiteral("HF Gateway"), false, tabsFrame);
    m_gatewayTab->setEnabled(true);
    auto* tabGroup = new QButtonGroup(this);
    tabGroup->setExclusive(true);
    tabGroup->addButton(m_ax25Tab, 0);
    tabGroup->addButton(m_digiTab, 1);
    tabGroup->addButton(m_kissTab, 2);
    tabGroup->addButton(m_terminalTab, 3);
    tabGroup->addButton(m_mailboxTab, 4);
    tabGroup->addButton(m_dstarTab, 5);
    if (m_data2gTab) { tabGroup->addButton(m_data2gTab, 6); }
    tabs->addWidget(m_ax25Tab, 1);
    tabs->addWidget(m_digiTab, 1);
    tabs->addWidget(m_kissTab, 1);
    tabs->addWidget(m_terminalTab, 1);
    tabs->addWidget(m_mailboxTab, 1);
    tabs->addWidget(m_dstarTab, 1);
    if (m_data2gTab) { tabs->addWidget(m_data2gTab, 1); }
    tabs->addWidget(m_gatewayTab, 1);
    root->addWidget(tabsFrame);

    m_tabStack = new QStackedWidget(bodyWidget());
    root->addWidget(m_tabStack);
    connect(tabGroup, &QButtonGroup::idClicked, m_tabStack, &QStackedWidget::setCurrentIndex);
    connect(m_tabStack, &QStackedWidget::currentChanged,
            this, &Ax25HfPacketDecodeDialog::updateTabChrome);

    // APRS page: modem config, beacon/messaging controls, and the station
    // table. The raw decode log and status row below the stack are shared by
    // all tabs.
    auto* ax25Page = new QWidget(m_tabStack);
    m_aprsPage = ax25Page;
    auto* ax25PageLayout = new QVBoxLayout(ax25Page);
    ax25PageLayout->setContentsMargins(0, 0, 0, 0);
    ax25PageLayout->setSpacing(10);
    m_tabStack->addWidget(ax25Page);

    auto* controlsFrame = panel(QStringLiteral("ControlsFrame"), ax25Page);
    auto* controls = new QHBoxLayout(controlsFrame);
    controls->setContentsMargins(16, 10, 16, 10);
    controls->setSpacing(20);

    auto* baudCell = panel(QStringLiteral("ControlCell"), controlsFrame);
    auto* baudLayout = new QVBoxLayout(baudCell);
    baudLayout->setContentsMargins(0, 0, 20, 0);
    baudLayout->setSpacing(8);
    baudLayout->addWidget(sectionLabel(QStringLiteral("BAUD RATE"), baudCell));
    auto* baudButtons = new QHBoxLayout;
    baudButtons->setSpacing(34);
    m_hf300Profile = new QRadioButton(QStringLiteral("300 baud"), baudCell);
    m_vhf1200Profile = new QRadioButton(QStringLiteral("1200 baud"), baudCell);
    baudButtons->addWidget(m_hf300Profile);
    baudButtons->addWidget(m_vhf1200Profile);
    baudButtons->addStretch(1);
    baudLayout->addLayout(baudButtons);
    controls->addWidget(baudCell, 2);

    auto* modemCell = panel(QStringLiteral("ControlCell"), controlsFrame);
    auto* modemLayout = new QVBoxLayout(modemCell);
    modemLayout->setContentsMargins(0, 0, 20, 0);
    modemLayout->setSpacing(8);
    modemLayout->addWidget(sectionLabel(QStringLiteral("MODEM"), modemCell));
    auto* modemChecks = new QHBoxLayout;
    modemChecks->setSpacing(20);
    m_enableDecode = new QCheckBox(QStringLiteral("Enable Modem"), modemCell);
    modemChecks->addWidget(m_enableDecode);
    m_modemAutostart = new QCheckBox(QStringLiteral("Autostart at launch"), modemCell);
    m_modemAutostart->setToolTip(QStringLiteral(
        "Enable the modem automatically when AetherSDR starts."));
    m_modemAutostart->setChecked(AprsSettings::modemAutostart());
    modemChecks->addWidget(m_modemAutostart);
    modemChecks->addStretch(1);
    modemLayout->addLayout(modemChecks);
    controls->addWidget(modemCell, 2);
    controls->addStretch(2);

    m_captureButton = new QPushButton(QStringLiteral("Capture 3m"), controlsFrame);
    m_captureButton->setMinimumHeight(42);
    controls->addWidget(m_captureButton);

    m_clearButton = new QPushButton(QStringLiteral("Clear Log"), controlsFrame);
    m_clearButton->setMinimumHeight(42);
    controls->addWidget(m_clearButton);
    ax25PageLayout->addWidget(controlsFrame);

    auto* txFrame = panel(QStringLiteral("ControlsFrame"), ax25Page);
    m_txFrame = txFrame;
    auto* txLayout = new QHBoxLayout(txFrame);
    txLayout->setContentsMargins(16, 12, 16, 12);
    txLayout->setSpacing(12);
    auto* txLabel = sectionLabel(QStringLiteral("TRANSMIT AX.25 UI FRAME"), txFrame);
    txLayout->addWidget(txLabel);
    m_txText = new QLineEdit(txFrame);
    m_txText->setPlaceholderText(QStringLiteral("hello world  or  N0CALL-1>APRS,WIDE1-1:hello world"));
    txLayout->addWidget(m_txText, 1);
    m_txButton = new QPushButton(QStringLiteral("Transmit"), txFrame);
    markTxKeying(m_txButton);   // transmits an AX.25 packet → keys TX (#3646)
    registerTxKeyingAction(m_txButton, [this](const std::shared_ptr<TxController>& controller,
            const QString& action, const QString&) -> TxKeyingAction::Prepared {
        if (action != QLatin1String("click") || !controller->belongsTo(m_radio) || !m_txText) {
            return {};
        }
        const QString text = m_txText->text();
        const TxCoordinator::Request input =
            controller->captureProgram(TxController::Activity::Mox).request();
        if (m_radio && !txAudioBypassesDax()) {
            m_radio->noteDaxTxInput(input);
        }
        return [this, text, input] { startTransmit(text, input); };
    });
    m_txButton->setMinimumHeight(42);
    txLayout->addWidget(m_txButton);

    // APRS client controls (beacon, messaging, station table) — the raw
    // UI-frame transmit row rides along at the bottom of the page.
    buildAprsUi(ax25Page, ax25PageLayout);
    ax25PageLayout->addWidget(txFrame);

    m_digiPage = buildDigiPage();
    m_tabStack->addWidget(m_digiPage);

    // KISS TNC page (built lazily into the same stack).
    m_tabStack->addWidget(buildKissTncPage());
    // TNC Terminal page (connected-mode AX.25 client).
    m_terminalPage = buildTerminalPage();
    m_tabStack->addWidget(m_terminalPage);
    // Mailbox (PMS) page.
    m_tabStack->addWidget(buildMailboxPage());
    m_dstarPage = new DStarModemPage(m_radio, m_tabStack);
    m_tabStack->addWidget(m_dstarPage);

    // HF Data: stack index 6, matching its tab button's group id.
    if (m_data2gTab) {
        m_data2g = std::make_unique<Data2gReceiveModel>();
        m_data2gPage = new Data2gMonitorPage(m_data2g.get(), m_tabStack);
        m_tabStack->addWidget(m_data2gPage);
    }

    // HF Gateway follows the optional HF Data page.
    m_gatewayPage = new HfGatewayPage(m_tabStack);
    tabGroup->addButton(m_gatewayTab, m_tabStack->addWidget(m_gatewayPage));

    auto* logFrame = panel(QStringLiteral("LogFrame"), bodyWidget());
    m_logFrame = logFrame;
    auto* logLayout = new QVBoxLayout(logFrame);
    logLayout->setContentsMargins(12, 10, 12, 10);
    logLayout->setSpacing(0);

    m_log = new QTextEdit(logFrame);
    m_log->setReadOnly(true);
    m_log->document()->setMaximumBlockCount(2000);
    m_log->setLineWrapMode(QTextEdit::NoWrap);
    m_log->setPlaceholderText(QStringLiteral("Decoded AX.25 UI frames will appear here."));
    logLayout->addWidget(m_log);
    root->addWidget(logFrame, 1);

    // Slim status bar: MODEM STATUS, GAIN STAGE and PACKET ACTIVITY inline in a
    // single thin strip rather than three tall stacked panels.
    auto* statusBar = panel(QStringLiteral("StatusFrame"), bodyWidget());
    m_statusBar = statusBar;
    auto* statusBarLayout = new QHBoxLayout(statusBar);
    statusBarLayout->setContentsMargins(14, 6, 14, 6);
    statusBarLayout->setSpacing(10);

    auto statusBarSeparator = [&]() -> QLabel* {
        auto* sep = new QLabel(QStringLiteral("│"), statusBar);
        ThemeManager::instance().applyStyleSheet(sep, QStringLiteral("color: {{color.canon.line}};"));
        return sep;
    };

    m_modemStatusDot = new QLabel(statusBar);
    m_modemStatusDot->setObjectName(QStringLiteral("StatusDot"));
    statusBarLayout->addWidget(m_modemStatusDot);
    auto* modemTag = sectionLabel(QStringLiteral("MODEM"), statusBar);
    statusBarLayout->addWidget(modemTag);
    m_modemStatusValue = new QLabel(statusBar);
    m_modemStatusValue->setObjectName(QStringLiteral("StatusValue"));
    statusBarLayout->addWidget(m_modemStatusValue);

    statusBarLayout->addWidget(statusBarSeparator());

    m_gainStageDot = new QLabel(statusBar);
    m_gainStageDot->setObjectName(QStringLiteral("StatusDot"));
    m_gainStageDot->setVisible(false); // gain has no dedicated indicator dot
    auto* gainTag = sectionLabel(QStringLiteral("GAIN"), statusBar);
    statusBarLayout->addWidget(gainTag);
    m_gainStageValue = new QLabel(statusBar);
    m_gainStageValue->setObjectName(QStringLiteral("StatusValue"));
    statusBarLayout->addWidget(m_gainStageValue);

    statusBarLayout->addStretch(1);

    m_packetActivityTitle = sectionLabel(QStringLiteral("ACTIVITY"), statusBar);
    statusBarLayout->addWidget(m_packetActivityTitle);
    m_packetActivity = new PacketActivityWidget(statusBar);
    m_packetActivity->setMinimumHeight(18);
    m_packetActivity->setMaximumHeight(20);
    // The EKG sweep is the main at-a-glance channel indicator now that the
    // raw log hides behind the debug toggle — give it a wide strip.
    m_packetActivity->setMinimumWidth(300);
    m_packetActivity->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_packetActivity->setClickHandler([this] {
        setDiagnosticsDebugEnabled(!m_diagnosticsDebugEnabled, true);
    });
    statusBarLayout->addWidget(m_packetActivity);

    root->addWidget(statusBar);

    const Ax25ModemProfile savedProfile = profileFromSettingsValue(
        AppSettings::instance().value(kPacketDecoderProfileSetting, QStringLiteral("Hf300")).toString());
    const bool savedDebug = AppSettings::instance().value(kPacketDecoderDebugSetting, false).toBool();
    m_hf300Profile->setChecked(savedProfile == Ax25ModemProfile::Hf300);
    m_vhf1200Profile->setChecked(savedProfile == Ax25ModemProfile::Vhf1200);
    setDiagnosticsDebugEnabled(savedDebug, false);
    setModemProfile(savedProfile, false);

    connect(m_hf300Profile, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked)
            setModemProfile(Ax25ModemProfile::Hf300, true);
    });
    connect(m_vhf1200Profile, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked)
            setModemProfile(Ax25ModemProfile::Vhf1200, true);
    });
    connect(m_enableDecode, &QCheckBox::toggled,
            this, &Ax25HfPacketDecodeDialog::setDecodeEnabled);
    connect(m_modemAutostart, &QCheckBox::toggled, this, [](bool on) {
        AprsSettings::setModemAutostart(on);
    });
    connect(m_clearButton, &QPushButton::clicked, this, [this] {
        m_log->clear();
        m_frameCount = 0;
        m_lastDecodeUtc = {};
        m_lastActivityHdlc = 0;
        m_lastActivityAccepted = 0;
        if (m_packetActivity)
            m_packetActivity->reset();
        refreshStatus();
    });
    connect(m_captureButton, &QPushButton::clicked, this, [this] {
        if (m_captureActive)
            finishAudioCapture(false);
        else
            startAudioCapture();
    });
    connect(m_txText, &QLineEdit::textChanged,
            this, &Ax25HfPacketDecodeDialog::refreshTransmitControls);
    connect(m_txText, &QLineEdit::returnPressed,
            this, &Ax25HfPacketDecodeDialog::startTransmitFromUi);
    connect(m_txButton, &QPushButton::clicked,
            this, &Ax25HfPacketDecodeDialog::startTransmitFromUi);
    connect(m_txPaceTimer, &QTimer::timeout,
            this, &Ax25HfPacketDecodeDialog::paceTransmitAudio);
    if (m_receive) {
        connect(m_receive.get(), &Ax25ReceiveModel::frameDecoded,
                this, &Ax25HfPacketDecodeDialog::handleDecodedFrame);
        connect(m_receive.get(), &Ax25ReceiveModel::diagnosticsUpdated, this,
            [this](const Ax25DecoderDiagnostics& diagnostics, const Ax25ReceiveContext& context) {
                updateDiagnostics(diagnostics, context);
            });
        connect(m_receive.get(), &Ax25ReceiveModel::statusChanged,
                this, &Ax25HfPacketDecodeDialog::refreshStatus);
        connect(m_receive.get(), &Ax25ReceiveModel::routeStatusChanged,
                this, &Ax25HfPacketDecodeDialog::refreshStatus);
        connect(m_receive.get(), &Ax25ReceiveModel::sourceReset, this, [this] {
            const QPointer<Ax25HfPacketDecodeDialog> guard(this);
            m_lastDiagnostics = {};
            m_lastDiagnosticsUtc = {};
            m_lastActivityHdlc = 0;
            m_lastActivityAccepted = 0;
            if (m_captureActive) { finishAudioCapture(false); }
            if (!guard) { return; }
            refreshStatus();
        });
        connect(m_receive.get(), &Ax25ReceiveModel::pcmReady, this,
            [this](const DecoderPcmBlock& block, const Ax25ReceiveContext& context) {
                if (!context.current()) { return; }
                // The same admitted mono24 source as the modem. The monitor
                // resets when the stream itself changes, never for a gap in
                // one stream or for a modem reset on unchanged audio, which
                // would cost it the sessions it has learned.
                if (m_data2g) { m_data2g->feedFrom(block.source.stream(), block.samples); }
                handleRxAudio(QByteArray(reinterpret_cast<const char*>(block.samples.constData()),
                    block.samples.size() * static_cast<qsizetype>(sizeof(float))),
                    DecoderPcmBlock::kSampleRateHz, context);
            });
    }
    connect(m_heartbeatTimer, &QTimer::timeout,
            this, &Ax25HfPacketDecodeDialog::updateHeartbeat);

    if (m_radio) {
        m_lastRadioSerial = m_radio->serial();
        connect(m_radio, &RadioModel::connectionStateChanged, this, [this](bool connected) {
            m_lastRadioSerial = connected ? m_radio->serial() : QString();
            disarmTerminalOnRadioChange(connected
                ? QStringLiteral("radio changed")
                : QStringLiteral("radio disconnected"));
        });
        connect(m_radio, &RadioModel::infoChanged, this, [this] {
            const QString serial = m_radio->serial();
            if (!serial.isEmpty() && !m_lastRadioSerial.isEmpty() && serial != m_lastRadioSerial) {
                m_lastRadioSerial = serial;
                disarmTerminalOnRadioChange(QStringLiteral("radio changed"));
            } else if (m_lastRadioSerial.isEmpty() && !serial.isEmpty()) {
                m_lastRadioSerial = serial;
            }
        });
        connect(m_radio, &RadioModel::daxTxOwnershipChanged, this, [this] {
            if (m_txActive && !m_txRequest.valid()) {
                finishTransmit(true, QStringLiteral("original TX request is no longer valid"));
            }
            // Not at the create reply (txAudioStreamReady): that comes before the
            // radio confirms the stream, and a key asked for in between is refused.
            if (!m_txPendingStream) { return; }
            if (m_radio->daxTxStreamReady() || !m_txRequest.valid()) {
                beginTransmitWhenReady();
            } else if (m_radio->noticeDaxTxKeyRefused(QStringLiteral("AetherModem"), true)) {
                finishTransmit(true, QStringLiteral("the DAX TX stream is not selected"));
            }
        });
        connect(m_radio, &RadioModel::txAudioStreamReady,
                this, [this](quint32 streamId) {
            appendSystemLine(QStringLiteral("DAX TX stream created: 0x%1.")
                .arg(streamId, 0, 16));
        });
        connect(m_radio, &RadioModel::txAudioFinished,
                this, &Ax25HfPacketDecodeDialog::handleTxAudioFinished);
        connect(&m_radio->transmitModel(), &TransmitModel::pttBlocked,
                this, [this](const QString& message) {
            if (m_txActive || m_txPendingStream)
                finishTransmit(true, QStringLiteral("PTT blocked: %1").arg(message));
        });
    }

    // KISS TNC server wiring.
    m_csmaTimer = new QTimer(this);
    m_csmaTimer->setSingleShot(true);
    m_csmaClock.start();
    connect(m_csmaTimer, &QTimer::timeout,
            this, &Ax25HfPacketDecodeDialog::maybeStartNextKissTx);

    connect(m_kissServer, &KissTncServer::ax25FrameFromClient,
            this, &Ax25HfPacketDecodeDialog::handleKissFrameFromClient);
    connect(m_kissServer, &KissTncServer::activity,
            this, &Ax25HfPacketDecodeDialog::appendSystemLine);
    connect(m_kissServer, &KissTncServer::listeningChanged,
            this, [this](bool) { refreshTncStatus(); });
    connect(m_kissServer, &KissTncServer::clientCountChanged,
            this, [this](int) { refreshTncStatus(); });
    connect(m_tncEnable, &QCheckBox::toggled, this, [this](bool on) {
        if (on) { configureTncAuthority(true); }
        setTncEnabled(on, true);
    });
    connect(m_tncStartOnStartup, &QCheckBox::toggled, this, [](bool on) {
        TncSettings::setStartOnStartup(on);
    });
    connect(m_tncPort, qOverload<int>(&QSpinBox::valueChanged), this, [this](int value) {
        TncSettings::setPort(value);
        if (m_tncEnable && m_tncEnable->isChecked()) {
            appendSystemLine(QStringLiteral("KISS TNC port changed to %1; restarting listener.")
                .arg(value));
            setTncEnabled(false, false);
            setTncEnabled(true, false);
        }
    });

    // AGWPE host port wiring.
    connect(m_agwpe, &AgwpeService::transmitFrame,
            this, &Ax25HfPacketDecodeDialog::handleAgwpeTransmit);
    // The AGWPE link is paced by the real TX queue like the Terminal and
    // Mailbox links: T1 runs from when its frame has gone out, not while the
    // frame waits for a clear channel (see notifyLinksTx*).
    m_agwpe->setExternalTxPacing([this] {
        return m_receive && m_receive->isEnabled() && m_receive->channelBusy();
    });
    connect(m_agwpe, &AgwpeService::activity,
            this, &Ax25HfPacketDecodeDialog::appendSystemLine);
    connect(m_agwpe, &AgwpeService::stateChanged, this, [this] { refreshAgwpeStatus(); });
    connect(m_agwpe, &AgwpeService::armedChanged, this, [this](bool armed) {
        if (m_agwpeArm) {
            const QSignalBlocker blocker(m_agwpeArm);
            m_agwpeArm->setChecked(armed);
        }
    });
    connect(m_agwpe, &AgwpeService::connectRequested, this, [this](const QString& peer) {
        // Before the link is dialed, so the first SABM already goes out at the
        // right baud with T1 sized for it.
        applyAgwpeAutoSetup();
        if (m_enableDecode && !m_enableDecode->isChecked()) {
            m_agwpe->report(QStringLiteral("Enabling the modem for the AGWPE connection to %1.")
                .arg(peer));
            m_enableDecode->setChecked(true);
        }
    });
    connect(m_agwpeEnable, &QCheckBox::toggled, this, [this](bool on) { setAgwpeEnabled(on); });
    connect(m_agwpePort, qOverload<int>(&QSpinBox::valueChanged), this, [this](int value) {
        m_agwpe->setPort(value);
        refreshAgwpeStatus();
    });
    connect(m_agwpeAutoSetup, &QCheckBox::toggled, this, [this](bool on) {
        m_agwpe->setAutoSetup(on);
    });
    connect(m_agwpeArm, &QCheckBox::toggled, this, [this](bool on) {
        m_agwpe->setTransmitArmed(on);
    });

    // Mailbox (PMS) wiring.
    if (auto* pmsLink = m_pms->link()) {
        pmsLink->setExternalTxPacing(true);
        pmsLink->setDeferUnpolledReject(true);
        pmsLink->setChannelBusyProvider([this] {
            return m_receive && m_receive->isEnabled() && m_receive->channelBusy();
        });
    }
    connect(m_pms, &PmsMailbox::transmitFrame, this, &Ax25HfPacketDecodeDialog::enqueueLinkTx);
    connect(m_pms, &PmsMailbox::activity, this, &Ax25HfPacketDecodeDialog::appendSystemLine);
    connect(m_pms, &PmsMailbox::stateChanged, this, [this] {
        refreshPmsStatus();
        refreshAgwpeStatus(); // the AGWPE status names a Mailbox session or callsign
    });
    connect(m_pmsEnable, &QCheckBox::toggled, this, [this](bool on) {
        setPmsEnabled(on, true);
    });
    connect(m_pmsListenCall, &QLineEdit::editingFinished, this, [this] {
        applyPmsConfigFromUi(true);
        refreshPmsStatus();
    });
    connect(m_pmsAliasCall, &QLineEdit::editingFinished, this, [this] {
        applyPmsConfigFromUi(true);
        refreshPmsStatus();
    });
    connect(m_pmsWelcome, &QLineEdit::editingFinished, this, [this] {
        applyPmsConfigFromUi(true);
    });
    connect(m_pmsBeaconText, &QLineEdit::editingFinished, this, [this] {
        applyPmsConfigFromUi(true);
    });
    connect(m_pmsBeaconEnable, &QCheckBox::toggled, this, [this](bool) {
        applyPmsConfigFromUi(true);
    });

    // APRS client wiring: beacon + messenger share the one-at-a-time modem
    // keying/pacing path with the KISS server, PMS, and terminal.
    auto enqueueAprsTx = [this](const QByteArray& raw, const TxCoordinator::Request& input) {
        if (raw.isEmpty() || !input.valid() || !m_audio || !m_radio)
            return;
        if (m_enableDecode && !m_enableDecode->isChecked()) {
            appendSystemLine(QStringLiteral("Enabling the modem for APRS transmit."));
            const ProgramInput& beacon = m_txPrograms[static_cast<std::size_t>(TxProgram::Beacon)];
            if (input.derivedFrom(beacon.root.request())) {
                enableDecodeForProgram(TxProgram::Beacon);
            }
            const ProgramInput& receiver = m_txPrograms[static_cast<std::size_t>(TxProgram::Receive)];
            if (input.derivedFrom(receiver.root.request())) {
                enableDecodeForProgram(TxProgram::Receive);
            }
            // The producing UI/program has already supplied authority. This
            // callback may be a retry; it must never capture native TX input.
            if (!m_enableDecode->isChecked()) {
                const QSignalBlocker blocker(m_enableDecode);
                m_enableDecode->setChecked(true);
                applyDecodeEnabled(true);
            }
        }
        if (!txAudioBypassesDax()) {
            m_radio->noteDaxTxInput(input);
        }
        m_digi->enqueue(raw, false, input);
    };
    connect(m_aprsBeacon, &AprsBeacon::transmitFrame, this, enqueueAprsTx);
    connect(m_aprsMessenger, &AprsMessenger::transmitFrame, this, enqueueAprsTx);
    connect(m_digi, &AprsDigipeaterModel::activity,
            this, &Ax25HfPacketDecodeDialog::appendSystemLine);
    connect(m_aprsBeacon, &AprsBeacon::activity,
            this, &Ax25HfPacketDecodeDialog::appendSystemLine);
    connect(m_aprsMessenger, &AprsMessenger::activity,
            this, &Ax25HfPacketDecodeDialog::appendSystemLine);
    connect(m_aprsMessenger, &AprsMessenger::unreadCountChanged,
            this, [this](int) { updateAprsEnvelopeButton(); });
    connect(m_aprsStations, &AprsStationList::changed,
            this, &Ax25HfPacketDecodeDialog::refreshAprsStationTable);
    if (m_radio) {
        connect(m_radio, &RadioModel::gpsStatusChanged, this,
                [this](const QString&, int, int, const QString&, const QString&,
                       const QString&, const QString&, const QString&) {
            handleGpsUpdate();
        });
    }

    // TNC Terminal wiring.
    if (auto* termLink = m_terminal->link()) {
        termLink->setExternalTxPacing(true);
        termLink->setDeferUnpolledReject(true);
        termLink->setChannelBusyProvider([this] {
            return m_receive && m_receive->isEnabled() && m_receive->channelBusy();
        });
    }
    connect(m_terminal, &TncTerminal::transmitFrame, this, &Ax25HfPacketDecodeDialog::enqueueLinkTx);
    connect(m_terminal, &TncTerminal::peerDataReceived, this, [this](const QByteArray& raw) {
        if (m_terminalWidget) {
            m_terminalWidget->appendPeerBytes(raw);
        }
    });
    connect(m_terminal, &TncTerminal::localOutput, this,
            [this](const QString& text, TncTerminal::OutputKind kind) {
        if (m_terminalWidget) {
            m_terminalWidget->appendLocalText(text, kind);
        }
    });
    connect(m_terminal, &TncTerminal::clearRequested, this, [this] {
        if (m_terminalWidget) {
            m_terminalWidget->clearTerminal();
        }
    });
    connect(m_terminal, &TncTerminal::configChanged, this, [this] {
        applyTerminalConfigFromTerminal(true);
    });
    connect(m_terminal, &TncTerminal::linkIdle, this, [this] {
        QTimer::singleShot(0, this, [this] { disarmTerminalTxProgramIfIdle(); });
    });
    connect(m_terminal, &TncTerminal::conokChanged, this, [this](bool enabled) {
        if (enabled) {
            if (m_enableDecode && !m_enableDecode->isChecked()) {
                appendSystemLine(QStringLiteral("Enabling the modem for terminal CONOK."));
                enableDecodeForProgram(TxProgram::Terminal);
            }
        } else {
            QTimer::singleShot(0, this, [this] { disarmTerminalTxProgramIfIdle(); });
        }
        refreshTerminalStatus();
    });
    m_terminal->setConokValidator([this]() { return validateTerminalConok(); });
    // Terminal protocol activity stays out of the shared decode log box (and out
    // of the transcript unless verbose), but it is always written to the support
    // log file so connect/RR/REJ/retransmit traces are available for debugging.
    connect(m_terminal, &TncTerminal::activity, this, [](const QString& line) {
        qCDebug(lcAx25).noquote() << line;
    });
    connect(m_terminal, &TncTerminal::stateChanged, this, [this] {
        refreshTerminalStatus();
        refreshAgwpeStatus(); // the AGWPE status names a Terminal session
    });
    connect(m_terminal, &TncTerminal::conokChanged, this, [this] { refreshAgwpeStatus(); });
    // Any outbound connect needs the modem RX tap running, or the BBS's frames
    // are never heard. Turn it on automatically before the link is dialed.
    connect(m_terminal, &TncTerminal::connectRequested, this, [this](const QString& peer) {
        if (m_enableDecode && !m_enableDecode->isChecked()) {
            appendSystemLine(
                QStringLiteral("Enabling the modem for the terminal connection to %1.").arg(peer));
            enableDecodeForProgram(TxProgram::Terminal);
        }
    });

    appendSystemLine(QStringLiteral("AetherModem initialized."));
    configureTxActions();
    appendSystemLine(QStringLiteral("Enable Modem to start the RX audio tap."));
    appendSystemLine(QStringLiteral("TX accepts raw payload text or full SRC>DST,path:payload syntax."));
    setAttachedSlice(initialSlice);
    refreshStatus();
    refreshTransmitControls();
    applyTncStartOnStartup();
    refreshTncStatus();
    if (m_agwpe->settings().enabled && m_agwpeEnable)
        m_agwpeEnable->setChecked(true); // fires setAgwpeEnabled() via toggled
    refreshAgwpeStatus();

    // Restore mailbox (PMS) state and version SID.
#ifdef AETHERSDR_VERSION
    m_pms->setVersionString(QString::fromLatin1(AETHERSDR_VERSION));
#endif
    applyPmsConfigFromUi(false);
    const bool pmsOn = AppSettings::instance()
        .value(kPmsEnabledSetting, QStringLiteral("False")).toString()
            == QStringLiteral("True");
    if (pmsOn && m_pmsEnable)
        m_pmsEnable->setChecked(true); // fires setPmsEnabled() via the toggled connection
    refreshPmsStatus();

    // Restore TNC Terminal state and seed MYCALL from APRS/station callsign if unset.
    if (!m_terminal->hasMyCall()) {
        const QString fallbackCall = AprsSettings::myCall().trimmed();
        if (!fallbackCall.isEmpty()) {
            m_terminal->setMyCall(fallbackCall);
        }
    }
    applyTerminalConfigFromTerminal(false);
    if (TerminalSettings::load().logEnabled) {
        m_terminal->setLogging(true);
    }
    printTerminalBanner();
    refreshTerminalStatus();

    // Restore APRS client state. Config is pushed into the beacon/messenger
    // without persisting (it just came FROM settings); the beacon enable
    // checkbox fires its toggled handler, which arms the interval timer but
    // never transmits by itself — the first on-air beacon needs the operator
    // (Beacon Now) or the timer.
    applyAprsConfigFromUi(false);
    if (AprsSettings::beaconEnabled() && m_aprsBeaconEnable)
        m_aprsBeaconEnable->setChecked(true);
    // Seed both checkboxes before apply, with signals blocked: toggling
    // fill-in first used to persist beaconEnabled=false and wipe the saved
    // beacon checkbox across restart.
    applyDigiConfigFromUi(false);
    handleGpsUpdate();
    refreshAprsStationTable();
    updateAprsEnvelopeButton();

    // Modem autostart: fires the toggled handler, which starts the RX tap.
    // MainWindow constructs this dialog (hidden) at app launch when the
    // setting is on, same as the KISS TNC start-on-startup path.
    if (AprsSettings::modemAutostart() && m_enableDecode)
        m_enableDecode->setChecked(true);

    // Apply the per-tab chrome (hide the shared log on the Terminal tab) now that
    // the layout is fully built.
    updateTabChrome(m_tabStack->currentIndex());

    // D-STAR is a SmartSDR waveform surface. Apply the live capability now
    // so a dialog constructed after connect (AetherModem menu, KISS autostart)
    // is honest. Subsequent revisions come from
    // MainWindow::applyCapabilitiesToUi — one owner, not a second subscribe.
    if (m_radio) {
        setDstarTabAvailable(m_radio->isConnected(),
                             m_radio->backendCapabilities().hasWaveforms);
    } else {
        setDstarTabAvailable(false, false);
    }
}

Ax25HfPacketDecodeDialog::~Ax25HfPacketDecodeDialog()
{
    for (std::size_t i = 0; i < m_txPrograms.size(); ++i) {
        (void)setTxProgram(static_cast<TxProgram>(i), false);
    }
    m_digi->setEnabled(false);
    dropAllQueuedTx();
    if (m_txActive || m_txPendingStream)
        finishTransmit(true, QStringLiteral("AetherModem window closing"));
    if (m_captureActive)
        finishAudioCapture(false);
    if (m_kissServer)
        m_kissServer->stop();
    if (m_agwpe)
        m_agwpe->shutdown();
    m_receive.reset();
}

void Ax25HfPacketDecodeDialog::setAttachedSlice(SliceModel* slice)
{
    const QPointer<Ax25HfPacketDecodeDialog> guard(this);
    if (m_receive) { m_receive->setSlice(slice); }
    if (!guard) { return; }
    if (m_attachedSlice == slice) {
        logAttachedSliceState(QStringLiteral("slice state refresh"));
        refreshStatus();
        return;
    }

    if (m_sliceSquelchConnection)
        disconnect(m_sliceSquelchConnection);
    if (m_sliceModeConnection)
        disconnect(m_sliceModeConnection);
    m_sliceSquelchConnection = {};
    m_sliceModeConnection = {};
    for (const auto& c : std::as_const(m_sliceAgwpeConnections))
        disconnect(c);
    m_sliceAgwpeConnections.clear();

    if (m_digi) { m_digi->setEnabled(false); }
    if (!slice && m_terminal
        && (m_terminal->isConokEnabled()
            || m_txPrograms[static_cast<std::size_t>(TxProgram::Terminal)].root.valid())) {
        disarmTerminalOnRadioChange(QStringLiteral("no slice attached"));
    }
    m_attachedSlice = slice;
    m_attachedSliceId = slice ? slice->sliceId() : -1;

    if (slice) {
        m_sliceSquelchConnection = connect(slice, &SliceModel::squelchChanged,
                                           this, [this](bool on, int level) {
            const int sliceId = m_attachedSlice ? m_attachedSlice->sliceId() : m_attachedSliceId;
            appendSystemLine(QStringLiteral("Slice %1 squelch changed: %2, level %3.")
                .arg(sliceId)
                .arg(on ? QStringLiteral("on") : QStringLiteral("off"))
                .arg(level));
            refreshStatus();
        });
        m_sliceModeConnection = connect(slice, &SliceModel::modeChanged,
                                        this, [this](const QString& mode) {
            logAttachedSliceState(QStringLiteral("slice mode changed to %1").arg(mode));
            refreshStatus();
        });
        // A retune, a mode change or an XIT change drops a live AGWPE session
        // without keying.
        auto agwpeChannel = [this] {
            m_agwpe->channelChanged();
            refreshAgwpeStatus();
        };
        m_sliceAgwpeConnections
            << connect(slice, &SliceModel::txSliceChanged, this, agwpeChannel)
            << connect(slice, &SliceModel::frequencyChanged, this, agwpeChannel)
            << connect(slice, &SliceModel::modeChanged, this, agwpeChannel)
            << connect(slice, &SliceModel::letterChanged, this, agwpeChannel)
            << connect(slice, &SliceModel::xitChanged, this, agwpeChannel);
    }

    logAttachedSliceState(slice ? QStringLiteral("attached slice") : QStringLiteral("no slice attached"));
    refreshStatus();
    if (m_agwpe)
        m_agwpe->channelChanged(); // another slice: a live AGWPE session drops
    refreshAgwpeStatus();
}

void Ax25HfPacketDecodeDialog::setModemProfile(Ax25ModemProfile profile, bool persist)
{
    const QPointer<Ax25HfPacketDecodeDialog> guard(this);
    m_shimConfig = ax25DemodConfigForProfile(profile, Ax25TonePolarity::Normal);
    if (m_digi) { m_digi->setBaud(m_shimConfig.baud); }
    if (m_digiEnable) { m_digiEnable->setEnabled(m_shimConfig.baud == 1200); }
    // ax25DemodConfigForProfile() returns profile defaults, so record the
    // profile default for DISP and re-apply the operator's TXDELAY override.
    if (m_terminal) {
        m_terminal->setProfileDefaultTxDelayFlags(ax25EffectiveTxPreambleFlags(m_shimConfig));
        m_shimConfig.txPreambleFlags = m_terminal->txDelayFlags();
    }
    if (m_receive) { m_receive->configure(m_shimConfig); }
    if (!guard) { return; }
    m_lastDiagnostics = {};
    m_lastDiagnosticsUtc = {};

    if (persist) {
        AppSettings::instance().setValue(kPacketDecoderProfileSetting, profileSettingsValue(profile));
        AppSettings::instance().save();
    }

    if (m_log)
        appendSystemLine(QStringLiteral("Configured %1.").arg(ax25DemodDescription(m_shimConfig)));

    // The connected-mode timers belong to the air interface, not to the tab
    // they were typed into: switching between 300 baud HF and 1200 baud VHF
    // changes one I-frame's airtime by a factor of four.
    applyLinkTimingProfile();
    overrideImpossibleT1ForProfile();
    syncBaudRadios(profile);
    refreshStatus();
    if (m_agwpe)
        m_agwpe->channelChanged(); // a baud change drops a live AGWPE session
}

void Ax25HfPacketDecodeDialog::syncBaudRadios(Ax25ModemProfile profile)
{
    const bool hf = profile == Ax25ModemProfile::Hf300;
    const QSignalBlocker b0(m_hf300Profile);
    const QSignalBlocker b1(m_vhf1200Profile);
    if (m_hf300Profile)
        m_hf300Profile->setChecked(hf);
    if (m_vhf1200Profile)
        m_vhf1200Profile->setChecked(!hf);
    const QSignalBlocker b2(m_digiHf300);
    const QSignalBlocker b3(m_digiVhf1200);
    if (m_digiHf300)
        m_digiHf300->setChecked(hf);
    if (m_digiVhf1200)
        m_digiVhf1200->setChecked(!hf);
}

// ---------------------------------------------------------------------------
// Agent automation bridge — `modem` and `link` verbs
// ---------------------------------------------------------------------------

namespace {

QJsonObject automationError(const QString& message)
{
    return QJsonObject{{QStringLiteral("ok"), false},
                       {QStringLiteral("error"), message}};
}

const char* linkStateName(Ax25Connection::State state)
{
    switch (state) {
    case Ax25Connection::State::Disconnected:  return "disconnected";
    case Ax25Connection::State::Connecting:    return "connecting";
    case Ax25Connection::State::Connected:     return "connected";
    case Ax25Connection::State::Disconnecting: return "disconnecting";
    }
    return "unknown";
}

// Everything a soak script needs to assert on one side of a link, in one
// object. The point of exposing measured RTT alongside the configured T1 is
// that a bridge test can assert on timing directly instead of scraping the
// aether.ax25.link log — `t1TooShort` is the same verdict the log marks.
QJsonObject linkSnapshot(const Ax25Connection& link)
{
    const auto& s = link.stats();
    QJsonObject rtt{
        {QStringLiteral("samples"), int(s.rttSamples)},
        {QStringLiteral("lastMs"), double(s.rttLastMs)},
        {QStringLiteral("minMs"), double(s.rttMinMs)},
        {QStringLiteral("avgMs"), double(s.averageRttMs())},
        {QStringLiteral("maxMs"), double(s.rttMaxMs)},
    };
    QJsonObject counters{
        {QStringLiteral("iSent"), int(s.iSent)},
        {QStringLiteral("iResent"), int(s.iResent)},
        {QStringLiteral("iRcvd"), int(s.iRcvd)},
        {QStringLiteral("iDropped"), int(s.iDropped)},
        {QStringLiteral("iDuplicate"), int(s.iDuplicate)},
        {QStringLiteral("rrRcvd"), int(s.rrRcvd)},
        {QStringLiteral("rnrRcvd"), int(s.rnrRcvd)},
        {QStringLiteral("rejRcvd"), int(s.rejRcvd)},
        {QStringLiteral("rejSent"), int(s.rejSent)},
        {QStringLiteral("rejRecoveries"), int(s.rejRecoveries)},
        {QStringLiteral("t1Timeouts"), int(s.t1Timeouts)},
        {QStringLiteral("t2Acks"), int(s.t2Acks)},
        {QStringLiteral("t3Polls"), int(s.t3Polls)},
        {QStringLiteral("frmrRcvd"), int(s.frmrRcvd)},
        {QStringLiteral("invalidNr"), int(s.invalidNr)},
        {QStringLiteral("infoBytesSent"), double(s.infoBytesSent)},
        {QStringLiteral("infoBytesReceived"), double(s.infoBytesReceived)},
    };
    // FER inputs. Only the sender knows transmissions and only the receiver knows
    // decodes, so each side publishes its half:
    //     FER = 1 - (peer.rxDecoded / self.txAttempts)
    // over the same session. Independent of T1 timing.
    const quint32 txAttempts = s.iSent + s.iResent;
    const quint32 rxDecoded = s.iRcvd + s.iDuplicate;
    QJsonObject quality{
        {QStringLiteral("txAttempts"), int(txAttempts)},
        {QStringLiteral("rxDecoded"), int(rxDecoded)},
        // Our retransmissions as a share of everything we sent — a same-side
        // proxy for loss, but it conflates a lost data frame with a lost ack.
        {QStringLiteral("retransmitPct"),
         txAttempts > 0 ? int((100 * s.iResent) / txAttempts) : 0},
        // Of the frames we decoded, the share that were repeats — i.e. how often
        // OUR acknowledgement went missing. The one loss figure a single side
        // can measure honestly.
        {QStringLiteral("ackLossPct"),
         rxDecoded > 0 ? int((100 * s.iDuplicate) / rxDecoded) : 0},
        {QStringLiteral("note"),
         QStringLiteral("FER = 1 - peer.rxDecoded / self.txAttempts")},
    };

    return QJsonObject{
        {QStringLiteral("state"), QLatin1String(linkStateName(link.state()))},
        {QStringLiteral("quality"), quality},
        {QStringLiteral("peer"), link.remoteAddress().isValid()
                                     ? link.remoteAddress().toString() : QString()},
        {QStringLiteral("local"), link.localAddress().isValid()
                                      ? link.localAddress().toString() : QString()},
        {QStringLiteral("vs"), link.sendSeq()},
        {QStringLiteral("vr"), link.recvSeq()},
        {QStringLiteral("unacked"), link.unacked()},
        {QStringLiteral("sendQueueBytes"), link.sendQueueBytes()},
        {QStringLiteral("retries"), link.retries()},
        {QStringLiteral("maxRetries"), link.maxRetries()},
        {QStringLiteral("sessionMs"), double(link.sessionDurationMs())},
        {QStringLiteral("t1Ms"), link.retryTimeoutMs()},
        {QStringLiteral("t3Ms"), link.idlePollMs()},
        {QStringLiteral("idlePollArmed"), link.idlePollArmed()},
        {QStringLiteral("paclen"), link.paclen()},
        {QStringLiteral("baud"), link.linkProfile().baud},
        {QStringLiteral("preambleFlags"), link.linkProfile().preambleFlags},
        {QStringLiteral("modelIFrameMs"), link.expectedIFrameAirtimeMs()},
        {QStringLiteral("modelRttMs"), link.expectedRoundTripMs()},
        {QStringLiteral("recommendedT1Ms"), link.recommendedRetryTimeoutMs()},
        // True when the link has measured round trips at or beyond its own T1 —
        // the timer cannot succeed and no channel improvement will help.
        {QStringLiteral("t1TooShort"),
         s.rttSamples > 0 && s.averageRttMs() >= link.retryTimeoutMs()},
        {QStringLiteral("rtt"), rtt},
        {QStringLiteral("counters"), counters},
    };
}

} // namespace

QJsonObject Ax25HfPacketDecodeDialog::automationCommand(const QString& verb,
                                                        const QString& action,
                                                        const QString& value,
                                                        const std::shared_ptr<TxController>& controller,
                                                        const TxController::Input& input)
{
    const bool isLink = (verb == QLatin1String("link"));

    // ── modem ───────────────────────────────────────────────────────────────
    if (!isLink) {
        if (action == QLatin1String("profile")) {
            const QString name = value.trimmed().toLower();
            QRadioButton* button = nullptr;
            if (name == QLatin1String("hf300") || name == QLatin1String("hf")
                || name == QLatin1String("300"))
                button = m_hf300Profile;
            else if (name == QLatin1String("vhf1200") || name == QLatin1String("vhf")
                     || name == QLatin1String("1200"))
                button = m_vhf1200Profile;
            if (!button)
                return automationError(QStringLiteral(
                    "modem profile expects hf300 or vhf1200 (got '%1')").arg(value));
            // Click the radio button rather than calling setModemProfile()
            // directly: the toggled() handler is what persists the choice and
            // re-derives the link timing, so driving the widget keeps the bridge
            // on the same path a human takes.
            button->setChecked(true);
        } else if (action == QLatin1String("on") || action == QLatin1String("off")
                   || action == QLatin1String("enable")
                   || action == QLatin1String("disable")) {
            if (!m_enableDecode)
                return automationError(QStringLiteral("modem enable control is unavailable"));
            const bool on = (action == QLatin1String("on")
                             || action == QLatin1String("enable"));
            setDecodeEnabledForAutomation(on, controller, input);
            // Verify rather than assume: the modem can refuse to start (no
            // audio engine, no attached slice). Reporting ok for work that did
            // not happen is worse than reporting the failure.
            if (m_enableDecode->isChecked() != on) {
                return automationError(QStringLiteral(
                    "modem refused to turn %1 — see the AetherModem system log")
                    .arg(on ? QStringLiteral("on") : QStringLiteral("off")));
            }
        } else if (action == QLatin1String("digi")) {
            const QString sub = value.trimmed().toLower();
            if (!m_digiEnable)
                return automationError(QStringLiteral("fill-in digipeater is unavailable"));
            if (sub == QLatin1String("on") || sub == QLatin1String("enable")) {
                applyDigiConfigFromUi(false);
                if (!m_digi->myAddress().isValid()) {
                    return automationError(QStringLiteral(
                        "set a digi callsign first (Digi tab, or APRS MY CALLSIGN)"));
                }
                if (!controller || !input.valid()) {
                    return automationError(QStringLiteral("original transmit authorization is unavailable"));
                }
                setDigiEnabled(true, controller, input);
                if (!m_digi->isEnabled()) {
                    return automationError(QStringLiteral(
                        "fill-in digipeater refused to turn on — see the AetherModem system log"));
                }
            } else if (sub == QLatin1String("off") || sub == QLatin1String("disable")) {
                if (!controller || !setTxProgram(TxProgram::Digi, false, controller, input)) {
                    return automationError(QStringLiteral("digipeater belongs to another controller"));
                }
                setDigiEnabled(false, controller, input);
                if (m_digi->isEnabled()) {
                    return automationError(QStringLiteral(
                        "fill-in digipeater refused to turn off — see the AetherModem system log"));
                }
            } else if (sub == QLatin1String("beacon")) {
                const ProgramInput& program = m_txPrograms[static_cast<std::size_t>(TxProgram::Digi)];
                if (!controller || !controller->sameController(program.controller) || !program.root.valid()) {
                    return automationError(QStringLiteral("digipeater belongs to another controller"));
                }
                applyDigiConfigFromUi(false);
                if (!m_digi) {
                    return automationError(QStringLiteral("digi beacon is unavailable"));
                }
                if (!m_digi->isEnabled()) {
                    return automationError(QStringLiteral(
                        "digi beacon is gated on fill-in — `modem digi on` first"));
                }
                if (!m_digi->sendBeaconNow()) {
                    return automationError(QStringLiteral(
                        "digi beacon not sent — set a callsign and a GPS or manual position"));
                }
            } else if (!sub.isEmpty() && sub != QLatin1String("status")) {
                return automationError(QStringLiteral(
                    "modem digi expects status|on|off|beacon (got '%1')").arg(value));
            }
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("digi"), digiAutomationStatus()},
                               {QStringLiteral("baud"), m_shimConfig.baud},
                               {QStringLiteral("profileId"),
                                profileSettingsValue(m_shimConfig.profile)}};
        } else if (action == QLatin1String("preamble") || action == QLatin1String("txd")) {
            if (!m_terminal) {
                return automationError(QStringLiteral("TXDELAY control is unavailable"));
            }
            bool ok = false;
            const int flags = value.trimmed().toLower() == QLatin1String("auto")
                ? kTerminalAutoTiming
                : value.trimmed().toInt(&ok);
            if (!ok && value.trimmed().toLower() != QLatin1String("auto")) {
                return automationError(QStringLiteral(
                    "modem preamble expects a flag count or 'auto' (got '%1')").arg(value));
            }
            if (flags < 0 || flags > 127) {
                return automationError(QStringLiteral(
                    "TXDELAY flags out of range 0-127 (got %1)").arg(flags));
            }
            m_terminal->setTxDelayFlags(flags);
            applyTerminalConfigFromTerminal(true);
        } else if (!action.isEmpty() && action != QLatin1String("status")) {
            return automationError(QStringLiteral(
                "unknown modem action '%1' "
                "(status|profile|on|off|preamble|digi)").arg(action));
        }

        QJsonObject modem{
            {QStringLiteral("profile"), ax25ModemProfileName(m_shimConfig.profile)},
            {QStringLiteral("profileId"), profileSettingsValue(m_shimConfig.profile)},
            {QStringLiteral("baud"), m_shimConfig.baud},
            {QStringLiteral("sampleRate"), m_shimConfig.sampleRate},
            {QStringLiteral("markHz"), m_shimConfig.markHz},
            {QStringLiteral("spaceHz"), m_shimConfig.spaceHz},
            {QStringLiteral("lanes"), ax25DemodLaneCount(m_shimConfig)},
            // What the modulator will actually transmit, and what it costs.
            // Both are what the TXDELAY sweep is varying.
            {QStringLiteral("preambleFlags"), ax25EffectiveTxPreambleFlags(m_shimConfig)},
            {QStringLiteral("preambleMs"),
             m_shimConfig.baud > 0
                 ? ax25EffectiveTxPreambleFlags(m_shimConfig) * 8 * 1000 / m_shimConfig.baud
                 : 0},
            {QStringLiteral("preambleOverridden"), m_shimConfig.txPreambleFlags > 0},
            {QStringLiteral("enabled"), m_enableDecode && m_enableDecode->isChecked()},
            {QStringLiteral("description"), ax25DemodDescription(m_shimConfig)},
        };
        // Decoder health, so a soak can tell "no frames because the band is
        // dead" from "no frames because the audio tap never started".
        QJsonObject demod{
            {QStringLiteral("rmsDbfs"), m_lastDiagnostics.rmsDbfs},
            {QStringLiteral("peakDbfs"), m_lastDiagnostics.peakDbfs},
            {QStringLiteral("clippedPercent"), m_lastDiagnostics.clippedPercent},
            {QStringLiteral("markMinusSpaceDb"), m_lastDiagnostics.markMinusSpaceDb},
            {QStringLiteral("receiveGateOpen"), m_lastDiagnostics.receiveGateOpen},
            {QStringLiteral("hdlcFrameCandidates"),
             double(m_lastDiagnostics.hdlcFrameCandidates)},
            {QStringLiteral("plausibleAx25Candidates"),
             double(m_lastDiagnostics.plausibleAx25Candidates)},
            {QStringLiteral("framesAccepted"), double(m_lastDiagnostics.framesAccepted)},
            {QStringLiteral("rejectBadFcs"), double(m_lastDiagnostics.rejectBadFcs)},
            {QStringLiteral("rejectTooShort"), double(m_lastDiagnostics.rejectTooShort)},
            {QStringLiteral("rejectMalformed"), double(m_lastDiagnostics.rejectMalformed)},
        };
        QJsonObject out{{QStringLiteral("ok"), true},
                        {QStringLiteral("modem"), modem},
                        {QStringLiteral("demod"), demod}};
        if (m_digi)
            out.insert(QStringLiteral("digi"), digiAutomationStatus());
        return out;
    }

    // ── link ────────────────────────────────────────────────────────────────
    if (!m_terminal)
        return automationError(QStringLiteral("terminal is unavailable"));

    if (action == QLatin1String("connect")) {
        if (!m_terminal->hasMyCall())
            return automationError(QStringLiteral(
                "set MYCALL before connecting (Terminal tab, or `link mycall`)"));
        if (m_terminal->isConnected() || m_terminal->isConnecting())
            return automationError(QStringLiteral("already %1 to %2 — disconnect first")
                .arg(m_terminal->isConnected() ? QStringLiteral("connected")
                                               : QStringLiteral("connecting"),
                     m_terminal->peerCall()));
        if (value.isEmpty())
            return automationError(QStringLiteral(
                "link connect needs a callsign: link connect <call> [via <digi>[,<digi>]]"));
        // The terminal's own command parser handles VIA paths and callsign
        // validation. Make sure we are at the command prompt first, or the line
        // would be sent to a peer as data instead of being interpreted.
        m_terminal->enterCommandMode();
        if (!controller || !input.valid() || !setTxProgram(TxProgram::Terminal, true, controller, input)) {
            return automationError(QStringLiteral("terminal transmit authorization is unavailable"));
        }
        m_terminal->submitLine(QStringLiteral("CONNECT %1").arg(value));
        if (!m_terminal->isConnected() && !m_terminal->isConnecting()) {
            // The parser rejected it (bad callsign / bad digipeater); it has
            // already explained why in the transcript.
            return automationError(QStringLiteral(
                "connect to '%1' was rejected — see the terminal transcript").arg(value));
        }
    } else if (action == QLatin1String("disconnect")) {
        const ProgramInput& program = m_txPrograms[static_cast<std::size_t>(TxProgram::Terminal)];
        if (!controller || !controller->sameController(program.controller) || !program.root.valid()) {
            return automationError(QStringLiteral("terminal belongs to another controller"));
        }
        if (!m_terminal->isConnected() && !m_terminal->isConnecting())
            return automationError(QStringLiteral("not connected"));
        m_terminal->disconnectLink();
    } else if (action == QLatin1String("mycall")) {
        if (value.isEmpty()) {
            return automationError(QStringLiteral("link mycall needs a callsign"));
        }
        m_terminal->setMyCall(value.trimmed().toUpper());
        if (!m_terminal->hasMyCall()) {
            return automationError(QStringLiteral("invalid callsign '%1'").arg(value));
        }
        applyTerminalConfigFromTerminal(true);
    } else if (action == QLatin1String("listen") || action == QLatin1String("alias")) {
        // The mailbox cannot be enabled without a valid listen callsign, so a
        // soak script has to be able to set one.
        if (!m_pms)
            return automationError(QStringLiteral("mailbox is unavailable"));
        const bool isAlias = (action == QLatin1String("alias"));
        QLineEdit* field = isAlias ? m_pmsAliasCall : m_pmsListenCall;
        if (!field)
            return automationError(QStringLiteral("mailbox callsign field is unavailable"));
        field->setText(value.trimmed().toUpper());
        applyPmsConfigFromUi(true);
        if (!isAlias && !m_pms->hasValidAddress()) {
            return automationError(QStringLiteral(
                "invalid mailbox listen callsign '%1'").arg(value));
        }
    } else if (action == QLatin1String("pms")) {
        const QString state = value.trimmed().toLower();
        if (state != QLatin1String("on") && state != QLatin1String("off"))
            return automationError(QStringLiteral("link pms expects on or off"));
        if (!m_pmsEnable || !m_pms)
            return automationError(QStringLiteral("mailbox control is unavailable"));
        const bool on = (state == QLatin1String("on"));
        if (!controller || (on && !input.valid())) {
            return automationError(QStringLiteral("mailbox transmit authorization is unavailable"));
        }
        {
            const QSignalBlocker blocker(m_pmsEnable);
            m_pmsEnable->setChecked(on);
        }
        setPmsEnabled(on, true, controller, input);
        // The mailbox refuses to come up without a valid listen callsign and
        // silently unchecks itself. Verify the state actually took, so the verb
        // cannot report success for a mailbox that is not listening.
        if (m_pms->isEnabled() != on) {
            return automationError(QStringLiteral(
                "mailbox refused to turn %1%2")
                .arg(on ? QStringLiteral("on") : QStringLiteral("off"),
                     on && !m_pms->hasValidAddress()
                         ? QStringLiteral(" — set a listen callsign first "
                                          "(`link listen <call>`)")
                         : QStringLiteral(" — see the AetherModem system log")));
        }
    } else if (!action.isEmpty() && action != QLatin1String("status")) {
        return automationError(QStringLiteral(
            "unknown link action '%1' "
            "(status|connect|disconnect|mycall|listen|alias|pms)").arg(action));
    }

    QJsonObject terminal{
        {QStringLiteral("myCall"), m_terminal->myCall()},
        {QStringLiteral("mode"), m_terminal->mode() == TncTerminal::Mode::Converse
                                     ? QStringLiteral("converse") : QStringLiteral("command")},
        {QStringLiteral("connected"), m_terminal->isConnected()},
        {QStringLiteral("connecting"), m_terminal->isConnecting()},
        {QStringLiteral("peer"), m_terminal->peerCall()},
        {QStringLiteral("summary"), m_terminal->statusSummary()},
        {QStringLiteral("txBytes"), double(m_terminal->txBytes())},
        {QStringLiteral("rxBytes"), double(m_terminal->rxBytes())},
    };
    if (const Ax25Connection* link = m_terminal->link())
        terminal.insert(QStringLiteral("link"), linkSnapshot(*link));

    QJsonObject pms;
    if (m_pms) {
        pms = QJsonObject{
            {QStringLiteral("enabled"), m_pms->isEnabled()},
            {QStringLiteral("listen"), m_pms->listenCallsign()},
            {QStringLiteral("alias"), m_pms->aliasCallsign()},
            {QStringLiteral("callerConnected"), m_pms->isCallerConnected()},
            {QStringLiteral("caller"), m_pms->connectedCaller()},
            {QStringLiteral("messages"), m_pms->messageCount()},
            {QStringLiteral("idleTimeoutMs"), m_pms->sessionIdleTimeoutMs()},
            {QStringLiteral("timing"), m_pms->linkSummary()},
        };
        if (const Ax25Connection* link = m_pms->link())
            pms.insert(QStringLiteral("link"), linkSnapshot(*link));
    }

    return QJsonObject{{QStringLiteral("ok"), true},
                       {QStringLiteral("terminal"), terminal},
                       {QStringLiteral("pms"), pms}};
}

std::array<int, 5> Ax25HfPacketDecodeDialog::linkTimingInputs() const
{
    return {m_shimConfig.baud, m_txTailMs, m_shimConfig.txPreambleFlags,
            m_terminal ? m_terminal->retryOverrideSecs() : 0,
            m_terminal ? m_terminal->paclenOverride() : 0};
}

void Ax25HfPacketDecodeDialog::applyLinkTimingProfile()
{
    m_linkTimingInputs = linkTimingInputs();
    // Our own keying overhead is dead air on every transmission, so it is part
    // of the round-trip budget the timers are sized from.
    const int txOverheadMs = kTxLeadMs + kTxDaxSettleMs + m_txTailMs;
    const ax25::LinkTimingProfile profile = ax25LinkTimingForConfig(m_shimConfig, txOverheadMs);

    if (m_terminal)
        m_terminal->setLinkProfile(profile);
    if (m_pms)
        m_pms->setLinkProfile(profile);
    if (m_agwpe) {
        // The AGWPE link follows the terminal's paclen override (64 bytes
        // helps on an IC-705 over WiFi); otherwise it derives from the profile.
        m_agwpe->setLinkProfile(profile,
            m_terminal && m_terminal->paclenOverride() != kTerminalAutoTiming
                ? m_terminal->paclenOverride() : 0);
    }

    // Operator overrides win over the model, but only where one was actually set.
    if (m_terminal) {
        if (m_terminal->retryOverrideSecs() != kTerminalAutoTiming) {
            m_terminal->setRetryTimeoutMs(m_terminal->retryOverrideSecs() * 1000);
        }
        if (m_terminal->paclenOverride() != kTerminalAutoTiming) {
            m_terminal->setPaclen(m_terminal->paclenOverride());
        }
    }

    if (m_log && m_terminal) {
        const QString summary = QStringLiteral(
            "Link timing for %1 baud: T1 %2 ms%3, paclen %4%5, T3 %6 s "
            "(modelled round trip %7 ms).")
            .arg(profile.baud)
            .arg(m_terminal->recommendedRetryTimeoutMs())
            .arg(m_terminal->retryOverrideSecs() != kTerminalAutoTiming
                     ? QStringLiteral(" (overridden to %1 ms)")
                           .arg(m_terminal->retryOverrideSecs() * 1000)
                     : QString())
            .arg(m_terminal->recommendedPaclen())
            .arg(m_terminal->paclenOverride() != kTerminalAutoTiming
                     ? QStringLiteral(" (overridden to %1)").arg(m_terminal->paclenOverride())
                     : QString())
            .arg(m_terminal->idlePollMs() / 1000)
            .arg(m_terminal->expectedRoundTripMs());
        if (summary != m_lastLinkTimingSummary) {
            m_lastLinkTimingSummary = summary;
            appendSystemLine(summary);
        }
    }
}

void Ax25HfPacketDecodeDialog::overrideImpossibleT1ForProfile()
{
    if (!m_terminal) {
        return;
    }
    const int overrideMs = m_terminal->retryOverrideSecs() * 1000;
    if (overrideMs == 0) {
        return; // already Auto
    }
    const int modelRttMs = m_terminal->expectedRoundTripMs();
    if (overrideMs >= modelRttMs) {
        return; // aggressive, perhaps, but not impossible — leave it alone
    }

    // Below the modelled round trip T1 always expires before the ack can arrive,
    // so the link dies at N2. Override the link only; the operator's stored value
    // stays (it may suit another profile) and applies again on switching back.
    // Back to automatic timing, so route and round-trip adaptation keep working.
    m_terminal->link()->applyRecommendedTimers();
    appendSystemLine(QStringLiteral(
        "Retry timeout of %1 s is shorter than this profile's %2 ms round trip — "
        "every frame would time out before the ack could arrive. Using %3 ms for "
        "this profile; your setting is unchanged and applies again on a profile "
        "where it fits.")
        .arg(overrideMs / 1000)
        .arg(modelRttMs)
        .arg(m_terminal->recommendedRetryTimeoutMs()));
}

void Ax25HfPacketDecodeDialog::setDecodeEnabled(bool enabled)
{
    (void)setTxProgram(TxProgram::Receive, enabled);
    applyDecodeEnabled(enabled);
}

void Ax25HfPacketDecodeDialog::setDecodeEnabledForAutomation(bool enabled,
    const std::shared_ptr<TxController>& controller, const TxController::Input& input)
{
    if (!m_enableDecode || m_enableDecode->isChecked() == enabled) { return; }
    if (enabled && controller && input.valid()) {
        (void)setTxProgram(TxProgram::Receive, true, controller, input);
    }
    {
        const QSignalBlocker blocker(m_enableDecode);
        m_enableDecode->setChecked(enabled);
    }
    applyDecodeEnabled(enabled);
}

void Ax25HfPacketDecodeDialog::enableDecodeForProgram(TxProgram kind)
{
    if (!m_enableDecode || m_enableDecode->isChecked()) { return; }
    const ProgramInput program = m_txPrograms[static_cast<std::size_t>(kind)];
    if (!program.root.valid()) { return; }
    (void)setTxProgram(TxProgram::Receive, true, program.controller, program.root);
    {
        const QSignalBlocker blocker(m_enableDecode);
        m_enableDecode->setChecked(true);
    }
    applyDecodeEnabled(true);
}

void Ax25HfPacketDecodeDialog::applyDecodeEnabled(bool enabled)
{
    const QPointer<Ax25HfPacketDecodeDialog> guard(this);
    // Retire receive work before any callback from shutdown/control cleanup.
    if (m_receive) { m_receive->setEnabled(enabled); }
    if (!guard) { return; }
    // Receive only: the monitor follows the tap and holds no TX program.
    if (m_data2gPage) { m_data2gPage->setModemEnabled(enabled && m_receive != nullptr); }
    if (!enabled) {
        for (std::size_t i = 0; i < m_txPrograms.size(); ++i) {
            (void)setTxProgram(static_cast<TxProgram>(i), false);
        }
        m_aprsMessenger->cancelPendingTransmissions();
    }
    if (!enabled && m_digi) { m_digi->setEnabled(false); }
    if (!enabled && m_terminal) { m_terminal->setConokEnabled(false); }
    if (enabled) {
        m_lastDiagnostics = {};
        m_enabledUtc = QDateTime::currentDateTimeUtc();
        m_lastDiagnosticsUtc = {};
        m_lastNoAudioNoticeUtc = {};
        m_lastActivityHdlc = 0;
        m_lastActivityAccepted = 0;
        appendSystemLine(QStringLiteral(
            "Modem enabled. Waiting for selected receive audio converted to 24 kHz mono."));
    } else {
        if (m_captureActive)
            finishAudioCapture(false);

        // Switching the modem off must stop the RADIO, not just the decoder.
        // Previously this stopped only the RX tap: an in-flight transmission
        // kept keying, the TX queue kept draining, and a connected-mode session
        // kept running its T1 retransmits — so a stuck link went on transmitting
        // long after the operator had switched the modem off, while the terminal
        // still showed "Connected" to a peer it could no longer hear. Keying a
        // transmitter the operator has just disabled is exactly what Principle VI
        // forbids, and being deaf makes every one of those transmissions futile.
        if (m_csmaTimer) {
            m_csmaTimer->stop();
        }
        if (m_txActive || m_txPendingStream)
            finishTransmit(true, QStringLiteral("modem disabled"));
        if (!m_digi->isEmpty()) {
            appendSystemLine(QStringLiteral(
                "Dropping %1 queued TX frame(s): the modem is off.")
                .arg(m_digi->size()));
            dropAllQueuedTx();
        }
        m_kissTxBusyRetries = 0;
        // Drop both connected-mode sessions silently — a graceful DISC would
        // key the transmitter we were just told to stop using, and the peer
        // cannot be heard anyway. This is also what clears the terminal's
        // Connect state, which used to survive the modem being switched off.
        if (m_terminal)
            m_terminal->reset();
        if (m_pms)
            m_pms->dropLink();
        // ...and the AGWPE session, with its queued frames.
        if (m_agwpe)
            m_agwpe->modemTurnedOff();

        m_lastDiagnostics = {};
        m_lastDiagnosticsUtc = {};
        m_lastActivityHdlc = 0;
        m_lastActivityAccepted = 0;
        appendSystemLine(QStringLiteral("Modem disabled. RX tap stopped, TX stopped, "
                                        "any connected session dropped."));
    }
    refreshStatus();
    refreshTerminalStatus();
    refreshPmsStatus();
}

void Ax25HfPacketDecodeDialog::handleDecodedFrame(
    const Ax25DecodedFrame& frame, const Ax25ReceiveContext& context)
{
    const QPointer<Ax25HfPacketDecodeDialog> guard(this);
    const auto current = [&] { return guard && context.current(); };
    if (!current()) { return; }
    if (frame.fcsOk) {
        m_digi->noteFrameReceived(m_csmaClock.elapsed());
    }
    appendFrame(frame, context);
    if (!current()) { return; }
#ifdef HAVE_MQTT
    publishFrameMqtt(frame);
    if (!current()) { return; }
#endif
    if (m_kissServer && m_kissServer->isListening() && !frame.ax25FrameNoFcs.isEmpty()) {
        m_kissServer->broadcastAx25Frame(frame.ax25FrameNoFcs);
        if (!current()) { return; }
        ++m_kissRxCount;
        refreshTncStatus();
        if (!current()) { return; }
    }
    if (frame.ax25FrameNoFcs.isEmpty()) { return; }
    if (auto decoded = ax25::Frame::decode(frame.ax25FrameNoFcs)) {
        if (m_heard) { m_heard->record(*decoded); }
        if (!current()) { return; }
        if (auto packet = aprs::parseFrame(*decoded)) {
            if (m_aprsStations) { m_aprsStations->record(*packet); }
            if (!current()) { return; }
            if (m_aprsMessenger) { m_aprsMessenger->onPacket(*packet); }
            if (!current()) { return; }
        }
        if (frame.fcsOk && m_enableDecode && m_enableDecode->isChecked()) {
            m_digi->receiveFrame(frame.ax25FrameNoFcs);
            if (!current()) { return; }
        }
    }
    // An AGWPE session's frames go to that session only: an idle mailbox (or
    // any idle listener) answering them with DM would tear the session down.
    if (m_agwpe && m_agwpe->offerFrame(frame.ax25FrameNoFcs, frame.fcsOk))
        return;
    // With a shared callsign the mailbox alone answers a TEST, so we key once.
    const auto onAir = ax25::Frame::decode(frame.ax25FrameNoFcs);
    const bool mailboxAnswers = onAir && onAir->type == ax25::FrameType::TEST
        && m_pms && m_pms->answersTo(onAir->dest);
    if (m_pms) { m_pms->onAirFrame(frame.ax25FrameNoFcs); }
    if (!current()) { return; }
    if (m_terminal) {
        if (m_terminal->isMonitorEnabled()) {
            m_terminal->onMonitorFrame(formatMonitorLine(frame));
        }
        if (!mailboxAnswers) {
            m_terminal->onAirFrame(frame.ax25FrameNoFcs);
        }
    }
}

void Ax25HfPacketDecodeDialog::handleRxAudio(
    const QByteArray& monoFloat32Pcm, int sampleRate, const Ax25ReceiveContext& context)
{
    const QPointer<Ax25HfPacketDecodeDialog> guard(this);
    const auto current = [&] { return guard && context.current(); };
    if (!current()) { return; }
    if (m_captureActive && !monoFloat32Pcm.isEmpty()) {
        if (m_captureSampleRate == 0) {
            m_captureSampleRate = sampleRate;
            m_captureTargetBytes = static_cast<qsizetype>(sampleRate)
                * kAudioCaptureSeconds
                * static_cast<qsizetype>(sizeof(float));
            appendSystemLine(QStringLiteral("Audio capture armed: %1 seconds at %2 Hz.")
                .arg(kAudioCaptureSeconds)
                .arg(sampleRate));
            if (!current() || !m_captureActive) { return; }
        }

        if (sampleRate != m_captureSampleRate) {
            appendSystemLine(QStringLiteral("Audio capture cancelled: sample rate changed from %1 to %2 Hz.")
                .arg(m_captureSampleRate)
                .arg(sampleRate));
            if (!current() || !m_captureActive) { return; }
            finishAudioCapture(false);
        } else {
            const qsizetype remaining = m_captureTargetBytes - m_capturePcm.size();
            if (remaining > 0)
                m_capturePcm.append(monoFloat32Pcm.constData(),
                                    static_cast<qsizetype>(std::min<qsizetype>(remaining, monoFloat32Pcm.size())));
            if (m_capturePcm.size() >= m_captureTargetBytes)
                finishAudioCapture(true);
        }
    }

}

void Ax25HfPacketDecodeDialog::startAudioCapture()
{
    if (!m_enableDecode || !m_enableDecode->isChecked()) {
        appendSystemLine(QStringLiteral("Enable the modem before starting an RX audio capture."));
        return;
    }

    const QPointer<Ax25HfPacketDecodeDialog> guard(this);
    if (m_receive) { m_receive->reset(); }
    if (!guard) { return; }
    m_capturePcm.clear();
    m_captureId = makeAx25AudioCaptureId();
    m_captureSampleRate = 0;
    m_captureTargetBytes = 0;
    m_captureTxSequence = 0;
    m_captureIcomPostResampleActive = false;
    m_captureActive = true;
    m_lastDiagnostics = {};
    m_lastDiagnosticsUtc = {};
    m_lastActivityHdlc = 0;
    m_lastActivityAccepted = 0;
    if (m_packetActivity)
        m_packetActivity->reset();
    if (m_captureButton)
        m_captureButton->setText(QStringLiteral("Cancel Capture"));
    appendSystemLine(QStringLiteral("Decoder state reset for RX audio capture."));
    if (!guard) { return; }
    appendSystemLine(QStringLiteral(
        "Starting %1 second RX/TX audio capture (%2); transmit several packets now.")
        .arg(kAudioCaptureSeconds)
        .arg(m_captureId));
}

void Ax25HfPacketDecodeDialog::finishAudioCapture(bool save)
{
    const QPointer<Ax25HfPacketDecodeDialog> guard(this);
    finishIcomPostResampleCapture();
    if (!guard) { return; }
    const QByteArray capture = m_capturePcm;
    const QString captureId = m_captureId;
    const int sampleRate = m_captureSampleRate;
    m_capturePcm.clear();
    m_captureId.clear();
    m_captureSampleRate = 0;
    m_captureTargetBytes = 0;
    m_captureTxSequence = 0;
    m_captureActive = false;
    if (m_captureButton)
        m_captureButton->setText(QStringLiteral("Capture 3m"));

    if (!save) {
        appendSystemLine(QStringLiteral(
            "RX audio capture cancelled; completed TX debug files were retained."));
        return;
    }

    const QString path = ax25AudioCapturePath(
        Ax25AudioCaptureStage::Rx, captureId);
    QString error;
    if (!writeAx25Float32Wav(path, capture, sampleRate, 1, &error)) {
        appendSystemLine(QStringLiteral("RX audio capture failed: %1 (%2).")
            .arg(path, error));
        return;
    }

    appendSystemLine(QStringLiteral("RX audio capture saved: %1.")
        .arg(path));
}

void Ax25HfPacketDecodeDialog::captureGeneratedTxAudio(
    const Ax25TransmitResult& tx)
{
    if (!m_captureActive || m_captureId.isEmpty()
        || tx.stereoFloat32Pcm.isEmpty()) {
        return;
    }

    finishIcomPostResampleCapture();
    ++m_captureTxSequence;
    const QString generatedPath = ax25AudioCapturePath(
        Ax25AudioCaptureStage::TxGenerated,
        m_captureId,
        m_captureTxSequence);
    QString error;
    if (writeAx25Float32Wav(generatedPath, tx.stereoFloat32Pcm,
                            tx.sampleRate, 2, &error)) {
        appendSystemLine(QStringLiteral("Generated TX audio capture saved: %1.")
            .arg(generatedPath));
    } else {
        appendSystemLine(QStringLiteral("Generated TX audio capture failed: %1 (%2).")
            .arg(generatedPath, error));
    }

    // Namespace, not family (#5262 M1): the verb below lives in the icom
    // namespace, so the gate asks whether this backend declares it.
    if (!m_radio || !m_radio->backendDeclaresExtension(QStringLiteral("icom"))) {
        return;
    }

    QVariantMap args;
    args.insert(QStringLiteral("captureId"), m_captureId);
    args.insert(QStringLiteral("packetSequence"), m_captureTxSequence);
    m_radio->invokeBackendExtension(
        QStringLiteral("icom"),
        QStringLiteral("debug.ax25.capture.begin"),
        0,
        args);
    m_captureIcomPostResampleActive = true;
    appendSystemLine(QStringLiteral("Icom post-resample TX capture armed: %1.")
        .arg(ax25AudioCapturePath(
            Ax25AudioCaptureStage::TxIcomPostResample,
            m_captureId,
            m_captureTxSequence)));
}

void Ax25HfPacketDecodeDialog::finishIcomPostResampleCapture()
{
    if (!m_captureIcomPostResampleActive) {
        return;
    }
    if (m_radio) {
        m_radio->invokeBackendExtension(
            QStringLiteral("icom"),
            QStringLiteral("debug.ax25.capture.end"));
    }
    m_captureIcomPostResampleActive = false;
}

void Ax25HfPacketDecodeDialog::startTransmitFromUi()
{
    if (!m_txText)
        return;
    startTransmit(m_txText->text());
}

bool Ax25HfPacketDecodeDialog::setTxProgram(TxProgram program, bool enabled,
    const std::shared_ptr<TxController>& controller, const TxController::Input& input)
{
    ProgramInput& stored = m_txPrograms[static_cast<std::size_t>(program)];
    if (enabled && program == TxProgram::Terminal && !m_terminal->isConnected()
        && !m_terminal->isConnecting() && !m_terminal->isConokEnabled()
        && m_terminal->link()->state() == Ax25Connection::State::Disconnected) {
        // A completed link cannot monopolize the next explicit connect. Any
        // final queued frame retains its previous root; do not re-authorize it
        // with the next program or cancel its normal protocol tail here.
        stored = {};
    }
    if (controller && stored.root.valid() && !controller->sameController(stored.controller)) {
        return false;
    }
    if (enabled) {
        const std::shared_ptr<TxController> owner = controller ? controller
            : m_radio ? m_radio->localTxController() : nullptr;
        if (!owner || !owner->valid() || !owner->belongsTo(m_radio)) {
            return false;
        }
        if (stored.root.valid()) {
            return owner->sameController(stored.controller);
        }
        const TxController::Input root = controller ? input
            : owner->captureProgram(TxController::Activity::Mox);
        if (m_radio && !txAudioBypassesDax()) {
            m_radio->noteDaxTxInput(root.request());
        }
        if (!root.valid() || !root.belongsTo(m_radio)) {
            return false;
        }
        stored = {owner, root};
    } else {
        const ProgramInput previous = std::exchange(stored, {});
        const QPointer<Ax25HfPacketDecodeDialog> self(this);
        previous.root.stop();
        if (!self) { return false; }
        if (m_txRequest.derivedFrom(previous.root.request())) {
            finishTransmit(true, QStringLiteral("original modem program was cancelled"), true);
        }
        if (!self) { return false; }
    }
    const TxCoordinator::Request request = stored.root.request();
    switch (program) {
    case TxProgram::Receive: m_aprsMessenger->setReceiveProgram(request); break;
    case TxProgram::Beacon: m_aprsBeacon->setTransmitProgram(request); break;
    case TxProgram::Digi: m_digi->setTransmitProgram(request); break;
    case TxProgram::Pms: m_pms->setTransmitProgram(request); break;
    case TxProgram::Terminal: m_terminal->setTransmitProgram(request); break;
    case TxProgram::Count: return false;
    }
    return true;
}

void Ax25HfPacketDecodeDialog::setDigiEnabled(bool enabled,
    const std::shared_ptr<TxController>& controller, const TxController::Input& input)
{
    if (!setTxProgram(TxProgram::Digi, enabled, controller, input)) {
        const QSignalBlocker blocker(m_digiEnable);
        m_digiEnable->setChecked(m_digi->isEnabled());
        return;
    }
    {
        const QSignalBlocker blocker(m_digiEnable);
        m_digiEnable->setChecked(enabled);
    }
    applyDigiConfigFromUi(true);
    if (m_digiEnable->isChecked() && m_enableDecode && !m_enableDecode->isChecked()) {
        appendSystemLine(QStringLiteral("Enabling the modem for the fill-in digipeater."));
        enableDecodeForProgram(TxProgram::Digi);
    }
    refreshDigiStatus();
}

void Ax25HfPacketDecodeDialog::configureTxActions()
{
    const auto noteDaxInput = [this](const TxCoordinator::Request& input) {
        if (m_radio && !txAudioBypassesDax()) {
            m_radio->noteDaxTxInput(input);
        }
    };
    registerModemReceiveAction(m_enableDecode, [this](bool enabled,
        const std::shared_ptr<TxController>& controller, const TxController::Input& input) {
        setDecodeEnabledForAutomation(enabled, controller, input);
    }, noteDaxInput);
    registerModemReceiveAction(m_tncEnable, [this](bool enabled,
        const std::shared_ptr<TxController>& controller, const TxController::Input& input) {
        if (m_tncEnable->isChecked() == enabled) { return; }
        if (enabled) {
            setDecodeEnabledForAutomation(true, controller, input);
            configureTncAuthority(false, controller, input);
        }
        {
            const QSignalBlocker blocker(m_tncEnable);
            m_tncEnable->setChecked(enabled);
        }
        setTncEnabled(enabled, true);
    }, noteDaxInput);
    auto checkedValue = [](QCheckBox* box, const QString& action, const QString& value) {
        const QString normalized = value.trimmed().toLower();
        return action == QLatin1String("setChecked")
            ? normalized == QLatin1String("true") || normalized == QLatin1String("1")
                || normalized == QLatin1String("on") || normalized == QLatin1String("yes")
            : !box->isChecked();
    };
    for (const auto& entry : {std::pair{m_aprsBeaconEnable, TxProgram::Beacon},
                             std::pair{m_pmsEnable, TxProgram::Pms}}) {
        QCheckBox* box = entry.first;
        const TxProgram kind = entry.second;
        registerTxKeyingAction(box, [this, box, kind, checkedValue](const std::shared_ptr<TxController>& controller,
                const QString& action, const QString& value) -> TxKeyingAction::Prepared {
            const ProgramInput& program = m_txPrograms[static_cast<std::size_t>(kind)];
            if (!controller->belongsTo(m_radio) || (program.root.valid() && !controller->sameController(program.controller))
                || (action != QLatin1String("click") && action != QLatin1String("toggle")
                    && action != QLatin1String("setChecked"))) {
                return {};
            }
            const bool on = checkedValue(box, action, value);
            const TxController::Input input = controller->captureProgram(TxController::Activity::Mox);
            if (on && m_radio && !txAudioBypassesDax()) {
                m_radio->noteDaxTxInput(input.request());
            }
            return [this, box, kind, controller, input, on] {
                if (!setTxProgram(kind, on, controller, input)) { return; }
                {
                    const QSignalBlocker blocker(box);
                    box->setChecked(on);
                }
                if (kind == TxProgram::Pms) {
                    setPmsEnabled(on, true, controller, input);
                } else {
                    applyAprsConfigFromUi(true);
                }
            };
        });
    }
    registerTxKeyingAction(m_aprsMsgSend, [this](const std::shared_ptr<TxController>& controller,
            const QString& action, const QString&) -> TxKeyingAction::Prepared {
        if (action != QLatin1String("click") || !controller->belongsTo(m_radio)) { return {}; }
        const TxController::Input input = controller->captureProgram(TxController::Activity::Mox);
        if (m_radio && !txAudioBypassesDax()) {
            m_radio->noteDaxTxInput(input.request());
        }
        const QString to = m_aprsMsgTo->text().trimmed().toUpper();
        const QString text = m_aprsMsgText->text().trimmed();
        return [this, controller, input, to, text] {
            if (!m_enableDecode->isChecked()) {
                (void)setTxProgram(TxProgram::Receive, true, controller, input);
            }
            applyAprsConfigFromUi(false);
            if (input.valid() && m_aprsMessenger->sendMessage(to, text, input.request())
                && m_aprsMsgText->text().trimmed() == text) {
                m_aprsMsgText->clear();
            }
        };
    });
    registerTxKeyingAction(m_digiBeaconEnable, [this, checkedValue](const std::shared_ptr<TxController>& controller,
            const QString& action, const QString& value) -> TxKeyingAction::Prepared {
        const ProgramInput& program = m_txPrograms[static_cast<std::size_t>(TxProgram::Digi)];
        if (!controller->sameController(program.controller) || !program.root.valid()
            || (action != QLatin1String("click") && action != QLatin1String("toggle")
                && action != QLatin1String("setChecked"))) { return {}; }
        const TxCoordinator::Request input = program.root.request();
        const bool on = checkedValue(m_digiBeaconEnable, action, value);
        return [this, input, on] {
            if (input.valid()) {
                const QSignalBlocker blocker(m_digiBeaconEnable);
                m_digiBeaconEnable->setChecked(on);
                applyDigiConfigFromUi(true);
            }
        };
    });
    registerTxKeyingAction(m_digiEnable, [this](const std::shared_ptr<TxController>& controller,
            const QString& action, const QString& value) -> TxKeyingAction::Prepared {
        if (!controller->belongsTo(m_radio)
            || (action != QLatin1String("click") && action != QLatin1String("toggle")
                && action != QLatin1String("setChecked"))) {
            return {};
        }
        const bool on = action == QLatin1String("setChecked")
            ? value == QLatin1String("true") || value == QLatin1String("1")
                || value == QLatin1String("on") || value == QLatin1String("yes")
            : !m_digiEnable->isChecked();
        const TxController::Input input = controller->captureProgram(TxController::Activity::Mox);
        if (on && m_radio && !txAudioBypassesDax()) {
            m_radio->noteDaxTxInput(input.request());
        }
        return [this, controller, input, on] { setDigiEnabled(on, controller, input); };
    });
    registerTxKeyingAction(m_digiBeaconNow, [this](const std::shared_ptr<TxController>& controller,
            const QString& action, const QString&) -> TxKeyingAction::Prepared {
        const ProgramInput& program = m_txPrograms[static_cast<std::size_t>(TxProgram::Digi)];
        if (action != QLatin1String("click") || !controller->sameController(program.controller) || !program.root.valid()) {
            return {};
        }
        const TxCoordinator::Request input = program.root.request();
        return [this, input] {
            if (input.valid()) {
                applyDigiConfigFromUi(false);
                m_digi->sendBeaconNow();
            }
        };
    });
    registerTxKeyingAction(m_aprsBeaconNow, [this](const std::shared_ptr<TxController>& controller,
            const QString& action, const QString&) -> TxKeyingAction::Prepared {
        if (action != QLatin1String("click") || !controller->belongsTo(m_radio)) {
            return {};
        }
        const TxController::Input input = controller->captureProgram(TxController::Activity::Mox);
        if (m_radio && !txAudioBypassesDax()) {
            m_radio->noteDaxTxInput(input.request());
        }
        return [this, controller, input] {
            if (!m_enableDecode->isChecked()) {
                (void)setTxProgram(TxProgram::Receive, true, controller, input);
            }
            applyAprsConfigFromUi(false);
            m_aprsBeacon->sendNow(input.request());
        };
    });
}

void Ax25HfPacketDecodeDialog::startTransmit(const QString& text)
{
    if (m_radio && !m_txProducer.valid()) {
        m_txProducer = m_radio->registerTxProducer(this);
    }
    const TxCoordinator::Request input = m_txProducer.request();
    if (m_radio && !txAudioBypassesDax()) {
        m_radio->noteDaxTxInput(input);
    }
    startTransmit(text, input);
}

void Ax25HfPacketDecodeDialog::startTransmit(const QString& text, TxCoordinator::Request input)
{
    if (!input.valid()) {
        appendSystemLine(QStringLiteral("TX unavailable: original input authorization ended."));
        return;
    }
    if (m_txActive || m_txPendingStream) {
        appendSystemLine(QStringLiteral("TX already in progress."));
        return;
    }
    if (!m_audio || !m_radio) {
        appendSystemLine(QStringLiteral("TX unavailable: audio engine or radio model is not ready."));
        return;
    }
    if (m_radio->isRadioTransmitting() || m_radio->transmitModel().isTransmitting()) {
        appendSystemLine(QStringLiteral("TX unavailable: radio is already transmitting."));
        return;
    }

    Ax25TransmitResult tx = ax25BuildTransmitAudio(m_shimConfig, text, defaultTransmitSource());
    if (!tx.ok) {
        appendSystemLine(QStringLiteral("TX packetization failed: %1.").arg(tx.error));
        qCWarning(lcAx25).noquote() << "AX.25 TX packetization failed:" << tx.error;
        return;
    }
    beginTransmission(tx, false, input);
}

void Ax25HfPacketDecodeDialog::beginTransmission(const Ax25TransmitResult& tx, bool fromKiss,
                                                TxCoordinator::Request input)
{
    // Identifies this transmission to any deferred work armed on its behalf
    // (see armTxStreamWaitTimeout).
    ++m_txGeneration;
    m_txRequest = input;
    if (m_radio && !txAudioBypassesDax()) {
        m_radio->noteDaxTxInput(m_txRequest);
    }
    if (!m_txRequest.valid()) {
        finishTransmit(true, QStringLiteral("transmit producer is unavailable"));
        return;
    }
    m_txFromKiss = fromKiss;
    if (!fromKiss) { m_txFromDigi = false; }
    m_pendingTx = tx;
    m_txPcm = tx.stereoFloat32Pcm;
    m_txOffsetBytes = 0;
    m_txChunkIndex = 0;
    m_txAudioStartArmed = false;
    m_txAwaitingAudioFinish = false;
    const qsizetype chunkBytes = static_cast<qsizetype>(tx.sampleRate)
        * kTxChunkMs / 1000
        * 2
        * static_cast<qsizetype>(sizeof(float));
    m_txChunkCount = chunkBytes > 0
        ? static_cast<int>((m_txPcm.size() + chunkBytes - 1) / chunkBytes)
        : 0;

    captureGeneratedTxAudio(tx);

    appendSystemLine(QStringLiteral(
        "TX packetized (%1): %2 > %3%4, %5 payload bytes, %6 frame bytes, %7 bits, %8 s, RMS %9 dBFS, peak %10 dBFS.")
        .arg(fromKiss ? QStringLiteral("KISS") : QStringLiteral("text"),
             tx.frame.source.isEmpty() ? QStringLiteral("?") : tx.frame.source,
             tx.frame.destination.isEmpty() ? QStringLiteral("?") : tx.frame.destination,
             tx.frame.path.isEmpty()
                 ? QString()
                 : QStringLiteral(" via %1").arg(tx.frame.path.join(QStringLiteral(","))))
        .arg(tx.frame.payload.size())
        .arg(tx.frameBytes)
        .arg(tx.bitCount)
        .arg(tx.durationSeconds, 0, 'f', 2)
        .arg(tx.rmsDbfs, 0, 'f', 1)
        .arg(tx.peakDbfs, 0, 'f', 1));

    // A host-modulating backend (HL2) runs the modulator on this host: there is
    // no DAX stream to create, and asking for one is worse than pointless. Its
    // command sink drops `stream create type=dax_tx`, the create fails in the
    // same millisecond, and ensureDaxTxStream() has already returned true
    // optimistically — so the failure was only ever logged and this TX waited
    // for a stream that could never arrive. Observed 2026-07-31 on the HL2:
    // PTT never keyed, 181 audio chunks never sent, and the 11 frames queued
    // behind it were dropped when the window closed. Same lesson the WSPR
    // beacon learned in RadioModel::prepareWsprTransmit().
    if (!txAudioBypassesDax() && !m_radio->daxTxStreamReady()) {
        m_txPendingStream = true;
        refreshTransmitControls();
        appendSystemLine(QStringLiteral("Requesting DAX TX stream for AetherModem TX."));
        qCInfo(lcAx25) << "AX.25 TX requesting DAX TX stream";
        if (!m_radio->ensureDaxTxStream(DaxTxRequestReason::AetherModemAx25Tx)) {
            finishTransmit(true, QStringLiteral("DAX TX stream policy rejected stream creation"));
            return;
        }
        // The create reply is asynchronous and its failure path only logs, so
        // nothing else would ever end this wait. Fail fast instead of hanging
        // the queue behind a stream that is not coming.
        armTxStreamWaitTimeout();
        return;
    }

    beginTransmitWhenReady();
}

bool Ax25HfPacketDecodeDialog::txAudioBypassesDax() const
{
    if (!m_radio)
        return false;
    const RadioCapabilities caps = m_radio->backendCapabilities();

    // The question is "does TX audio bypass DAX?", not "who modulates": HL2
    // host-modulates, and seam backends (e.g. Icom, hostModulates false) take TX
    // audio over the seam. Requesting a DAX TX stream for either waits on a stream
    // that never arrives, so PTT never keys. Both callers ask this, so OR it here.
    return caps.hostModulates || caps.takesTxAudioOverSeam;
}

void Ax25HfPacketDecodeDialog::armTxStreamWaitTimeout()
{
    // Stamp the transmission this timer belongs to. Keying only on
    // m_txPendingStream would let TX #1's timer kill TX #2 if #1 ends and #2
    // starts pending inside the same 5 s — reachable with a KISS queue draining
    // back to back — and the failure message would be untrue of the transmit it
    // aborted.
    QTimer::singleShot(kTxStreamWaitTimeoutMs, this, [this, gen = m_txGeneration] {
        if (!m_txPendingStream || gen != m_txGeneration)
            return; // the stream arrived, or this belongs to an earlier transmit
        finishTransmit(true, QStringLiteral(
            "DAX TX stream did not arrive within %1 ms — this radio may have no "
            "DAX transport").arg(kTxStreamWaitTimeoutMs));
    });
}

#ifdef HAVE_MQTT
void Ax25HfPacketDecodeDialog::setMqttClient(MqttClient* mqtt)
{
    if (m_mqtt == mqtt)
        return;
    if (m_mqtt)
        disconnect(m_mqtt, &MqttClient::messageReceived,
                   this, &Ax25HfPacketDecodeDialog::handleMqttMessage);
    m_mqtt = mqtt;
    if (m_mqtt)
        connect(m_mqtt, &MqttClient::messageReceived,
                this, &Ax25HfPacketDecodeDialog::handleMqttMessage);
}

void Ax25HfPacketDecodeDialog::publishFrameMqtt(const Ax25DecodedFrame& frame)
{
    if (!m_mqtt)
        return;
    if (!isMqttTopicEnabled(QString::fromLatin1(kAx25RxTopic)))
        return;
    QString display = frame.source + QStringLiteral(">") + frame.destination;
    if (!frame.path.isEmpty())
        display += QStringLiteral(",") + frame.path.join(QStringLiteral(","));
    display += QStringLiteral(":")
        + (frame.payloadText.isEmpty() ? frame.payloadHex : frame.payloadText);
    QJsonObject obj;
    obj[QStringLiteral("timestamp")] = frame.timestampUtc.toString(Qt::ISODateWithMs);
    obj[QStringLiteral("source")]    = frame.source;
    obj[QStringLiteral("dest")]      = frame.destination;
    if (!frame.path.isEmpty())
        obj[QStringLiteral("path")] = QJsonArray::fromStringList(frame.path);
    obj[QStringLiteral("payload")]   = frame.payloadText.isEmpty() ? frame.payloadHex : frame.payloadText;
    obj[QStringLiteral("display")]   = display;
    obj[QStringLiteral("confidence")] = frame.confidenceOrQuality;
    m_mqtt->publish(QString::fromLatin1(kAx25RxTopic),
                    QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

void Ax25HfPacketDecodeDialog::handleMqttMessage(const QString& topic, const QByteArray& payload)
{
    if (topic != QString::fromLatin1(kAx25TxTopic))
        return;
    if (!isMqttTopicEnabled(QString::fromLatin1(kAx25TxTopic)))
        return;
    startTransmit(QString::fromUtf8(payload).trimmed());
}
#endif


void Ax25HfPacketDecodeDialog::beginTransmitWhenReady()
{
    if (m_txPcm.isEmpty())
        return;
    if (!m_audio || !m_radio) {
        finishTransmit(true, QStringLiteral("audio engine or radio model disappeared before TX"));
        return;
    }
    if (!m_txRequest.valid()) {
        finishTransmit(true, QStringLiteral("original TX request is no longer valid"));
        return;
    }
    const bool bypassesDax = txAudioBypassesDax();
    if (!bypassesDax && !m_radio->daxTxStreamReady()) {
        m_txPendingStream = true;
        refreshTransmitControls();
        return;
    }

    if (m_attachedSlice && !m_attachedSlice->isTxSlice()) {
        appendSystemLine(QStringLiteral("Selecting attached slice %1 for AX.25 TX.")
            .arg(m_attachedSlice->sliceId()));
        m_attachedSlice->setTxSlice(true);
    }
    m_txPendingStream = false;
    m_txActive = true;
    if (m_csmaTimer) {
        m_csmaTimer->stop();
    }
    if (m_receive) {
        // Blank RX DCD during our own transmission so sidetone/mute does not
        // corrupt the channel-busy detector or noise floor as the peer replies.
        m_receive->setTxBlanking(true);
    }
    m_txPreviousAudioDaxMode = m_audio->isDaxTxMode();
    m_txRestoreAudioDaxMode = true;

    // Local DAX TX mode is what keeps the microphone off the wire while we are
    // modulating, so it applies on every family. `transmit dax` does not: it
    // tells a FLEX to take its modulator input from the DAX stream instead of
    // the mic jacks, and a radio with no on-radio modulator has no such choice
    // to make. Setting it on a host-modulating backend is dropped by the
    // command plane anyway, and latching the restore flag for a setting we
    // never changed would hand back a stale value on unkey.
    m_audio->setDaxTxMode(true);
    if (!bypassesDax) {
        m_radio->acquireTransmitDax(RadioModel::DaxTxFlagHolder::Ax25);
    }

    const QString route = bypassesDax
        ? QStringLiteral("host-modulated (no DAX stream)")
        : QStringLiteral("DAX TX stream 0x%1").arg(m_radio->daxTxStreamId(), 0, 16);
    appendSystemLine(QStringLiteral("Keying transmitter for AX.25 TX on %1; %2.")
        .arg(transmitSliceSummary(), route));
    qCInfo(lcAx25).noquote()
        << QStringLiteral("AX.25 TX start route=%1 %2 chunks=%3 daxSettleMs=%4 leadMs=%5 tailMs=%6")
            .arg(bypassesDax ? QStringLiteral("seam/host")
                               : QStringLiteral("dax:0x%1").arg(m_radio->daxTxStreamId(), 0, 16))
            .arg(transmitSliceSummary())
            .arg(m_txChunkCount)
            .arg(kTxDaxSettleMs)
            .arg(kTxLeadMs)
            .arg(activeTxTailMs());

    refreshTransmitControls();
    QTimer::singleShot(kTxDaxSettleMs, this, [this, request = m_txRequest] {
        if (!m_txActive || !request.sameRequest(m_txRequest)) {
            return;
        }
        if (!m_radio) {
            finishTransmit(true, QStringLiteral("radio model disappeared before PTT"));
            return;
        }
        auto& txModel = m_radio->transmitModel();
        // A backend whose keyed state is the radio's own readback (Icom) gets
        // sample zero only after that readback — the command edge is intent.
        const bool waitsForRadioPtt =
            m_radio->backendCapabilities().hasRadioPttReadback;
        const quint64 generation = m_txGeneration;

        disconnectPttConfirmation();
        if (waitsForRadioPtt) {
            // Two sources, because radioTransmittingChanged is change-gated: a
            // radio still reporting keyed from the previous packet (its unkey
            // readback not yet landed) never produces a new true edge, while
            // radioTransmitConfirmed carries every accepted readback including
            // unchanged ones — the same signal TciServer confirms Icom PTT on.
            const auto confirmed = [this, generation](bool transmitting) {
                if (!transmitting || !m_txActive || generation != m_txGeneration) {
                    return;
                }
                disconnectPttConfirmation();
                const qint64 confirmMs = m_txPttClock.isValid()
                    ? m_txPttClock.elapsed() : -1;
                qCInfo(lcAx25) << "AX.25 PTT confirmed by radio after"
                               << confirmMs << "ms";
                appendSystemLine(QStringLiteral(
                    "PTT confirmed by radio after %1 ms.").arg(confirmMs));
                startTransmitAudioAfterPtt();
            };
            m_txPttConfirmConnection = connect(
                m_radio, &RadioModel::radioTransmittingChanged, this, confirmed);
            m_txPttConfirmedConnection = connect(
                m_radio, &RadioModel::radioTransmitConfirmed, this, confirmed);
        }

        m_txPttClock.restart();
        if (!m_radio->requestProducerPttOn(request, TransmitModel::PttSource::Dax)) {
            finishTransmit(true, QStringLiteral("PTT request was refused"));
            return;
        }
        m_txContext = m_radio->captureDaxTxMedia(request);
        if (!m_txActive)
            return;
        if (waitsForRadioPtt) {
            if (m_radio->isRadioTransmitting()) {
                // Already keyed — an operator holding MOX/footswitch, or the
                // previous packet's unkey not yet reported. No edge is coming;
                // the current radio state is the confirmation.
                disconnectPttConfirmation();
                appendSystemLine(QStringLiteral(
                    "Radio already reports keyed; releasing audio."));
                startTransmitAudioAfterPtt();
                return;
            }
            appendSystemLine(QStringLiteral("Waiting for radio-confirmed PTT."));
            // Sibling of TciServer's 1250 ms key-confirm timeout. Longer here
            // because a packet is cheap to abort and a slow CI-V link on WLAN
            // is the common IC-705 case; the abort unkeys either way.
            QTimer::singleShot(kIcomPttConfirmTimeoutMs, this, [this, generation] {
                if (!m_txActive || m_txAudioStartArmed
                    || generation != m_txGeneration) {
                    return;
                }
                finishTransmit(true, QStringLiteral(
                    "radio did not confirm PTT within %1 ms")
                    .arg(kIcomPttConfirmTimeoutMs));
            });
            return;
        }
        if (!txModel.isTransmitting()) {
            finishTransmit(true, QStringLiteral("PTT did not engage"));
            return;
        }
        startTransmitAudioAfterPtt();
    });
}

void Ax25HfPacketDecodeDialog::startTransmitAudioAfterPtt()
{
    if (!m_txActive || m_txAudioStartArmed) {
        return;
    }
    m_txAudioStartArmed = true;
    const quint64 generation = m_txGeneration;
    appendTransmitLine(m_pendingTx.frame);
    QTimer::singleShot(kTxLeadMs, this, [this, generation] {
        if (!m_txActive || generation != m_txGeneration) {
            return;
        }
        appendSystemLine(QStringLiteral("Sending AX.25 AFSK audio: %1 chunks at %2 ms.")
            .arg(m_txChunkCount)
            .arg(kTxChunkMs));
        m_txPaceClock.restart();
        m_txPaceLastChunkMs = -1;
        m_txPaceMaxGapMs = 0;
        m_txPaceLateChunks = 0;
        notifyLinksTxStarted(m_txActiveFrame);
        paceTransmitAudio();
        if (m_txActive && m_txPaceTimer) {
            m_txPaceTimer->start();
        }
    });
}

void Ax25HfPacketDecodeDialog::paceTransmitAudio()
{
    if (!m_txActive || !m_audio) {
        return;
    }
    if (!m_txRequest.valid()) {
        finishTransmit(true, QStringLiteral("original TX request is no longer valid"));
        return;
    }

    // Measure scheduling gap between pacer ticks. The pacer wants to fire every
    // kTxChunkMs; a much larger gap means the GUI thread stalled (heartbeat,
    // 1 Hz diagnostics, RX decode, render) and the radio TX FIFO likely
    // underran — the suspected cause of periodic AFSK corruption.
    const qint64 nowMs = m_txPaceClock.isValid() ? m_txPaceClock.elapsed() : 0;
    if (m_txPaceLastChunkMs >= 0) {
        const qint64 gapMs = nowMs - m_txPaceLastChunkMs;
        m_txPaceMaxGapMs = std::max(m_txPaceMaxGapMs, gapMs);
        if (gapMs > 2 * kTxChunkMs)
            ++m_txPaceLateChunks;
    }
    m_txPaceLastChunkMs = nowMs;

    const qsizetype frameBytes = 2 * static_cast<qsizetype>(sizeof(float)); // stereo float32
    const qsizetype bytesPerMs = static_cast<qsizetype>(m_pendingTx.sampleRate) * frameBytes / 1000;
    if (bytesPerMs <= 0) {
        finishTransmit(true, QStringLiteral("invalid TX pacing chunk size"));
        return;
    }

    if (m_txOffsetBytes >= m_txPcm.size()) {
        if (m_txPaceTimer)
            m_txPaceTimer->stop();

        // Pacing health summary. With catch-up pacing, stretch <= ~1.0 means we
        // kept up with real time and the radio FIFO stayed fed; stretch >> 1.0
        // means even catch-up could not keep up (FIFO would underrun). maxGap /
        // lateChunks still report raw GUI-thread jitter, but gaps smaller than
        // kTxLeadBufferMs are absorbed by the lead cushion and are harmless.
        const double audioMs = m_pendingTx.durationSeconds * 1000.0;
        const qint64 wallMs = m_txPaceClock.isValid() ? m_txPaceClock.elapsed() : 0;
        const double stretch = audioMs > 0.0 ? static_cast<double>(wallMs) / audioMs : 0.0;
        qCInfo(lcAx25).noquote()
            << QStringLiteral("AX.25 TX pacing summary: baud=%1 chunks=%2 audioMs=%3 wallMs=%4 "
                              "stretch=%5x maxChunkGapMs=%6 lateChunks=%7 nominalChunkMs=%8")
                .arg(m_shimConfig.baud)
                .arg(m_txChunkIndex)
                .arg(audioMs, 0, 'f', 0)
                .arg(wallMs)
                .arg(stretch, 0, 'f', 2)
                .arg(m_txPaceMaxGapMs)
                .arg(m_txPaceLateChunks)
                .arg(kTxChunkMs);
        appendSystemLine(QStringLiteral(
            "TX pacing: %1 chunks, audio %2 ms vs wall %3 ms (%4x), max gap %5 ms, late %6.")
            .arg(m_txChunkIndex)
            .arg(audioMs, 0, 'f', 0)
            .arg(wallMs)
            .arg(stretch, 0, 'f', 2)
            .arg(m_txPaceMaxGapMs)
            .arg(m_txPaceLateChunks));
        if (m_txAwaitingAudioFinish) {
            return;
        }
        m_txAwaitingAudioFinish = true;
        const quint64 generation = m_txGeneration;
        QPointer<AudioEngine> audio = m_audio;
        const bool queued = QMetaObject::invokeMethod(
            m_audio, [audio, generation, context = m_txContext] {
                if (audio) {
                    audio->finishModemTxAudio(generation, context);
                }
            }, Qt::QueuedConnection);
        if (!queued) {
            finishTransmit(true, QStringLiteral(
                "could not queue TX-audio completion barrier"));
            return;
        }
        appendSystemLine(QStringLiteral(
            "AX.25 source audio queued; flushing the finite TX path."));
        return;
    }

    // Catch-up pacing: keep the radio's TX FIFO filled to (real time elapsed +
    // kTxLeadBufferMs). When a tick lands late this ships a larger chunk to
    // refill the cushion; when we are already ahead it ships nothing and waits
    // for real time to advance. This holds the average rate at real time (no
    // chronic lag) while absorbing GUI-thread stalls up to the lead buffer.
    const qsizetype targetBytes = bytesPerMs * (nowMs + kTxLeadBufferMs);
    if (targetBytes <= m_txOffsetBytes)
        return; // FIFO is far enough ahead; wait for the next tick.
    qsizetype sendBytes = std::min<qsizetype>(targetBytes - m_txOffsetBytes,
                                              m_txPcm.size() - m_txOffsetBytes);
    sendBytes -= sendBytes % frameBytes; // keep stereo-frame aligned
    if (sendBytes <= 0)
        return;
    const QByteArray chunk = m_txPcm.mid(m_txOffsetBytes, sendBytes);
    m_txOffsetBytes += sendBytes;
    ++m_txChunkIndex;

    QPointer<AudioEngine> audio = m_audio;
    QMetaObject::invokeMethod(m_audio, [audio, chunk, context = m_txContext]() {
        if (audio)
            audio->sendModemTxAudio(chunk, context);
    }, Qt::QueuedConnection);

    if (m_diagnosticsDebugEnabled
        && (m_txChunkIndex == 1 || m_txChunkIndex == m_txChunkCount
            || (m_txChunkIndex % std::max(1, 1000 / kTxChunkMs)) == 0)) {
        qCDebug(lcAx25).noquote()
            << QStringLiteral("AX.25 TX chunk %1/%2 bytes=%3 offset=%4/%5")
                .arg(m_txChunkIndex)
                .arg(m_txChunkCount)
                .arg(sendBytes)
                .arg(m_txOffsetBytes)
                .arg(m_txPcm.size());
    }
}

void Ax25HfPacketDecodeDialog::disconnectPttConfirmation()
{
    if (m_txPttConfirmConnection) {
        disconnect(m_txPttConfirmConnection);
        m_txPttConfirmConnection = {};
    }
    if (m_txPttConfirmedConnection) {
        disconnect(m_txPttConfirmedConnection);
        m_txPttConfirmedConnection = {};
    }
}

void Ax25HfPacketDecodeDialog::handleTxAudioFinished(quint64 token, int drainMs)
{
    if (!m_txActive || !m_txAwaitingAudioFinish || token != m_txGeneration) {
        return;
    }
    m_txAwaitingAudioFinish = false;

    // The backend measured what is actually still queued on its side (host
    // queue after padding plus the radio's own TX buffer). Hold PTT for the
    // measured drain budget plus the operator's TX tail so network/radio
    // pipeline jitter never unkeys on top of the closing flag or FCS.
    const int drainBudgetMs = std::max(0, drainMs);
    const int unkeyDelayMs = drainBudgetMs + activeTxTailMs();
    appendSystemLine(QStringLiteral(
        "AX.25 TX path flushed; waiting %1 ms before unkey (%2 ms drain, %3 ms tail).")
        .arg(unkeyDelayMs)
        .arg(drainBudgetMs)
        .arg(activeTxTailMs()));
    qCDebug(lcAx25) << "AX.25 TX path flushed; unkey schedule drainMs="
                    << drainBudgetMs
                    << "tailMs=" << activeTxTailMs()
                    << "totalMs=" << unkeyDelayMs
                    << "token=" << token;
    QTimer::singleShot(unkeyDelayMs, this, [this, token] {
        if (m_txActive && token == m_txGeneration) {
            finishTransmit(false, QStringLiteral("AX.25 TX complete"));
        }
    });
}

void Ax25HfPacketDecodeDialog::finishTransmit(bool aborted, const QString& reason, bool preserveQueue)
{
    if (m_txPaceTimer)
        m_txPaceTimer->stop();
    disconnectPttConfirmation();

    const bool hadTx = m_txActive || m_txPendingStream || !m_txPcm.isEmpty();
    finishIcomPostResampleCapture();
    m_txActive = false;
    m_txAudioStartArmed = false;
    m_txAwaitingAudioFinish = false;
    m_txPendingStream = false;
    const QByteArray completedFrame = m_txActiveFrame;
    m_txActiveFrame.clear();
    if (m_receive) {
        m_receive->setTxBlanking(false);
    }
    m_txTailOverrideMs.reset();
    if (hadTx) {
        if (aborted) {
            notifyLinksTxDropped(completedFrame);
        } else {
            notifyLinksTxCompleted(completedFrame);
        }
    }

    if (m_radio) {
        if (aborted) {
            m_radio->abortProducerPtt(m_txRequest, TransmitModel::PttSource::Dax);
        } else {
            m_radio->requestProducerPttOff(m_txRequest, TransmitModel::PttSource::Dax);
        }
        m_radio->releaseTransmitDax(RadioModel::DaxTxFlagHolder::Ax25);
    }
    m_txRequest = {};
    if (m_audio) {
        if (m_txRestoreAudioDaxMode)
            m_audio->setDaxTxMode(m_txPreviousAudioDaxMode);
        m_audio->discardTxMedia(m_txContext);  // self-marshals with the original producer
    }

    if (hadTx) {
        appendSystemLine(aborted
            ? QStringLiteral("AX.25 TX aborted: %1.").arg(reason)
            : QStringLiteral("%1.").arg(reason));
        qCInfo(lcAx25).noquote()
            << QStringLiteral("AX.25 TX %1 reason=%2 chunks=%3/%4 bytes=%5/%6")
                .arg(aborted ? QStringLiteral("aborted") : QStringLiteral("finished"),
                     reason)
                .arg(m_txChunkIndex)
                .arg(m_txChunkCount)
                .arg(m_txOffsetBytes)
                .arg(m_txPcm.size());
    }

    m_txPcm.clear();
    m_pendingTx = {};
    m_txOffsetBytes = 0;
    m_txChunkIndex = 0;
    m_txChunkCount = 0;
    m_txRestoreAudioDaxMode = false;
    m_txFromKiss = false;
    m_txFromDigi = false;
    refreshTransmitControls();

    // Drain any queued KISS transmits. On a clean finish, kick the next one on a
    // deferred (queued) call so we never re-enter the TX path within finish; on
    // an abort, drop the backlog so a broken radio can't spin the queue.
    if (aborted && !preserveQueue) {
        if (!m_digi->isEmpty()) {
            appendSystemLine(QStringLiteral("Dropping %1 queued KISS TX frame(s) after abort.")
                .arg(m_digi->size()));
            dropAllQueuedTx();
        }
    } else if (!m_digi->isEmpty()) {
        QTimer::singleShot(0, this, [this] { maybeStartNextKissTx(); });
    }
}

void Ax25HfPacketDecodeDialog::appendFrame(
    const Ax25DecodedFrame& frame, const Ax25ReceiveContext& context)
{
    const QPointer<Ax25HfPacketDecodeDialog> guard(this);
    const auto current = [&] { return guard && context.current(); };
    if (!current() || !frame.fcsOk)
        return;
    ++m_frameCount;
    m_lastDecodeUtc = frame.timestampUtc;
    m_log->append(formatTerminalLine(frame));
    if (!current()) { return; }
    m_log->verticalScrollBar()->setValue(m_log->verticalScrollBar()->maximum());
    if (!current()) { return; }
    if (m_packetActivity) {
        m_packetActivity->recordFrame();
    }
    if (!current()) { return; }
    refreshStatus();
}

void Ax25HfPacketDecodeDialog::updateDiagnostics(
    const Ax25DecoderDiagnostics& diagnostics, const Ax25ReceiveContext& context)
{
    const QPointer<Ax25HfPacketDecodeDialog> guard(this);
    const auto current = [&] { return guard && context.current(); };
    if (!current()) { return; }
    const bool firstAudio = !m_lastDiagnosticsUtc.isValid();
    m_lastDiagnostics = diagnostics;
    m_lastDiagnosticsUtc = QDateTime::currentDateTimeUtc();
    if (firstAudio) {
        appendSystemLine(QStringLiteral("RX audio stream detected: %1 Hz, %2 samples/window.")
            .arg(diagnostics.sampleRate)
            .arg(diagnostics.audioSamples));
        if (!current()) { return; }
    }
    if (m_diagnosticsDebugEnabled) {
        appendDiagnosticsLine(diagnostics, context);
        if (!current()) { return; }
    }
    refreshStatus();
}

void Ax25HfPacketDecodeDialog::updateHeartbeat()
{
    // Station-table ages tick whether or not the modem is running — the
    // roster persists across sessions and "how stale is this row" should
    // stay honest while the modem is idle.
    refreshAprsStationAges();
    if (m_digiHeardGraph)
        m_digiHeardGraph->update();
    if (m_digiRepeatGraph)
        m_digiRepeatGraph->update();
    if (m_digiDropGraph)
        m_digiDropGraph->update();
    if (m_digiPage && m_tabStack && m_tabStack->currentWidget() == m_digiPage)
        refreshDigiStatus();

    if (!m_enableDecode || !m_enableDecode->isChecked())
        return;

    const QDateTime now = QDateTime::currentDateTimeUtc();
    if (m_packetActivity) {
        const quint64 hdlc = m_lastDiagnostics.plausibleAx25Candidates;
        const quint64 accepted = m_lastDiagnostics.framesAccepted;
        const int hdlcDelta = hdlc >= m_lastActivityHdlc
            ? static_cast<int>(std::min<quint64>(hdlc - m_lastActivityHdlc, 32))
            : 0;
        const int acceptedDelta = accepted >= m_lastActivityAccepted
            ? static_cast<int>(std::min<quint64>(accepted - m_lastActivityAccepted, 8))
            : 0;
        m_packetActivity->tick(hdlcDelta, acceptedDelta, m_lastDiagnostics.receiveGateOpen);
        m_lastActivityHdlc = hdlc;
        m_lastActivityAccepted = accepted;
    }

    if (!m_lastDiagnosticsUtc.isValid()) {
        const int waited = m_enabledUtc.isValid() ? static_cast<int>(m_enabledUtc.secsTo(now)) : 0;
        if (waited >= 2
            && (!m_lastNoAudioNoticeUtc.isValid() || m_lastNoAudioNoticeUtc.secsTo(now) >= 5)) {
            appendSystemLine(QStringLiteral(
                "Waiting for RX audio blocks. Check the selected receiver and receive source shown in modem status."));
            m_lastNoAudioNoticeUtc = now;
        }
    } else if (m_lastDiagnosticsUtc.secsTo(now) >= 4
               && (!m_lastNoAudioNoticeUtc.isValid() || m_lastNoAudioNoticeUtc.secsTo(now) >= 5)) {
        appendSystemLine(QStringLiteral(
            "No fresh RX audio diagnostics for %1 s. The selected receive source may be paused or unavailable.")
            .arg(m_lastDiagnosticsUtc.secsTo(now)));
        m_lastNoAudioNoticeUtc = now;
    }

    refreshStatus();
}

void Ax25HfPacketDecodeDialog::refreshStatus()
{
    const bool enabled = m_enableDecode && m_enableDecode->isChecked();
    const bool haveAudio = m_lastDiagnosticsUtc.isValid();
    const int audioAge = haveAudio
        ? static_cast<int>(m_lastDiagnosticsUtc.secsTo(QDateTime::currentDateTimeUtc()))
        : -1;
    QString status;
    if (enabled && haveAudio && audioAge < 4) {
        status = QStringLiteral("Running | %1 | AX.25 %2 OK %3")
            .arg(m_lastDiagnostics.receiveGateOpen ? QStringLiteral("gate open") : QStringLiteral("listening"))
            .arg(m_lastDiagnostics.plausibleAx25Candidates)
            .arg(m_lastDiagnostics.framesAccepted);
    } else if (enabled && haveAudio) {
        status = QStringLiteral("Audio stalled | %1 s").arg(audioAge);
    } else if (enabled) {
        status = QStringLiteral("Waiting for RX audio");
    } else {
        status = m_attachedSliceId >= 0 ? QStringLiteral("Standby") : QStringLiteral("No slice attached");
    }

    QString sourceText = QStringLiteral("RX: unavailable");
    if (m_receive) {
        switch (m_receive->routeStatus()) {
        case DecoderAudioModel::RouteStatus::Bound:
            sourceText = QStringLiteral("RX: selected slice");
            break;
        case DecoderAudioModel::RouteStatus::SharedRxAudio:
            sourceText = QStringLiteral("RX: shared audio (audible slice mix; gain and mute apply)");
            break;
        case DecoderAudioModel::RouteStatus::DaxTransportUnavailable:
            sourceText = QStringLiteral("RX: assigned DAX transport unavailable");
            break;
        case DecoderAudioModel::RouteStatus::Inactive:
            sourceText = QStringLiteral("RX: inactive");
            break;
        }
    }
    status += QStringLiteral(" | ") + sourceText;
    if (m_modemStatusValue) {
        QString sourceDescription = sourceText;
        if (m_receive && (m_receive->routeStatus() == DecoderAudioModel::RouteStatus::SharedRxAudio
            || m_receive->routeStatus() == DecoderAudioModel::RouteStatus::DaxTransportUnavailable)) {
            sourceDescription += QStringLiteral(". Assign a DAX RX channel to isolate a Flex slice; no channel is assigned automatically.");
        }
        m_modemStatusValue->setAccessibleDescription(sourceDescription);
        const QString stateText = m_lastDiagnostics.inFrame
            ? QStringLiteral("frame")
            : m_lastDiagnostics.inPreamble ? QStringLiteral("preamble") : QStringLiteral("search");
        const QString squelchText = m_attachedSlice
            ? QStringLiteral("%1, level %2")
                .arg(m_attachedSlice->squelchOn() ? QStringLiteral("on") : QStringLiteral("off"))
                .arg(m_attachedSlice->squelchLevel())
            : QStringLiteral("-");
        m_modemStatusValue->setText(status);
        m_modemStatusValue->setToolTip(QStringLiteral(
            "%1\nSlice: %2\nSquelch: %3\nFrames: %4\nLast decode: %5\nDecode lanes: %6\nHDLC starts: %7\nHDLC candidates: %8\nAX.25-like candidates: %9\nAccepted: %10\nRejected: %11\nToo short: %12\nBad FCS: %13\nMalformed: %14\nLast reject: %15\nState: %16, bits: %17, ones: %18%\nReceive gate: %19, rms %20 dBFS, floor %21 dBFS, resets %22")
            .arg(ax25DemodDescription(m_shimConfig))
            .arg(m_attachedSliceId >= 0 ? QString::number(m_attachedSliceId) : QStringLiteral("-"))
            .arg(squelchText)
            .arg(m_frameCount)
            .arg(m_lastDecodeUtc.isValid()
                 ? m_lastDecodeUtc.toUTC().toString(Qt::ISODate)
                 : QStringLiteral("-"))
            .arg(m_lastDiagnostics.decodeLanes)
            .arg(m_lastDiagnostics.hdlcFrameStarts)
            .arg(m_lastDiagnostics.hdlcFrameCandidates)
            .arg(m_lastDiagnostics.plausibleAx25Candidates)
            .arg(m_lastDiagnostics.framesAccepted)
            .arg(m_lastDiagnostics.decodeRejected)
            .arg(m_lastDiagnostics.rejectTooShort)
            .arg(m_lastDiagnostics.rejectBadFcs)
            .arg(m_lastDiagnostics.rejectMalformed)
            .arg(m_lastDiagnostics.lastRejectReason.isEmpty()
                 ? QStringLiteral("-")
                 : m_lastDiagnostics.lastRejectReason)
            .arg(stateText)
            .arg(m_lastDiagnostics.currentFrameBits)
            .arg(m_lastDiagnostics.onesPercent, 0, 'f', 1)
            .arg(m_lastDiagnostics.receiveGateOpen ? QStringLiteral("open") : QStringLiteral("idle"))
            .arg(m_lastDiagnostics.receiveGateRmsDbfs, 0, 'f', 1)
            .arg(m_lastDiagnostics.receiveGateFloorDbfs, 0, 'f', 1)
            .arg(m_lastDiagnostics.receiveGateResets));
    }
    if (m_modemStatusDot) {
        const QString color = enabled && haveAudio && audioAge < 4
            ? QStringLiteral("{{color.accent.success}}")
            : enabled ? QStringLiteral("{{color.accent.warning}}") : QStringLiteral("{{color.canon.muted}}");
        ThemeManager::instance().applyStyleSheet(m_modemStatusDot,
            QStringLiteral("QLabel#StatusDot { background: %1; border-radius: 6px; "
                           "min-width: 12px; max-width: 12px; min-height: 12px; max-height: 12px; }")
                .arg(color));
    }
    if (m_gainStageValue)
        m_gainStageValue->setText(haveAudio
            ? QStringLiteral("RMS %1 dBFS / pk %2")
                .arg(m_lastDiagnostics.rmsDbfs, 0, 'f', 1)
                .arg(m_lastDiagnostics.peakDbfs, 0, 'f', 1)
            : QStringLiteral("No audio yet"));
    refreshTransmitControls();
}

void Ax25HfPacketDecodeDialog::refreshTransmitControls()
{
    refreshDigiStatus();
    if (!m_txButton)
        return;

    const bool hasText = m_txText && !m_txText->text().trimmed().isEmpty();
    const bool ready = hasText && !m_txActive && !m_txPendingStream;
    m_txButton->setEnabled(ready);
    if (m_txActive) {
        m_txButton->setText(QStringLiteral("Transmitting..."));
    } else if (m_txPendingStream) {
        m_txButton->setText(QStringLiteral("Preparing..."));
    } else {
        m_txButton->setText(QStringLiteral("Transmit"));
    }

    if (m_txText) {
        m_txText->setEnabled(!m_txActive && !m_txPendingStream);
        m_txText->setToolTip(
            QStringLiteral("Transmit a %1 AX.25 UI frame. Raw text uses %2>APRS; full SRC>DST,path:payload syntax is also accepted.")
                .arg(ax25ModemProfileName(m_shimConfig.profile), defaultTransmitSource()));
    }
}

void Ax25HfPacketDecodeDialog::setDiagnosticsDebugEnabled(bool enabled, bool persist)
{
    if (m_diagnosticsDebugEnabled == enabled && persist)
        return;

    m_diagnosticsDebugEnabled = enabled;
    if (m_receive) { m_receive->setDiagnosticsLoggingEnabled(enabled); }
    if (m_terminal)
        m_terminal->setVerbose(enabled); // echo protocol detail inline in the terminal
    if (m_packetActivity)
        m_packetActivity->setDebugEnabled(enabled);
    if (m_packetActivityTitle) {
        m_packetActivityTitle->setText(enabled
            ? QStringLiteral("PACKET ACTIVITY DEBUG")
            : QStringLiteral("PACKET ACTIVITY"));
    }
    // The raw decode log, raw AX.25 TX row, and the capture/clear-log
    // buttons on the APRS tab are all diagnostics chrome — they follow the
    // debug flag. Refresh so they appear/disappear immediately.
    if (m_captureButton)
        m_captureButton->setVisible(enabled);
    if (m_clearButton)
        m_clearButton->setVisible(enabled);
    if (m_tabStack)
        updateTabChrome(m_tabStack->currentIndex());

    if (persist) {
        AppSettings::instance().setValue(kPacketDecoderDebugSetting, enabled);
        AppSettings::instance().save();
        appendSystemLine(enabled
            ? QStringLiteral("Packet diagnostics debug enabled.")
            : QStringLiteral("Packet diagnostics debug disabled."));
    }
}

void Ax25HfPacketDecodeDialog::logAttachedSliceState(const QString& reason)
{
    if (!m_attachedSlice) {
        appendSystemLine(QStringLiteral("%1.").arg(reason));
        return;
    }

    appendSystemLine(QStringLiteral(
        "%1: slice %2 mode=%3 squelch=%4 level=%5 AF=%6 AGC=%7/%8.")
        .arg(reason)
        .arg(m_attachedSlice->sliceId())
        .arg(m_attachedSlice->mode())
        .arg(m_attachedSlice->squelchOn() ? QStringLiteral("on") : QStringLiteral("off"))
        .arg(m_attachedSlice->squelchLevel())
        .arg(m_attachedSlice->audioGain(), 0, 'f', 0)
        .arg(m_attachedSlice->agcMode())
        .arg(m_attachedSlice->agcThreshold()));
}

void Ax25HfPacketDecodeDialog::appendSystemLine(const QString& text)
{
    const QPointer<Ax25HfPacketDecodeDialog> guard(this);
    if (!m_log)
        return;
    qCDebug(lcAx25).noquote() << text;
    m_log->append(logLineHtml(this, utcClock(), QStringLiteral("MODEM"),
                              QStringLiteral("color.canon.muted"), QString(), text));
    if (!guard) { return; }
    m_log->verticalScrollBar()->setValue(m_log->verticalScrollBar()->maximum());
}

void Ax25HfPacketDecodeDialog::appendTransmitLine(const Ax25TransmitFrame& frame)
{
    if (!m_log)
        return;

    QString route = frame.source + QStringLiteral(" > ") + frame.destination;
    if (!frame.path.isEmpty())
        route += QStringLiteral(",") + frame.path.join(QStringLiteral(","));
    const QString payload = frame.payloadText.isEmpty()
        ? QStringLiteral("[%1]").arg(frame.payloadHex)
        : frame.payloadText;

    m_log->append(logLineHtml(this, utcClock(), QStringLiteral("TX"),
                              QStringLiteral("color.canon.aqua"), route, payload));
    m_log->verticalScrollBar()->setValue(m_log->verticalScrollBar()->maximum());
}

void Ax25HfPacketDecodeDialog::appendDiagnosticsLine(
    const Ax25DecoderDiagnostics& diagnostics, const Ax25ReceiveContext& context)
{
    const QPointer<Ax25HfPacketDecodeDialog> guard(this);
    if (!context.current() || !m_log || !m_diagnosticsDebugEnabled)
        return;

    const QString state = diagnostics.inFrame
        ? QStringLiteral("frame")
        : diagnostics.inPreamble ? QStringLiteral("preamble") : QStringLiteral("search");
    const QString dominantTone = std::abs(diagnostics.markMinusSpaceDb) < 3.0
        ? QStringLiteral("mixed")
        : diagnostics.markMinusSpaceDb > 0.0 ? QStringLiteral("mark") : QStringLiteral("space");
    QString line = QStringLiteral(
        "rms=%1 dBFS pk=%2 dBFS clip=%3% tone%4=%5 dBFS tone%6=%7 dBFS dTone=%8 dB dom=%9 gate=%10 gateRms=%11 floor=%12 lanes=%13 symbols=%14 conf=%15 ones=%16% state=%17 bits=%18 starts=%19 hdlc=%20 ax25=%21 ok=%22 reject=%23")
        .arg(diagnostics.rmsDbfs, 0, 'f', 1)
        .arg(diagnostics.peakDbfs, 0, 'f', 1)
        .arg(diagnostics.clippedPercent, 0, 'f', 2)
        .arg(diagnostics.markToneHz, 0, 'f', 0)
        .arg(diagnostics.markToneDbfs, 0, 'f', 1)
        .arg(diagnostics.spaceToneHz, 0, 'f', 0)
        .arg(diagnostics.spaceToneDbfs, 0, 'f', 1)
        .arg(diagnostics.markMinusSpaceDb, 0, 'f', 1)
        .arg(dominantTone)
        .arg(diagnostics.receiveGateOpen ? QStringLiteral("open") : QStringLiteral("idle"))
        .arg(diagnostics.receiveGateRmsDbfs, 0, 'f', 1)
        .arg(diagnostics.receiveGateFloorDbfs, 0, 'f', 1)
        .arg(diagnostics.decodeLanes)
        .arg(diagnostics.demodSymbols)
        .arg(diagnostics.averageConfidence, 0, 'f', 2)
        .arg(diagnostics.onesPercent, 0, 'f', 1)
        .arg(state)
        .arg(diagnostics.currentFrameBits)
        .arg(diagnostics.hdlcFrameStarts)
        .arg(diagnostics.hdlcFrameCandidates)
        .arg(diagnostics.plausibleAx25Candidates)
        .arg(diagnostics.framesAccepted)
        .arg(diagnostics.decodeRejected);
    line += QStringLiteral(" short=%1 badFcs=%2 malformed=%3")
        .arg(diagnostics.rejectTooShort)
        .arg(diagnostics.rejectBadFcs)
        .arg(diagnostics.rejectMalformed);
    if (!diagnostics.lastRejectReason.isEmpty()) {
        line += QStringLiteral(" last=%1 bytes=%2 bits=%3 fcs=%4/%5 head=%6")
            .arg(diagnostics.lastRejectReason)
            .arg(diagnostics.lastRejectFrameBytes)
            .arg(diagnostics.lastRejectFrameBits)
            .arg(diagnostics.lastRejectActualFcs.isEmpty()
                 ? QStringLiteral("-")
                 : diagnostics.lastRejectActualFcs)
            .arg(diagnostics.lastRejectExpectedFcs.isEmpty()
                 ? QStringLiteral("-")
                 : diagnostics.lastRejectExpectedFcs)
            .arg(diagnostics.lastRejectPreviewHex);
    }
    qCDebug(lcAx25).noquote() << line;
    m_log->append(logLineHtml(this, utcClock(), QStringLiteral("DIAG"),
                              QStringLiteral("color.canon.muted"), QString(), line));
    if (!guard || !context.current()) { return; }
    m_log->verticalScrollBar()->setValue(m_log->verticalScrollBar()->maximum());
}

QString Ax25HfPacketDecodeDialog::defaultTransmitSource() const
{
    if (m_radio) {
        const QString callsign = m_radio->callsign().trimmed().toUpper();
        if (!callsign.isEmpty())
            return callsign;
    }
    return QStringLiteral("NOCALL");
}

QString Ax25HfPacketDecodeDialog::transmitSliceSummary() const
{
    if (!m_radio)
        return QStringLiteral("no radio");

    for (auto* slice : m_radio->slices()) {
        if (!slice || !slice->isTxSlice())
            continue;
        return QStringLiteral("slice %1 %2 MHz %3")
            .arg(slice->sliceId())
            .arg(slice->frequency(), 0, 'f', 6)
            .arg(slice->mode());
    }
    if (m_attachedSlice) {
        return QStringLiteral("attached slice %1 %2 MHz %3")
            .arg(m_attachedSlice->sliceId())
            .arg(m_attachedSlice->frequency(), 0, 'f', 6)
            .arg(m_attachedSlice->mode());
    }
    return QStringLiteral("no TX slice");
}

QString Ax25HfPacketDecodeDialog::formatTerminalLine(const Ax25DecodedFrame& frame) const
{
    const QString time = frame.timestampUtc.toUTC().toString(QStringLiteral("HH:mm:ss"));
    QString route = frame.source + QStringLiteral(" > ") + frame.destination;
    if (!frame.path.isEmpty())
        route += QStringLiteral(",") + frame.path.join(QStringLiteral(","));

    const QString payload = frame.payloadText.isEmpty()
        ? QStringLiteral("[%1]").arg(frame.payloadHex)
        : frame.payloadText;

    return logLineHtml(this, time, QStringLiteral("RX"),
                       QStringLiteral("color.canon.cyan"), route, payload);
}

QString Ax25HfPacketDecodeDialog::formatMonitorLine(const Ax25DecodedFrame& frame) const
{
    const QString time = frame.timestampUtc.toUTC().toString(QStringLiteral("HH:mm:ss"));
    QString route = frame.source + QStringLiteral(" > ") + frame.destination;
    if (!frame.path.isEmpty()) {
        route += QStringLiteral(",") + frame.path.join(QStringLiteral(","));
    }

    const QString payload = frame.payloadText.isEmpty()
        ? QStringLiteral("[%1]").arg(frame.payloadHex)
        : frame.payloadText;

    // MONITOR is local text. Never let a remote address introduce ANSI escapes.
    QString line = QStringLiteral("%1  RX  %2  %3").arg(time, route, payload);
    for (QChar& ch : line) {
        if (ch.unicode() < 0x20 || ch.unicode() == 0x7f) {
            ch = QLatin1Char('?');
        }
    }
    return line;
}

QWidget* Ax25HfPacketDecodeDialog::buildKissTncPage()
{
    auto* page = new QWidget(m_tabStack);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);

    auto* controlsFrame = panel(QStringLiteral("ControlsFrame"), page);
    auto* controls = new QHBoxLayout(controlsFrame);
    controls->setContentsMargins(16, 14, 16, 14);
    controls->setSpacing(20);

    auto* serverCell = panel(QStringLiteral("ControlCell"), controlsFrame);
    auto* serverLayout = new QVBoxLayout(serverCell);
    serverLayout->setContentsMargins(0, 0, 20, 0);
    serverLayout->setSpacing(12);
    serverLayout->addWidget(sectionLabel(QStringLiteral("KISS TNC SERVER"), serverCell));
    m_tncEnable = new QCheckBox(QStringLiteral("Enable TNC"), serverCell);
    serverLayout->addWidget(m_tncEnable);
    m_tncStartOnStartup = new QCheckBox(QStringLiteral("Start TNC on Startup"), serverCell);
    serverLayout->addWidget(m_tncStartOnStartup);
    controls->addWidget(serverCell, 2);

    auto* portCell = panel(QStringLiteral("ControlCell"), controlsFrame);
    auto* portLayout = new QVBoxLayout(portCell);
    portLayout->setContentsMargins(0, 0, 20, 0);
    portLayout->setSpacing(12);
    portLayout->addWidget(sectionLabel(QStringLiteral("TCP PORT"), portCell));
    m_tncPort = new QSpinBox(portCell);
    m_tncPort->setRange(TncSettings::kMinPort, TncSettings::kMaxPort);
    m_tncPort->setValue(TncSettings::kDefaultPort);
    m_tncPort->setMaximumWidth(140);
    portLayout->addWidget(m_tncPort);
    controls->addWidget(portCell, 1);
    controls->addStretch(2);
    layout->addWidget(controlsFrame);

    auto* statusFrame = statusPanel(QStringLiteral("TNC STATUS"),
                                    &m_tncStatusDot, &m_tncStatusValue, page);
    layout->addWidget(statusFrame);

    // AGWPE server: a host program such as Pat (Winlink) runs AX.25 sessions
    // over the modem through it.
    auto* agwpeFrame = panel(QStringLiteral("ControlsFrame"), page);
    auto* agwpeControls = new QHBoxLayout(agwpeFrame);
    agwpeControls->setContentsMargins(16, 14, 16, 14);
    agwpeControls->setSpacing(20);
    auto* agwpeCell = panel(QStringLiteral("ControlCell"), agwpeFrame);
    auto* agwpeLayout = new QVBoxLayout(agwpeCell);
    agwpeLayout->setContentsMargins(0, 0, 20, 0);
    agwpeLayout->setSpacing(12);
    agwpeLayout->addWidget(sectionLabel(QStringLiteral("AGWPE SERVER (PAT / WINLINK)"), agwpeCell));
    m_agwpeEnable = new QCheckBox(QStringLiteral("Enable AGWPE server"), agwpeCell);
    agwpeLayout->addWidget(m_agwpeEnable);
    m_agwpeAutoSetup = new QCheckBox(
        QStringLiteral("Set baud, mode and simplex from the band on connect"), agwpeCell);
    m_agwpeAutoSetup->setToolTip(QStringLiteral(
        "When the host program dials: 29 MHz and up uses 1200 baud in DFM (FM-D), "
        "simplex; below 29 MHz uses 300 baud in DIGU (USB-D)."));
    agwpeLayout->addWidget(m_agwpeAutoSetup);
    m_agwpeArm = new QCheckBox(QStringLiteral("Allow transmit"), agwpeCell);
    m_agwpeArm->setToolTip(QStringLiteral(
        "While unchecked the host program cannot key the radio: connects are refused with "
        "a reason. Off by default; once checked it stays checked until you uncheck it."));
    m_agwpeArm->setAccessibleDescription(QStringLiteral(
        "Lets the host program key the radio. Available once the AGWPE server is "
        "listening; once checked it stays checked until you uncheck it."));
    m_agwpeArm->setEnabled(false); // until the listener is up
    agwpeLayout->addWidget(m_agwpeArm);
    m_agwpeStatusValue = new QLabel(QStringLiteral("AGWPE: off"), agwpeCell);
    m_agwpeStatusValue->setObjectName(QStringLiteral("StatusValue"));
    m_agwpeStatusValue->setAccessibleName(QStringLiteral("AGWPE server status"));
    agwpeLayout->addWidget(m_agwpeStatusValue);
    agwpeControls->addWidget(agwpeCell, 2);
    auto* agwpePortCell = panel(QStringLiteral("ControlCell"), agwpeFrame);
    auto* agwpePortLayout = new QVBoxLayout(agwpePortCell);
    agwpePortLayout->setContentsMargins(0, 0, 20, 0);
    agwpePortLayout->setSpacing(12);
    auto* agwpePortLabel = sectionLabel(QStringLiteral("TCP PORT (LOCALHOST)"), agwpePortCell);
    agwpePortLayout->addWidget(agwpePortLabel);
    m_agwpePort = new QSpinBox(agwpePortCell);
    m_agwpePort->setRange(AgwpeSettings::kMinPort, AgwpeSettings::kMaxPort);
    m_agwpePort->setValue(AgwpeSettings::kDefaultPort);
    m_agwpePort->setMaximumWidth(140);
    m_agwpePort->setAccessibleName(QStringLiteral("AGWPE TCP port"));
    m_agwpePort->setAccessibleDescription(
        QStringLiteral("Loopback port Pat connects to, 1024 to 65535; AGWPE default 8000"));
    agwpePortLabel->setBuddy(m_agwpePort);
    agwpePortLayout->addWidget(m_agwpePort);
    agwpeControls->addWidget(agwpePortCell, 1);
    agwpeControls->addStretch(2);
    layout->addWidget(agwpeFrame);

    auto* help = new QLabel(
        QStringLiteral("Point a KISS-over-TCP client (Xastir, YAAC, APRSdroid, UISS, Dire Wolf "
                       "clients, terminal/packet programs, …) at this host and TCP port. Decoded "
                       "frames are pushed to every connected client; frames a client sends are "
                       "keyed onto the air using the baud profile selected on the AX.25 tab. "
                       "The modem must be enabled with a slice attached for the TNC to carry "
                       "traffic — enabling the TNC turns the modem on for you."),
        page);
    help->setObjectName(QStringLiteral("StatusValue"));
    help->setWordWrap(true);
    layout->addWidget(help);
    layout->addStretch(1);

    // Seed control values from settings (before signals are wired in the ctor).
    m_tncPort->setValue(TncSettings::port());
    m_tncStartOnStartup->setChecked(TncSettings::startOnStartup());
    {
        const QSignalBlocker portBlocker(m_agwpePort);
        const QSignalBlocker autoBlocker(m_agwpeAutoSetup);
        m_agwpePort->setValue(m_agwpe->settings().port);
        m_agwpeAutoSetup->setChecked(m_agwpe->settings().autoSetup);
        const QSignalBlocker armBlocker(m_agwpeArm);
        m_agwpeArm->setChecked(m_agwpe->settings().transmitAllowed);
    }

    return page;
}

void Ax25HfPacketDecodeDialog::configureTncAuthority(bool native,
    const std::shared_ptr<TxController>& controller, const TxController::Input& input)
{
    m_tncNativeAuthority = native;
    m_tncAuthority = {controller, input};
    m_kissServer->setTxControllerFactory([radio = QPointer<RadioModel>(m_radio), native] {
        if (native) {
            return radio ? std::make_shared<TxController>(radio, TransmitModel::PttSource::Dax)
                         : std::shared_ptr<TxController>{};
        }
        // A bridge grant authorizes that bridge, not arbitrary later KISS
        // peers. Automation may start the RX service; KISS TX delegation is
        // not implemented. A native operator's enable retains the native
        // per-client producers above.
        return std::shared_ptr<TxController>{};
    });
}

void Ax25HfPacketDecodeDialog::setTncEnabled(bool enabled, bool persist)
{
    if (persist) {
        TncSettings::setEnabled(enabled);
    }

    if (enabled) {
        // The TNC needs the modem RX tap running to forward decodes to clients.
        if (m_enableDecode && !m_enableDecode->isChecked()) {
            appendSystemLine(QStringLiteral("Enabling the modem for the KISS TNC."));
            if (m_tncNativeAuthority) {
                m_enableDecode->setChecked(true);
            } else {
                setDecodeEnabledForAutomation(true, m_tncAuthority.controller, m_tncAuthority.root);
            }
        }
        const quint16 port = static_cast<quint16>(
            m_tncPort ? m_tncPort->value() : TncSettings::kDefaultPort);
        if (!m_kissServer->start(port) && m_tncEnable) {
            QSignalBlocker blocker(m_tncEnable);
            m_tncEnable->setChecked(false);
        }
    } else {
        m_kissServer->stop();
    }
    refreshTncStatus();
}

void Ax25HfPacketDecodeDialog::setAgwpeEnabled(bool enabled)
{
    if (enabled) {
        if (m_enableDecode && !m_enableDecode->isChecked()) {
            m_agwpe->report(QStringLiteral("Enabling the modem for the AGWPE server."));
            m_enableDecode->setChecked(true);
        }
        applyLinkTimingProfile();
    }
    if (!m_agwpe->setEnabled(enabled) && m_agwpeEnable) {
        const QSignalBlocker blocker(m_agwpeEnable);
        m_agwpeEnable->setChecked(false);
    }
    if (m_agwpeArm)
        m_agwpeArm->setEnabled(m_agwpe->isListening());
    refreshAgwpeStatus();
}

void Ax25HfPacketDecodeDialog::applyAgwpeAutoSetup()
{
    if (!m_agwpe->settings().autoSetup)
        return;
    SliceModel* slice = m_attachedSlice;
    if (!slice || slice->frequency() <= 0.0) {
        m_agwpe->report(QStringLiteral(
            "AGWPE: no tuned slice attached; baud and mode left as they are."));
        return;
    }
    const double mhz = slice->frequency();
    const auto plan = m_agwpe->setupForConnect(mhz, slice->modeList());
    if (!plan)
        return;
    const agwpe::AutoSetup want = *plan;
    QStringList changed;

    const Ax25ModemProfile current = m_shimConfig.baud == 1200 ? Ax25ModemProfile::Vhf1200
                                                               : Ax25ModemProfile::Hf300;
    if (current != want.profile) {
        setModemProfile(want.profile, true);
        changed << (want.profile == Ax25ModemProfile::Vhf1200 ? QStringLiteral("1200 baud")
                                                              : QStringLiteral("300 baud"));
    }
    if (slice->mode().compare(want.mode, Qt::CaseInsensitive) != 0) {
        changed << QStringLiteral("mode %1 -> %2").arg(slice->mode(), want.mode);
        slice->setMode(want.mode);
    }
    if (want.simplex
        && slice->repeaterOffsetDir().compare(QStringLiteral("simplex"), Qt::CaseInsensitive) != 0) {
        changed << QStringLiteral("repeater offset off");
        slice->setRepeaterOffsetDir(QStringLiteral("simplex"));
    }
    m_agwpe->report(changed.isEmpty()
        ? QStringLiteral("AGWPE: %1 MHz, already set for %2 baud %3.")
              .arg(mhz, 0, 'f', 3)
              .arg(want.profile == Ax25ModemProfile::Vhf1200 ? 1200 : 300)
              .arg(want.mode)
        : QStringLiteral("AGWPE: %1 MHz, set %2.").arg(mhz, 0, 'f', 3)
              .arg(changed.join(QStringLiteral(", "))));
}

void Ax25HfPacketDecodeDialog::refreshAgwpeStatus()
{
    if (m_agwpeStatusValue && m_agwpe)
        m_agwpeStatusValue->setText(m_agwpe->statusSummary());
}

void Ax25HfPacketDecodeDialog::handleAgwpeTransmit(const QByteArray& ax25NoFcs,
                                                   const TxCoordinator::Request& input)
{
    if (ax25NoFcs.isEmpty())
        return;
    QString why;
    if (!input.valid())
        why = QStringLiteral("transmit authority not valid");
    else if (!m_receive || !m_receive->isEnabled())
        // Deaf: no carrier sense, and no way to hear the answer.
        why = QStringLiteral("the modem is off");
    else if (!m_audio || !m_radio)
        why = QStringLiteral("radio or audio not ready");
    if (!why.isEmpty()) {
        m_agwpe->report(QStringLiteral("AGWPE TX dropped: %1.").arg(why));
        // Queued, because the link arms its timer after it hands us the frame.
        QTimer::singleShot(0, this, [this, raw = ax25NoFcs] { notifyLinksTxDropped(raw); });
        return;
    }
    if (!txAudioBypassesDax())
        m_radio->noteDaxTxInput(input);
    m_digi->enqueue(ax25NoFcs, false, input);
}

void Ax25HfPacketDecodeDialog::applyTncStartOnStartup()
{
    if (TncSettings::startOnStartup() && m_tncEnable) {
        appendSystemLine(QStringLiteral("KISS TNC: start-on-startup enabled; starting listener."));
        m_tncEnable->setChecked(true); // fires setTncEnabled() via the toggled connection
    }
}

void Ax25HfPacketDecodeDialog::handleKissFrameFromClient(const QByteArray& ax25NoFcs,
                                                      const TxCoordinator::Request& input,
                                                      const kiss::TxParameters& params)
{
    if (ax25NoFcs.isEmpty() || !input.valid())
        return;
    if (!m_audio || !m_radio) {
        appendSystemLine(QStringLiteral("KISS TX dropped: audio engine or radio not ready."));
        qCWarning(lcAx25).noquote()
            << "KISS TX dropped: audio engine or radio not ready (queue size:"
            << m_digi->size() << ").";
        return;
    }
    if (!txAudioBypassesDax()) {
        m_radio->noteDaxTxInput(input);
    }
    m_digi->enqueue(ax25NoFcs, false, input, params);
    ++m_kissTxCount;
    refreshTncStatus();
}

void Ax25HfPacketDecodeDialog::enqueueLinkTx(const QByteArray& raw, const TxCoordinator::Request& input)
{
    if (raw.isEmpty()) {
        return;
    }
    if (!input.valid() || !m_audio || !m_radio) {
        // Queued, because the link arms its timer after it hands us the frame.
        QTimer::singleShot(0, this, [this, raw] { notifyLinksTxDropped(raw); });
        return;
    }
    if (!txAudioBypassesDax()) {
        m_radio->noteDaxTxInput(input);
    }
    m_digi->enqueue(raw, false, input);
}

void Ax25HfPacketDecodeDialog::scheduleCsmaRetry(int delayMs)
{
    const int waitMs = std::max(10, delayMs);
    if (m_csmaTimer) {
        if (!m_csmaTimer->isActive() || m_csmaTimer->remainingTime() > waitMs) {
            m_csmaTimer->start(waitMs);
        }
    } else {
        QTimer::singleShot(waitMs, this, [this] { maybeStartNextKissTx(); });
    }
}

void Ax25HfPacketDecodeDialog::notifyLinksTxStarted(const QByteArray& raw)
{
    if (m_agwpe)
        m_agwpe->notifyTxStarted(raw);
    if (m_terminal) {
        if (auto* link = m_terminal->link()) {
            link->notifyTxStarted(raw);
        }
    }
    if (m_pms) {
        if (auto* link = m_pms->link()) {
            link->notifyTxStarted(raw);
        }
    }
}

void Ax25HfPacketDecodeDialog::notifyLinksTxCompleted(const QByteArray& raw)
{
    if (m_agwpe)
        m_agwpe->notifyTxCompleted(raw);
    if (m_terminal) {
        if (auto* link = m_terminal->link()) {
            link->notifyTxCompleted(raw);
        }
    }
    if (m_pms) {
        if (auto* link = m_pms->link()) {
            link->notifyTxCompleted(raw);
        }
    }
}

void Ax25HfPacketDecodeDialog::notifyLinksTxDropped(const QByteArray& raw)
{
    if (m_agwpe)
        m_agwpe->notifyTxDropped(raw);
    if (m_terminal) {
        if (auto* link = m_terminal->link()) {
            link->notifyTxDropped(raw);
        }
    }
    if (m_pms) {
        if (auto* link = m_pms->link()) {
            link->notifyTxDropped(raw);
        }
    }
}

void Ax25HfPacketDecodeDialog::dropQueuedTx()
{
    notifyLinksTxDropped(m_digi->dequeue().raw);
}

void Ax25HfPacketDecodeDialog::dropAllQueuedTx()
{
    m_txStreamWaitSinceMs = -1;
    while (!m_digi->isEmpty()) {
        dropQueuedTx();
    }
}

bool Ax25HfPacketDecodeDialog::queuedTxStreamReady()
{
    if (txAudioBypassesDax() || m_radio->daxTxStreamReady()) {
        m_txStreamWaitSinceMs = -1;
        return true;
    }
    const qint64 nowMs = m_csmaClock.elapsed();
    QString failure;
    if (m_txStreamWaitSinceMs < 0) {
        m_txStreamWaitSinceMs = nowMs;
        m_radio->noteDaxTxInput(m_digi->head().input);
        appendSystemLine(QStringLiteral("Requesting DAX TX stream for AetherModem TX."));
        qCInfo(lcAx25) << "AX.25 TX requesting DAX TX stream";
        if (!m_radio->ensureDaxTxStream(DaxTxRequestReason::AetherModemAx25Tx)) {
            failure = QStringLiteral("DAX TX stream policy rejected stream creation");
        }
    } else if (nowMs - m_txStreamWaitSinceMs >= kTxStreamWaitTimeoutMs) {
        failure = QStringLiteral("DAX TX stream did not arrive within %1 ms — this radio may "
                                 "have no DAX transport").arg(kTxStreamWaitTimeoutMs);
    }
    if (failure.isEmpty()) {
        scheduleCsmaRetry(CsmaGate::kBusyPollMs);
        return false;
    }
    appendSystemLine(QStringLiteral("Dropping %1 queued TX frame(s): %2.")
        .arg(m_digi->size()).arg(failure));
    qCWarning(lcAx25).noquote() << "AX.25 TX queue dropped:" << failure;
    dropAllQueuedTx();
    return false;
}

void Ax25HfPacketDecodeDialog::maybeStartNextKissTx()
{
    if (m_digi->isEmpty()) {
        m_txStreamWaitSinceMs = -1;
        return;
    }
    if (m_txActive || m_txPendingStream) {
        return; // finishTransmit() re-drains when the current TX completes
    }
    if (!m_audio || !m_radio) {
        const int dropped = m_digi->size();
        dropAllQueuedTx();
        m_kissTxBusyRetries = 0;
        if (dropped > 0) {
            appendSystemLine(QStringLiteral(
                "KISS TX backlog (%1 frames) dropped: audio engine or radio went away.")
                .arg(dropped));
            qCWarning(lcAx25).noquote()
                << "KISS TX backlog dropped — audio/radio not ready. frames="
                << dropped;
        }
        return;
    }
    if (m_radio->isRadioTransmitting() || m_radio->transmitModel().isTransmitting()) {
        ++m_kissTxBusyRetries;
        if (m_kissTxBusyRetries > kMaxKissTxBusyRetries) {
            // Give up on the head-of-queue frame and move on. A stuck PTT
            // shouldn't permanently jam every subsequent frame behind it.
            dropQueuedTx();
            const int retries = m_kissTxBusyRetries;
            m_kissTxBusyRetries = 0;
            appendSystemLine(QStringLiteral(
                "KISS TX abandoned head frame: radio stayed transmitting for "
                "%1 retries (~%2 s); trying next.")
                .arg(retries).arg(retries / 4));
            qCWarning(lcAx25).noquote()
                << "KISS TX abandoned head-of-queue frame after radio-busy "
                   "retries. retries=" << retries
                << "cap=" << kMaxKissTxBusyRetries;
            QTimer::singleShot(0, this, [this] { maybeStartNextKissTx(); });
            return;
        }
        scheduleCsmaRetry(250); // radio busy; retry
        return;
    }

    const QByteArray headRaw = m_digi->head().raw;
    if (!m_digi->head().input.valid() || (m_terminal && m_terminal->link()->isAcknowledged(headRaw))
        || (m_pms && m_pms->link()->isAcknowledged(headRaw))
        || (m_agwpe && m_agwpe->server()->link()->isAcknowledged(headRaw))) {
        dropQueuedTx();
        QTimer::singleShot(0, this, [this] { maybeStartNextKissTx(); });
        return;
    }

    // First, so nothing waits between the carrier check and keying.
    if (!queuedTxStreamReady()) {
        return;
    }

    if (m_receive && m_receive->isEnabled()) {
        const CsmaGate::Decision decision =
            m_digi->checkChannel(m_csmaClock.elapsed(), m_receive->channelBusy());
        if (decision.action == CsmaGate::Action::Wait) {
            scheduleCsmaRetry(decision.waitMs);
            return;
        }
        if (decision.action == CsmaGate::Action::Drop) {
            appendSystemLine(QStringLiteral(
                "Dropped a waiting TX frame: no clear slot on a busy channel within %1 s.")
                .arg(CsmaGate::kMaxBusyMs / 1000));
            qCWarning(lcAx25).noquote() << "CSMA dropped a frame: no clear slot";
            dropQueuedTx();
            QTimer::singleShot(0, this, [this] { maybeStartNextKissTx(); });
            return;
        }
    }

    const auto pending = m_digi->dequeue();
    const QByteArray frame = pending.raw;
    m_kissTxBusyRetries = 0;
    auto config = m_shimConfig;
    if (pending.kiss.txDelayMs) {
        config.txPreambleFlags = std::clamp(
            static_cast<int>(std::lround(*pending.kiss.txDelayMs * std::max(1, config.baud) / 8000.0)),
            1, 255);
    }
    Ax25TransmitResult tx = ax25BuildTransmitAudioFromFrame(config, frame);
    if (!tx.ok) {
        appendSystemLine(QStringLiteral("KISS TX packetization failed: %1.").arg(tx.error));
        qCWarning(lcAx25).noquote() << "KISS TX packetization failed:" << tx.error;
        notifyLinksTxDropped(frame);
        QTimer::singleShot(0, this, [this] { maybeStartNextKissTx(); }); // skip to next frame
        return;
    }
    m_txFromDigi = pending.digi;
    m_txActiveFrame = frame;
    m_txTailOverrideMs = pending.kiss.txTailMs;
    beginTransmission(tx, true, pending.input);
}

void Ax25HfPacketDecodeDialog::refreshTncStatus()
{
    if (!m_tncStatusValue)
        return;
    const bool listening = m_kissServer && m_kissServer->isListening();
    if (listening) {
        m_tncStatusValue->setText(QStringLiteral("Listening on %1  |  %2 client(s)  |  RX %3  TX %4")
            .arg(m_kissServer->port())
            .arg(m_kissServer->clientCount())
            .arg(m_kissRxCount)
            .arg(m_kissTxCount));
    } else {
        m_tncStatusValue->setText(QStringLiteral("Stopped"));
    }
    if (m_tncStatusDot) {
        m_tncStatusDot->setFixedSize(12, 12);
        ThemeManager::instance().applyStyleSheet(m_tncStatusDot, listening
            ? QStringLiteral("background: {{color.accent.success}}; border-radius: 6px;")
            : QStringLiteral("background: {{color.canon.muted}}; border-radius: 6px;"));
    }
}

// ---------------------------------------------------------------------------
// TNC Terminal tab (connected-mode AX.25 client)
// ---------------------------------------------------------------------------

QWidget* Ax25HfPacketDecodeDialog::buildTerminalPage()
{
    auto* page = new QWidget(m_tabStack);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // Unified Concept A terminal card: micro-header + 80-col CP437/ANSI
    // direct-typing viewport + slim keyboard-hint footer.
    m_terminalCard = panel(QStringLiteral("TerminalCard"), page);
    m_terminalCard->setProperty("focused", false);
    auto* cardLayout = new QVBoxLayout(m_terminalCard);
    cardLayout->setContentsMargins(1, 1, 1, 1);
    cardLayout->setSpacing(0);

    // --- Micro-header bar -----------------------------------------------------
    auto* header = panel(QStringLiteral("TerminalHeader"), m_terminalCard);
    auto* headerRow = new QHBoxLayout(header);
    headerRow->setContentsMargins(12, 6, 12, 6);
    headerRow->setSpacing(10);

    m_terminalModePill = panel(QStringLiteral("TerminalModePill"), header);
    auto* pillRow = new QHBoxLayout(m_terminalModePill);
    pillRow->setContentsMargins(8, 2, 8, 2);
    pillRow->setSpacing(6);
    m_terminalModeDot = new QLabel(m_terminalModePill);
    m_terminalModeDot->setFixedSize(8, 8);
    pillRow->addWidget(m_terminalModeDot);
    m_terminalModeText = new QLabel(QStringLiteral("CMD"), m_terminalModePill);
    m_terminalModeText->setObjectName(QStringLiteral("TerminalModeText"));
    pillRow->addWidget(m_terminalModeText);
    headerRow->addWidget(m_terminalModePill);

    auto* myCallTag = sectionLabel(QStringLiteral("MYCALL"), header);
    headerRow->addWidget(myCallTag);
    m_terminalMyCallValue = new QLabel(QStringLiteral("(unset)"), header);
    m_terminalMyCallValue->setObjectName(QStringLiteral("TerminalMyCallValue"));
    headerRow->addWidget(m_terminalMyCallValue);

    auto* sep = new QLabel(QStringLiteral("\u2502"), header);
    ThemeManager::instance().applyStyleSheet(sep, QStringLiteral("color: {{color.canon.line}};"));
    headerRow->addWidget(sep);

    m_terminalConnValue = new QLabel(QStringLiteral("DISCONNECTED"), header);
    m_terminalConnValue->setObjectName(QStringLiteral("TerminalConnValue"));
    headerRow->addWidget(m_terminalConnValue);

    headerRow->addStretch(1);

    m_terminalTelemetry = new QLabel(header);
    m_terminalTelemetry->setObjectName(QStringLiteral("TerminalTelemetry"));
    headerRow->addWidget(m_terminalTelemetry);

    m_terminalLogPill = new QPushButton(QStringLiteral("LOG OFF"), header);
    m_terminalLogPill->setObjectName(QStringLiteral("TerminalPill"));
    m_terminalLogPill->setCheckable(true);
    m_terminalLogPill->setFocusPolicy(Qt::TabFocus);
    m_terminalLogPill->setAccessibleName(QStringLiteral("Session transcript logging"));
    m_terminalLogPill->setAccessibleDescription(
        QStringLiteral("Toggle writing the terminal transcript to a timestamped log file."));
    m_terminalLogPill->setToolTip(QStringLiteral("Toggle session logging (LOG ON/OFF)"));
    headerRow->addWidget(m_terminalLogPill);

    m_terminalMonPill = new QPushButton(QStringLiteral("MON OFF"), header);
    m_terminalMonPill->setObjectName(QStringLiteral("TerminalPill"));
    m_terminalMonPill->setCheckable(true);
    m_terminalMonPill->setFocusPolicy(Qt::TabFocus);
    m_terminalMonPill->setAccessibleName(QStringLiteral("On-air frame monitor"));
    m_terminalMonPill->setAccessibleDescription(
        QStringLiteral("Toggle displaying decoded on-air AX.25 frames while in command mode."));
    m_terminalMonPill->setToolTip(QStringLiteral("Toggle on-air packet monitor (MON ON/OFF)"));
    headerRow->addWidget(m_terminalMonPill);

    m_terminalHelpPill = new QPushButton(QStringLiteral("?"), header);
    m_terminalHelpPill->setObjectName(QStringLiteral("TerminalHelpPill"));
    m_terminalHelpPill->setFocusPolicy(Qt::TabFocus);
    m_terminalHelpPill->setAccessibleName(QStringLiteral("TNC command help"));
    m_terminalHelpPill->setAccessibleDescription(
        QStringLiteral("Print available TNC commands in the terminal."));
    m_terminalHelpPill->setToolTip(QStringLiteral("Print TNC command reference (HELP)"));
    headerRow->addWidget(m_terminalHelpPill);

    cardLayout->addWidget(header);

    // --- Direct-typing 80-col CP437 / ANSI-BBS terminal viewport --------------
    m_terminalWidget = new TncTerminalWidget(m_terminalCard);
    markTxKeying(m_terminalWidget);
    m_terminalWidget->setCompletionProvider([this](const QString& input) -> QStringList {
        return m_terminal ? m_terminal->completionCandidates(input) : QStringList{};
    });
    m_terminalWidget->setAirtimeEstimator([this](const QString& text) -> TncTerminal::AirtimeEstimate {
        return m_terminal ? m_terminal->estimateAirtime(text) : TncTerminal::AirtimeEstimate{};
    });
    cardLayout->addWidget(m_terminalWidget, 1);

    // --- Slim footer hint strip -----------------------------------------------
    auto* footer = panel(QStringLiteral("TerminalFooter"), m_terminalCard);
    auto* footerRow = new QHBoxLayout(footer);
    footerRow->setContentsMargins(12, 4, 12, 4);
    footerRow->setSpacing(12);

    m_terminalFocusHint = new QLabel(QStringLiteral("Click terminal to focus"), footer);
    m_terminalFocusHint->setObjectName(QStringLiteral("TerminalFooterHint"));
    footerRow->addWidget(m_terminalFocusHint);
    footerRow->addStretch(1);

    auto* keysHint = new QLabel(
        QStringLiteral("Tab: complete  \u00b7  \u2191\u2193: history  \u00b7  Ctrl+C: cmd mode  \u00b7  Ctrl+L: clear"),
        footer);
    keysHint->setObjectName(QStringLiteral("TerminalFooterHint"));
    footerRow->addWidget(keysHint);

    cardLayout->addWidget(footer);
    layout->addWidget(m_terminalCard, 1);

    // --- Wiring ---------------------------------------------------------------
    connect(m_terminalWidget, &TncTerminalWidget::lineSubmitted,
            this, &Ax25HfPacketDecodeDialog::submitTerminalLine);
    connect(m_terminalWidget, &TncTerminalWidget::escapeRequested, this, [this] {
        if (m_terminal) {
            m_terminal->enterCommandMode();
        }
    });
    connect(m_terminalWidget, &TncTerminalWidget::clearRequested, this, [this] {
        if (m_terminal) {
            m_terminal->noteScreenCleared();
        }
    });
    connect(m_terminalWidget, &TncTerminalWidget::focusStateChanged, this, [this](bool focused) {
        if (m_terminalCard) {
            m_terminalCard->setProperty("focused", focused);
            m_terminalCard->style()->unpolish(m_terminalCard);
            m_terminalCard->style()->polish(m_terminalCard);
        }
        refreshTerminalStatus();
    });
    connect(m_terminalLogPill, &QPushButton::clicked, this, [this](bool checked) {
        if (m_terminal) {
            m_terminal->setLogging(checked);
            applyTerminalConfigFromTerminal(true);
        }
        if (m_terminalWidget) {
            m_terminalWidget->setFocus();
        }
    });
    connect(m_terminalMonPill, &QPushButton::clicked, this, [this](bool checked) {
        if (m_terminal) {
            m_terminal->setMonitorEnabled(checked);
            applyTerminalConfigFromTerminal(true);
        }
        if (m_terminalWidget) {
            m_terminalWidget->setFocus();
        }
    });
    connect(m_terminalHelpPill, &QPushButton::clicked, this, [this] {
        if (m_terminal) {
            m_terminal->printHelp();
        }
        if (m_terminalWidget) {
            m_terminalWidget->setFocus();
        }
    });

    // Restore persisted config from the single nested object (Principle V).
    TerminalSettings::migrateLegacy();
    const TerminalSettings saved = TerminalSettings::load();
    m_lastDialedCall = saved.lastCall;
    if (m_terminal) {
        m_terminal->setMyCall(saved.myCall);
        m_terminal->setLastPeerCall(saved.lastCall);
        m_terminal->setRetryOverrideSecs(saved.retrySecs);
        m_terminal->setMaxRetries(saved.maxTries);
        m_terminal->setPaclenOverride(saved.paclen);
        m_terminal->setTxTailMs(saved.txTailMs);
        m_terminal->setTxDelayFlags(saved.txPreambleFlags);
        m_terminal->setMonitorEnabled(saved.monitorEnabled);
        m_terminal->setAnsiEnabled(saved.ansiEnabled);
        AnsiTerminalBuffer::Charset savedCharset = AnsiTerminalBuffer::Charset::Cp437;
        if (saved.charset.compare(QLatin1String("UTF8"), Qt::CaseInsensitive) == 0) {
            savedCharset = AnsiTerminalBuffer::Charset::Utf8;
        } else if (saved.charset.compare(QLatin1String("LATIN1"), Qt::CaseInsensitive) == 0) {
            savedCharset = AnsiTerminalBuffer::Charset::Latin1;
        }
        m_terminal->setCharset(savedCharset);
    }

    return page;
}

void Ax25HfPacketDecodeDialog::submitTerminalLine(const QString& line)
{
    if (!m_terminal) {
        return;
    }
    if (m_terminal->requiresTxAuthorization(line)) {
        if (!setTxProgram(TxProgram::Terminal, true)) {
            m_terminal->reportLocalNotice(
                QStringLiteral("*** Transmit unavailable (radio not ready or receive-only)"));
            return;
        }
    }
    m_terminal->submitLine(line);
    disarmTerminalTxProgramIfIdle();
}

void Ax25HfPacketDecodeDialog::disarmTerminalTxProgramIfIdle()
{
    if (!m_terminal || m_terminal->isConnected() || m_terminal->isConnecting()
        || m_terminal->isConokEnabled()) {
        return;
    }
    if (m_terminal->link() && m_terminal->link()->state() != Ax25Connection::State::Disconnected) {
        return;
    }
    // Clear the stored program without cancelling any final DISC/UA frame
    // already queued in m_digi (each queued frame carries its derived request).
    m_txPrograms[static_cast<std::size_t>(TxProgram::Terminal)] = {};
    m_terminal->setTransmitProgram({});
}

void Ax25HfPacketDecodeDialog::disarmTerminalOnRadioChange(const QString& reason)
{
    const bool wasConok = m_terminal && m_terminal->isConokEnabled();
    const bool hadLink = m_terminal
        && (m_terminal->isConnected() || m_terminal->isConnecting()
            || (m_terminal->link()
                && m_terminal->link()->state() != Ax25Connection::State::Disconnected));
    if (m_terminal) {
        m_terminal->setConokEnabled(false);
        if (hadLink) {
            m_terminal->reset();
        }
        if (wasConok) {
            m_terminal->reportLocalNotice(
                QStringLiteral("*** CONOK disabled: %1").arg(reason));
        }
    }
    (void)setTxProgram(TxProgram::Terminal, false);
    refreshTerminalStatus();
}

void Ax25HfPacketDecodeDialog::recheckTerminalConokAgainstPms(const QString& reason)
{
    if (!m_pms || !m_pms->isEnabled() || !m_terminal || !m_terminal->isConokEnabled()) {
        return;
    }
    if (validateTerminalConok().isEmpty()) {
        return;
    }
    m_terminal->setConokEnabled(false);
    m_terminal->reportLocalNotice(QStringLiteral("*** CONOK disabled: %1").arg(reason));
    disarmTerminalTxProgramIfIdle();
}

QString Ax25HfPacketDecodeDialog::validateTerminalConok() const
{
    if (!m_terminal || !m_pms || !m_pms->isEnabled()) {
        return {};
    }
    const QString my = m_terminal->myCall();
    if (my.isEmpty()) {
        return {};
    }
    const QString pmsListen = m_pms->listenCallsign();
    const QString pmsAlias = m_pms->aliasCallsign();
    if ((!pmsListen.isEmpty() && my.compare(pmsListen, Qt::CaseInsensitive) == 0)
        || (!pmsAlias.isEmpty() && my.compare(pmsAlias, Qt::CaseInsensitive) == 0)) {
        return QStringLiteral(
            "CONOK refused: MYCALL %1 collides with enabled Mailbox (PMS). "
            "Use a different SSID or disable Mailbox first.").arg(my);
    }
    return {};
}

void Ax25HfPacketDecodeDialog::applyTerminalConfigFromTerminal(bool persist)
{
    if (!m_terminal) {
        return;
    }
    m_txTailMs = m_terminal->txTailMs();
    m_shimConfig.txPreambleFlags = m_terminal->txDelayFlags();
    if (m_terminalWidget) {
        m_terminalWidget->setAnsiEnabled(m_terminal->isAnsiEnabled());
        m_terminalWidget->setCharset(m_terminal->charset());
    }
    // A live link has adapted its timing, so display settings must not reset it.
    if (linkTimingInputs() != m_linkTimingInputs) {
        applyLinkTimingProfile();
    }
    if (persist) {
        TerminalSettings s = TerminalSettings::load();
        s.myCall = m_terminal->myCall();
        s.lastCall = m_lastDialedCall;
        s.retrySecs = m_terminal->retryOverrideSecs();
        s.maxTries = m_terminal->maxRetries();
        s.paclen = m_terminal->paclenOverride();
        s.txTailMs = m_terminal->txTailMs();
        s.txPreambleFlags = m_terminal->txDelayFlags();
        s.logEnabled = m_terminal->isLogging();
        s.monitorEnabled = m_terminal->isMonitorEnabled();
        s.ansiEnabled = m_terminal->isAnsiEnabled();
        s.charset = m_terminal->charset() == AnsiTerminalBuffer::Charset::Utf8
            ? QStringLiteral("UTF8")
            : (m_terminal->charset() == AnsiTerminalBuffer::Charset::Latin1
                   ? QStringLiteral("LATIN1") : QStringLiteral("CP437"));
        s.save();
    }
    refreshTerminalStatus();
}

void Ax25HfPacketDecodeDialog::printTerminalBanner()
{
    if (!m_terminalWidget || !m_terminal) {
        return;
    }
    const QString version =
#ifdef AETHERSDR_VERSION
        QStringLiteral("v") + QString::fromLatin1(AETHERSDR_VERSION);
#else
        QString();
#endif
    const QString profileDesc = ax25ModemProfileName(m_shimConfig.profile);
    m_terminalWidget->appendLocalText(
        QStringLiteral("AetherModem TNC %1 \u2014 AX.25 Connected Mode (%2)\n"
                       "Type HELP for commands, DISP for parameters, or C <call> to connect.\n\n")
            .arg(version, profileDesc),
        TncTerminal::OutputKind::CommandResult);
}

void Ax25HfPacketDecodeDialog::refreshTerminalStatus()
{
    if (!m_terminal) {
        return;
    }
    const bool connected = m_terminal->isConnected();
    const bool connecting = m_terminal->isConnecting();
    const bool converse = connected && m_terminal->mode() == TncTerminal::Mode::Converse;

    if (m_terminalWidget) {
        m_terminalWidget->setMode(m_terminal->mode());
    }

    if (m_terminalModeDot && m_terminalModeText) {
        const QString dotColor = converse ? QStringLiteral("{{color.accent.success}}")
            : (connecting ? QStringLiteral("{{color.accent.warning}}")
                          : QStringLiteral("{{color.canon.cyan}}"));
        ThemeManager::instance().applyStyleSheet(m_terminalModeDot,
            QStringLiteral("background: %1; border-radius: 4px;").arg(dotColor));
        m_terminalModeText->setText(converse ? QStringLiteral("CONV")
            : (connecting ? QStringLiteral("CONN") : QStringLiteral("CMD")));
        ThemeManager::instance().applyStyleSheet(m_terminalModeText,
            QStringLiteral("color: %1; font-size: 11px; font-weight: 700;").arg(dotColor));
    }

    if (m_terminalMyCallValue) {
        m_terminalMyCallValue->setText(
            m_terminal->hasMyCall() ? m_terminal->myCall() : QStringLiteral("(unset)"));
    }

    if (m_terminalConnValue) {
        if (connected) {
            m_terminalConnValue->setText(QStringLiteral("CONNECTED %1").arg(m_terminal->peerCall()));
            ThemeManager::instance().applyStyleSheet(m_terminalConnValue,
                QStringLiteral("color: {{color.canon.aqua}}; font-size: 12px; font-weight: 600;"));
        } else if (connecting) {
            m_terminalConnValue->setText(QStringLiteral("CONNECTING %1...").arg(m_terminal->peerCall()));
            ThemeManager::instance().applyStyleSheet(m_terminalConnValue,
                QStringLiteral("color: {{color.accent.warning}}; font-size: 12px; font-weight: 600;"));
        } else if (m_terminal->isConokEnabled()) {
            m_terminalConnValue->setText(QStringLiteral("LISTENING (CONOK)"));
            ThemeManager::instance().applyStyleSheet(m_terminalConnValue,
                QStringLiteral("color: {{color.accent.success}}; font-size: 12px; font-weight: 600;"));
        } else {
            m_terminalConnValue->setText(QStringLiteral("DISCONNECTED"));
            ThemeManager::instance().applyStyleSheet(m_terminalConnValue,
                QStringLiteral("color: {{color.canon.muted}}; font-size: 12px; font-weight: 600;"));
        }
    }

    if (m_terminalTelemetry) {
        m_terminalTelemetry->setText(m_terminal->compactTelemetry());
    }

    if (m_terminalLogPill) {
        const bool logOn = m_terminal->isLogging();
        const QSignalBlocker b(m_terminalLogPill);
        m_terminalLogPill->setChecked(logOn);
        m_terminalLogPill->setText(logOn ? QStringLiteral("LOG ON") : QStringLiteral("LOG OFF"));
    }

    if (m_terminalMonPill) {
        const bool monOn = m_terminal->isMonitorEnabled();
        const QSignalBlocker b(m_terminalMonPill);
        m_terminalMonPill->setChecked(monOn);
        m_terminalMonPill->setText(monOn ? QStringLiteral("MON ON") : QStringLiteral("MON OFF"));
    }

    if (m_terminalFocusHint) {
        const bool focused = m_terminalWidget && m_terminalWidget->hasFocus();
        if (!focused) {
            m_terminalFocusHint->setText(QStringLiteral("Click terminal to focus"));
        } else if (converse) {
            const QString cs = m_terminal->charset() == AnsiTerminalBuffer::Charset::Utf8
                ? QStringLiteral("UTF8")
                : (m_terminal->charset() == AnsiTerminalBuffer::Charset::Latin1
                       ? QStringLiteral("LATIN1") : QStringLiteral("CP437"));
            m_terminalFocusHint->setText(
                QStringLiteral("Keyboard focused \u00b7 Converse (80-col %1)").arg(cs));
        } else {
            m_terminalFocusHint->setText(QStringLiteral("Keyboard focused \u00b7 Direct input"));
        }
    }

    // Persist the last BBS we dialed so Tab completion remembers it after restart.
    if (connected || connecting) {
        const QString peer = m_terminal->peerCall();
        if (!peer.isEmpty() && peer != m_lastDialedCall) {
            m_lastDialedCall = peer;
            m_terminal->setLastPeerCall(peer);
            TerminalSettings s = TerminalSettings::load();
            s.lastCall = peer;
            s.save();
        }
    }
}

void Ax25HfPacketDecodeDialog::setDstarTabAvailable(bool connected, bool hasWaveforms)
{
    if (!m_dstarTab) {
        return;
    }
    const bool show = dstarTabAvailable(connected, hasWaveforms,
                                        kLocalDigitalVoiceWaveformAvailable);
    m_dstarTab->setVisible(show);
    if (show) {
        return;
    }
    if (m_radio) {
        m_radio->dstarModel().stop();
    }
    if (m_tabStack && m_dstarPage
        && m_tabStack->currentWidget() == m_dstarPage && m_ax25Tab) {
        m_ax25Tab->setChecked(true);
        m_tabStack->setCurrentIndex(0);
    }
}

void Ax25HfPacketDecodeDialog::updateTabChrome(int index)
{
    // The Terminal tab (stack index 2) wants the whole window: hide the shared
    // decode-log panel and give the tab stack the vertical stretch so the
    // transcript fills the viewport. On the APRS tab (index 0) the raw decode
    // log and the raw AX.25 TX row are debug chrome — shown only while Packet
    // Activity Debug is on (click the activity trace to toggle), so the
    // station table gets the full viewport in normal operation. Other tabs
    // keep the log panel below their controls.
    QWidget* page = m_tabStack ? m_tabStack->widget(index) : nullptr;
    const bool terminal = page == m_terminalPage;
    // HF Data brings its own log and status strip, as D-STAR does.
    const bool dstar = page == m_dstarPage || (m_data2gPage && page == m_data2gPage)
        || (m_gatewayPage && page == m_gatewayPage);
    const bool aprs = page == m_aprsPage;
    const bool digi = page == m_digiPage;
    const bool logVisible = !terminal && !dstar && !digi
        && (!aprs || m_diagnosticsDebugEnabled);
    if (m_logFrame)
        m_logFrame->setVisible(logVisible);
    if (m_txFrame)
        m_txFrame->setVisible(!dstar && m_diagnosticsDebugEnabled);
    if (m_statusBar)
        m_statusBar->setVisible(!dstar);
    if (auto* root = qobject_cast<QVBoxLayout*>(bodyWidget()->layout())) {
        root->setStretchFactor(m_tabStack, !logVisible ? 1 : (aprs || digi ? 3 : 0));
        if (m_logFrame) {
            root->setStretchFactor(m_logFrame, logVisible ? 1 : 0);
        }
    }
    if (terminal && m_terminalWidget) {
        m_terminalWidget->setFocus();
    }
}

// ---------------------------------------------------------------------------
// APRS client (APRS tab)
// ---------------------------------------------------------------------------

namespace {

// Compact "how long ago" for the station table: "42s", "5m", "3h 12m", "2d".
QString aprsAgeText(const QDateTime& utc)
{
    if (!utc.isValid())
        return QStringLiteral("—");
    const qint64 secs = qMax<qint64>(0, utc.secsTo(QDateTime::currentDateTimeUtc()));
    if (secs < 60)
        return QStringLiteral("%1s").arg(secs);
    if (secs < 3600)
        return QStringLiteral("%1m").arg(secs / 60);
    if (secs < 86400)
        return QStringLiteral("%1h %2m").arg(secs / 3600).arg((secs % 3600) / 60);
    return QStringLiteral("%1d").arg(secs / 86400);
}

// Station-table column order. TIME is the operator's wall clock (local),
// AGE keeps ticking so staleness is visible without doing date math.
enum AprsColumn {
    kColTime = 0,
    kColCall,
    kColSymbol,
    kColAge,
    kColPackets,
    kColGrid,
    kColDist,
    kColCrsSpd,
    kColText,
    kColCount,
};

// Item data roles for the station table. Qt::UserRole carries the payload
// the rest of the dialog reads (callsign / lastHeard msecs); the rest are
// internal to sorting, age-fading, and icon refresh.
constexpr int kAprsSortRole = Qt::UserRole + 1; // numeric sort key (double)
constexpr int kAprsFadeRole = Qt::UserRole + 2; // last applied fade step
constexpr int kAprsSymRole = Qt::UserRole + 3;  // "S:<table><code>" or "W:<n>"

// QTableWidgetItem sorts by display text; give numeric columns (time, age,
// packets, distance, speed) a real sort key instead.
class AprsSortItem final : public QTableWidgetItem {
public:
    using QTableWidgetItem::QTableWidgetItem;
    bool operator<(const QTableWidgetItem& other) const override
    {
        const QVariant a = data(kAprsSortRole);
        const QVariant b = other.data(kAprsSortRole);
        if (a.isValid() && b.isValid())
            return a.toDouble() < b.toDouble();
        return QTableWidgetItem::operator<(other);
    }
};

// Age-fade: rows at full brightness for 5 minutes, then a linear fade down
// to 50% at 30 minutes, where they stay. Active stations pop; the roster's
// overnight tail recedes without disappearing.
constexpr qint64 kAprsFadeStartSecs = 5 * 60;
constexpr qint64 kAprsFadeEndSecs = 30 * 60;

void applyAprsRowFade(QTableWidget* table, int row)
{
    auto* ageItem = table->item(row, kColAge);
    if (!ageItem)
        return;
    const qint64 secs =
        (QDateTime::currentMSecsSinceEpoch()
         - ageItem->data(Qt::UserRole).toLongLong()) / 1000;
    qreal opacity = 1.0;
    if (secs >= kAprsFadeEndSecs) {
        opacity = 0.5;
    } else if (secs > kAprsFadeStartSecs) {
        opacity = 1.0 - 0.5 * qreal(secs - kAprsFadeStartSecs)
                            / qreal(kAprsFadeEndSecs - kAprsFadeStartSecs);
    }
    // Quantize to 5% steps so the per-second tick only repaints rows whose
    // fade bucket actually changed.
    const int step = qRound(opacity * 20.0);
    if (ageItem->data(kAprsFadeRole).toInt() == step)
        return;
    ageItem->setData(kAprsFadeRole, step);

    QColor text(0xc2, 0xcc, 0xdb);
    text.setAlphaF(step / 20.0);
    for (int col = 0; col < kColCount; ++col) {
        if (auto* item = table->item(row, col))
            item->setForeground(text);
    }
    if (auto* sym = table->item(row, kColSymbol)) {
        const QString spec = sym->data(kAprsSymRole).toString();
        QColor stroke(0xae, 0xb9, 0xcc);
        stroke.setAlphaF(step / 20.0);
        if (spec.startsWith(QLatin1String("W:"))) {
            sym->setIcon(aprsicons::weatherIcon(spec.mid(2).toInt(), stroke));
        } else if (spec.startsWith(QLatin1String("S:")) && spec.size() == 4) {
            sym->setIcon(aprsicons::symbolIcon(spec.at(2).toLatin1(),
                                               spec.at(3).toLatin1(), stroke));
        }
    }
}

// The on-air-common symbols offered for our own beacon; data() carries the
// two-character table+code pair.
struct AprsSymbolChoice { const char* pair; const char* name; };
constexpr AprsSymbolChoice kAprsSymbolChoices[] = {
    { "/-",  "Home" },
    { "/y",  "Yagi at QTH" },
    { "/>",  "Car" },
    { "/j",  "Jeep" },
    { "/k",  "Truck" },
    { "/u",  "Truck (18-wheeler)" },
    { "/v",  "Van" },
    { "/R",  "RV" },
    { "/<",  "Motorcycle" },
    { "/b",  "Bicycle" },
    { "/[",  "Jogger" },
    { "/s",  "Power boat" },
    { "/Y",  "Sailboat" },
    { "/'",  "Small aircraft" },
    { "/O",  "Balloon" },
    { "/r",  "Repeater" },
    { "\\#", "Digipeater" },
    { "/_",  "Weather station" },
};

void fillAprsSymbolCombo(QComboBox* combo, const QString& selected)
{
    combo->setIconSize(QSize(16, 16));
    for (const AprsSymbolChoice& choice : kAprsSymbolChoices) {
        combo->addItem(aprsicons::symbolIcon(choice.pair[0], choice.pair[1]),
                       QString::fromLatin1(choice.name),
                       QString::fromLatin1(choice.pair, 2));
    }
    const int symbolIndex = combo->findData(selected);
    combo->setCurrentIndex(qMax(0, symbolIndex));
}

} // namespace

void Ax25HfPacketDecodeDialog::buildAprsUi(QWidget* page, QVBoxLayout* pageLayout)
{
    // ── Station + beacon configuration ────────────────────────────────────
    auto* configFrame = panel(QStringLiteral("ControlsFrame"), page);
    auto* config = new QGridLayout(configFrame);
    config->setContentsMargins(16, 12, 16, 12);
    config->setHorizontalSpacing(12);
    config->setVerticalSpacing(8);

    config->addWidget(sectionLabel(QStringLiteral("MY CALLSIGN"), configFrame), 0, 0);
    m_aprsMyCall = new QLineEdit(configFrame);
    m_aprsMyCall->setPlaceholderText(QStringLiteral("N0CALL-9"));
    m_aprsMyCall->setMaximumWidth(140);
    m_aprsMyCall->setText(AprsSettings::myCall());
    config->addWidget(m_aprsMyCall, 1, 0);

    config->addWidget(sectionLabel(QStringLiteral("SYMBOL"), configFrame), 0, 1);
    m_aprsSymbol = new QComboBox(configFrame);
    fillAprsSymbolCombo(m_aprsSymbol, AprsSettings::symbol());
    config->addWidget(m_aprsSymbol, 1, 1);

    config->addWidget(sectionLabel(QStringLiteral("PATH"), configFrame), 0, 2);
    m_aprsPath = new QLineEdit(configFrame);
    m_aprsPath->setMaximumWidth(180);
    m_aprsPath->setText(AprsSettings::path());
    m_aprsPath->setToolTip(QStringLiteral(
        "Digipeater path for beacons and messages (comma-separated, e.g. WIDE1-1,WIDE2-1)."));
    config->addWidget(m_aprsPath, 1, 2);

    config->addWidget(sectionLabel(QStringLiteral("BEACON"), configFrame), 0, 3, 1, 4);
    m_aprsBeaconEnable = new QCheckBox(QStringLiteral("Every"), configFrame);
    config->addWidget(m_aprsBeaconEnable, 1, 3);
    m_aprsBeaconInterval = new QSpinBox(configFrame);
    m_aprsBeaconInterval->setRange(1, 24 * 60);
    m_aprsBeaconInterval->setSuffix(QStringLiteral(" min"));
    m_aprsBeaconInterval->setValue(AprsSettings::beaconIntervalMinutes());
    config->addWidget(m_aprsBeaconInterval, 1, 4);
    m_aprsBeaconText = new QLineEdit(configFrame);
    m_aprsBeaconText->setPlaceholderText(QStringLiteral("Beacon status text"));
    m_aprsBeaconText->setText(AprsSettings::beaconText());
    config->addWidget(m_aprsBeaconText, 1, 5);
    m_aprsBeaconNow = new QPushButton(QStringLiteral("Beacon Now"), configFrame);
    markTxKeying(m_aprsBeaconNow);   // transmits an APRS beacon → keys TX (#3646)
    config->addWidget(m_aprsBeaconNow, 1, 6);
    config->setColumnStretch(5, 1);

    // Position source row: GPS readout plus the manual fallback fields.
    auto* posRow = new QHBoxLayout;
    posRow->setSpacing(10);
    posRow->addWidget(sectionLabel(QStringLiteral("POSITION"), configFrame));
    m_aprsPositionValue = new QLabel(configFrame);
    m_aprsPositionValue->setObjectName(QStringLiteral("StatusValue"));
    posRow->addWidget(m_aprsPositionValue, 1);
    posRow->addWidget(sectionLabel(QStringLiteral("GRID"), configFrame));
    m_aprsManualGrid = new QLineEdit(configFrame);
    m_aprsManualGrid->setPlaceholderText(QStringLiteral("JN48Qm"));
    m_aprsManualGrid->setMaximumWidth(90);
    m_aprsManualGrid->setToolTip(
        QStringLiteral("Maidenhead grid locator — fills the LAT/LON fields"));
    posRow->addWidget(m_aprsManualGrid);
    posRow->addWidget(sectionLabel(QStringLiteral("MANUAL LAT"), configFrame));
    m_aprsManualLat = new QLineEdit(configFrame);
    m_aprsManualLat->setPlaceholderText(QStringLiteral("48.2700"));
    m_aprsManualLat->setMaximumWidth(110);
    m_aprsManualLat->setValidator(
        new DecimalPointValidator(-90.0, 90.0, 6, m_aprsManualLat));
    m_aprsManualLat->setText(AprsSettings::manualLat());
    posRow->addWidget(m_aprsManualLat);
    posRow->addWidget(sectionLabel(QStringLiteral("LON"), configFrame));
    m_aprsManualLon = new QLineEdit(configFrame);
    m_aprsManualLon->setPlaceholderText(QStringLiteral("-116.5600"));
    m_aprsManualLon->setMaximumWidth(110);
    m_aprsManualLon->setValidator(
        new DecimalPointValidator(-180.0, 180.0, 6, m_aprsManualLon));
    m_aprsManualLon->setText(AprsSettings::manualLon());
    posRow->addWidget(m_aprsManualLon);

    // Lat/lon is the persisted source of truth; derive the grid box from it on
    // open so it round-trips instead of showing blank. Nothing extra is stored.
    {
        bool initLatOk = false, initLonOk = false;
        const double initLat = m_aprsManualLat->text().toDouble(&initLatOk);
        const double initLon = m_aprsManualLon->text().toDouble(&initLonOk);
        if (initLatOk && initLonOk)
            m_aprsManualGrid->setText(MaidenheadLocator::toMaidenhead(initLat, initLon));
    }

    config->addLayout(posRow, 2, 0, 1, 7);
    pageLayout->addWidget(configFrame);

    // ── Messaging row ──────────────────────────────────────────────────────
    auto* msgFrame = panel(QStringLiteral("ControlsFrame"), page);
    auto* msgLayout = new QHBoxLayout(msgFrame);
    msgLayout->setContentsMargins(16, 12, 16, 12);
    msgLayout->setSpacing(12);
    msgLayout->addWidget(sectionLabel(QStringLiteral("MESSAGE"), msgFrame));
    m_aprsMsgTo = new QLineEdit(msgFrame);
    m_aprsMsgTo->setPlaceholderText(QStringLiteral("To (N0CALL-7)"));
    m_aprsMsgTo->setMaximumWidth(150);
    msgLayout->addWidget(m_aprsMsgTo);

    // Message-services picker (#3569): a caret button next to the To field that
    // addresses well-known APRS gateways (SMS, email, Winlink, weather) and
    // seeds the matching command template, so operators don't have to memorize
    // callsigns and syntax. The ISS/satellite entry is routing-only — it shows a
    // path hint rather than mutating the To field or the TX path, which is more
    // surprising to undo (see the issue's "path coupling" note). The body must
    // NOT be uppercased anywhere on the send path: EMAIL-2 addresses and SMSGTE
    // aliases are case-sensitive (sendAprsMessageFromUi only uppercases the
    // addressee).
    struct AprsServiceEntry {
        const char* section;    // category header; empty reuses the prior one
        const char* label;      // menu item text
        const char* objectName; // stable id for the agent automation bridge (#3646)
        const char* addressee;  // To callsign; empty = routing-only (hint only)
        const char* body;       // seed for the message field; cursor lands at end
        const char* hint;       // one-line "what this does" + char limit
    };
    // objectName scheme is the full word "aprsService…" (not an "aprsSvc…"
    // abbreviation) on purpose: the agent automation bridge's TX-safety guard
    // (#3646) does an unanchored substring match for the CW-keying token "cwx",
    // and "aprsSvc" + "Wx…" spells "…svcWX…" → a false "cwx" hit that would block
    // the (RX-only) weather entry. The spelled-out prefix avoids that collision.
    static const AprsServiceEntry kAprsServices[] = {
        {"SMS", "SMS — text an SMS to a phone", "aprsServiceSms",
         "SMS", "@",
         "SMS (NA7Q gateway): \"@<10-digit-number> <message>\" (~67 chars). Replies "
         "return as APRS. Make an alias with \"#alias #add <name> <number>\"."},
        {"Email", "EMAIL-2 — send an email", "aprsServiceEmail2",
         "EMAIL-2", "",
         "EMAIL-2: \"<email@address> <message>\" (~67 chars). Send your own address "
         "once to register; \"get\" to EMAIL-2 retrieves held replies (~24h)."},
        {"Winlink", "WLNK-1 — APRSLink help (?)", "aprsServiceWlnkHelp",
         "WLNK-1", "?",
         "WLNK-1 APRSLink: send \"?\" for the command list (L, R#, SP, SMS, …)."},
        {"", "WLNK-1 — one-line email/SMS", "aprsServiceWlnkSms",
         "WLNK-1", "SMS ",
         "WLNK-1: \"SMS <email-or-callsign> <message>\" sends a one-line message "
         "over the Winlink radio-email bridge."},
        {"Weather", "WXBOT — forecast / METAR", "aprsServiceWxbot",
         "WXBOT", "",
         "WXBOT: \"Boston,MA\", \"KJFK\" (ICAO→METAR), a Maidenhead grid, or blank "
         "for your last-heard position. Comma required for City,ST."},
        {"Satellite / ISS", "ISS / ARISS digipeater — path hint", "aprsServiceIss",
         "", "",
         "ISS/ARISS digi (145.825 MHz): set TX PATH to \"ARISS\" (RS0ISS), not "
         "WIDE1-1,WIDE2-1. Keep messages ≤~60 chars; best on passes >30°."},
    };

    auto* serviceMenu = new QMenu(msgFrame);
    // Each service entry's hint is the addressing syntax the operator needs
    // (WXBOT's "City,ST" comma, the ARISS path); it is also what seedAprsService()
    // echoes into the log.  Qt shows it on hover only with this opt-in (#5546).
    serviceMenu->setToolTipsVisible(true);
    QString lastSection;
    for (const AprsServiceEntry& e : kAprsServices) {
        const QString section = QString::fromLatin1(e.section);
        if (!section.isEmpty() && section != lastSection) {
            serviceMenu->addSection(section);
            lastSection = section;
        }
        QAction* act = serviceMenu->addAction(QString::fromLatin1(e.label));
        act->setObjectName(QString::fromLatin1(e.objectName));
        act->setToolTip(QString::fromLatin1(e.hint));
        const QString addressee = QString::fromLatin1(e.addressee);
        const QString body = QString::fromLatin1(e.body);
        const QString hint = QString::fromLatin1(e.hint);
        connect(act, &QAction::triggered, this,
                [this, addressee, body, hint] { seedAprsService(addressee, body, hint); });
    }

    m_aprsServiceButton = new QToolButton(msgFrame);
    m_aprsServiceButton->setObjectName(QStringLiteral("AprsServiceMenuButton"));
    m_aprsServiceButton->setAccessibleName(QStringLiteral("APRS message services"));
    m_aprsServiceButton->setText(QStringLiteral("▾"));
    m_aprsServiceButton->setToolTip(QStringLiteral(
        "Address a common APRS service: SMS, email, Winlink, weather, ISS"));
    m_aprsServiceButton->setMenu(serviceMenu);
    m_aprsServiceButton->setPopupMode(QToolButton::InstantPopup);
    // A human mouse press opens the menu via Qt's built-in InstantPopup path.
    // We deliberately do NOT wire clicked()→open for the agent automation bridge
    // (#3646): a synthetic click arrives inside the bridge's socket-read callback,
    // and showing the menu's native popup window from there re-enters the macOS
    // GUI stack and segfaults intermittently (QMenu::popup → QCocoaWindow::
    // setVisible → QWindow::geometry). Driving this dropdown is a documented
    // bridge gap; the menu actions still carry stable objectNames so the bridge
    // can verify the seeded fields structurally.
    msgLayout->addWidget(m_aprsServiceButton);

    m_aprsMsgText = new QLineEdit(msgFrame);
    m_aprsMsgText->setPlaceholderText(
        QStringLiteral("Message text (sent with ack request, retries until acked)"));
    msgLayout->addWidget(m_aprsMsgText, 1);
    m_aprsMsgSend = new QPushButton(QStringLiteral("Send APRS Msg"), msgFrame);
    markTxKeying(m_aprsMsgSend);   // transmits an APRS message → keys TX (#3646)
    m_aprsMsgSend->setMinimumHeight(42);
    msgLayout->addWidget(m_aprsMsgSend);
    m_aprsEnvelope = new QPushButton(QStringLiteral("✉"), msgFrame);
    m_aprsEnvelope->setObjectName(QStringLiteral("EnvelopeButton"));
    m_aprsEnvelope->setMinimumHeight(42);
    m_aprsEnvelope->setToolTip(QStringLiteral("View APRS messages"));
    msgLayout->addWidget(m_aprsEnvelope);
    pageLayout->addWidget(msgFrame);

    // ── Station table ──────────────────────────────────────────────────────
    auto* tableFrame = panel(QStringLiteral("LogFrame"), page);
    auto* tableLayout = new QVBoxLayout(tableFrame);
    tableLayout->setContentsMargins(8, 6, 8, 6);
    tableLayout->setSpacing(0);
    m_aprsTable = new QTableWidget(tableFrame);
    m_aprsTable->setColumnCount(kColCount);
    m_aprsTable->setHorizontalHeaderLabels({
        QStringLiteral("TIME"), QStringLiteral("STATION"),
        QStringLiteral("SYMBOL"), QStringLiteral("AGE"),
        QStringLiteral("PKTS"), QStringLiteral("GRID"),
        QStringLiteral("DIST"), QStringLiteral("CRS/SPD"),
        QStringLiteral("STATUS / COMMENT"),
    });
    m_aprsTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_aprsTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_aprsTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_aprsTable->verticalHeader()->setVisible(false);
    m_aprsTable->verticalHeader()->setDefaultSectionSize(24);
    m_aprsTable->setAlternatingRowColors(true);
    m_aprsTable->setIconSize(QSize(16, 16));
    m_aprsTable->setShowGrid(false);
    m_aprsTable->setWordWrap(false);
    m_aprsTable->horizontalHeader()->setSectionResizeMode(kColText, QHeaderView::Stretch);
    m_aprsTable->setMinimumHeight(160);
    // Sortable headers; default order is most-recently-heard first. The
    // rebuild re-applies whatever column/order the operator last clicked.
    m_aprsTable->setSortingEnabled(true);
    m_aprsTable->horizontalHeader()->setSortIndicator(kColTime, Qt::DescendingOrder);
    m_aprsTable->horizontalHeader()->setSortIndicatorShown(true);
    m_aprsTable->setContextMenuPolicy(Qt::CustomContextMenu);
    tableLayout->addWidget(m_aprsTable);
    pageLayout->addWidget(tableFrame, 1);

    // ── Control wiring ─────────────────────────────────────────────────────
    connect(m_aprsMyCall, &QLineEdit::editingFinished,
            this, [this] { applyAprsConfigFromUi(true); });
    connect(m_aprsSymbol, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this](int) { applyAprsConfigFromUi(true); });
    connect(m_aprsPath, &QLineEdit::editingFinished,
            this, [this] { applyAprsConfigFromUi(true); });
    connect(m_aprsBeaconEnable, &QCheckBox::toggled,
            this, [this](bool enabled) {
        (void)setTxProgram(TxProgram::Beacon, enabled);
        applyAprsConfigFromUi(true);
    });
    connect(m_aprsBeaconInterval, qOverload<int>(&QSpinBox::valueChanged),
            this, [this](int) { applyAprsConfigFromUi(true); });
    connect(m_aprsBeaconText, &QLineEdit::editingFinished,
            this, [this] { applyAprsConfigFromUi(true); });
    connect(m_aprsManualGrid, &QLineEdit::editingFinished,
            this, [this] {
        const QString grid = m_aprsManualGrid->text().trimmed();
        if (grid.isEmpty())
            return;
        double lat = 0.0, lon = 0.0;
        if (!MaidenheadLocator::toLatLon(grid, lat, lon)) {
            ThemeManager::instance().applyStyleSheet(m_aprsManualGrid,
                QStringLiteral("QLineEdit { color: {{color.accent.danger}}; }"));
            return;
        }
        ThemeManager::instance().applyStyleSheet(m_aprsManualGrid, QString());
        m_aprsManualLat->setText(QString::number(lat, 'f', 4));
        m_aprsManualLon->setText(QString::number(lon, 'f', 4));
        applyAprsConfigFromUi(true);
    });
    connect(m_aprsManualLat, &QLineEdit::editingFinished,
            this, [this] { applyAprsConfigFromUi(true); });
    connect(m_aprsManualLon, &QLineEdit::editingFinished,
            this, [this] { applyAprsConfigFromUi(true); });
    connect(m_aprsBeaconNow, &QPushButton::clicked, this, [this] {
        const std::shared_ptr<TxController> controller = m_radio ? m_radio->localTxController() : nullptr;
        if (!controller) { return; }
        const TxController::Input input = controller->captureProgram(TxController::Activity::Mox);
        if (m_radio && !txAudioBypassesDax()) {
            m_radio->noteDaxTxInput(input.request());
        }
        if (!m_enableDecode->isChecked()) {
            (void)setTxProgram(TxProgram::Receive, true, controller, input);
        }
        applyAprsConfigFromUi(false); // pick up anything typed but not committed
        m_aprsBeacon->sendNow(input.request());
    });
    connect(m_aprsMsgSend, &QPushButton::clicked,
            this, &Ax25HfPacketDecodeDialog::sendAprsMessageFromUi);
    connect(m_aprsMsgText, &QLineEdit::returnPressed,
            this, &Ax25HfPacketDecodeDialog::sendAprsMessageFromUi);
    connect(m_aprsEnvelope, &QPushButton::clicked,
            this, &Ax25HfPacketDecodeDialog::openAprsMessagesDialog);
    connect(m_aprsTable, &QTableWidget::customContextMenuRequested,
            this, &Ax25HfPacketDecodeDialog::handleAprsStationMenu);
    connect(m_aprsTable, &QTableWidget::cellDoubleClicked,
            this, [this](int row, int) {
        if (auto* item = m_aprsTable->item(row, kColCall)) {
            m_aprsMsgTo->setText(item->data(Qt::UserRole).toString());
            m_aprsMsgText->setFocus();
        }
    });
}

void Ax25HfPacketDecodeDialog::applyAprsConfigFromUi(bool persist)
{
    const QString call = m_aprsMyCall->text().trimmed().toUpper();
    const auto myAddr = ax25::Address::parse(call);
    const ax25::Address addr = myAddr.value_or(ax25::Address{});
    m_aprsMessenger->setMyAddress(addr);
    m_aprsBeacon->setMyAddress(addr);

    QString symbol = m_aprsSymbol->currentData().toString();
    if (symbol.size() != 2)
        symbol = QStringLiteral("/-");
    m_aprsBeacon->setSymbol(symbol.at(0).toLatin1(), symbol.at(1).toLatin1());

    QVector<ax25::Address> path;
    const QStringList hops =
        m_aprsPath->text().split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString& hop : hops) {
        if (path.size() >= 8)
            break;
        if (const auto a = ax25::Address::parse(hop.trimmed().toUpper()))
            path.append(*a);
    }
    m_aprsBeacon->setPath(path);
    m_aprsMessenger->setPath(path);

    m_aprsBeacon->setStatusText(m_aprsBeaconText->text());
    m_aprsBeacon->setIntervalMinutes(m_aprsBeaconInterval->value());
    m_aprsBeacon->setEnabled(m_aprsBeaconEnable->isChecked());

    bool latOk = false, lonOk = false;
    const double manualLat = m_aprsManualLat->text().toDouble(&latOk);
    const double manualLon = m_aprsManualLon->text().toDouble(&lonOk);
    const bool manualValid = latOk && lonOk
        && manualLat >= -90.0 && manualLat <= 90.0
        && manualLon >= -180.0 && manualLon <= 180.0
        && (manualLat != 0.0 || manualLon != 0.0);
    m_aprsBeacon->setManualPosition(manualLat, manualLon, manualValid);

    if (persist) {
        AprsSettings::setMyCall(call);
        AprsSettings::setSymbol(symbol);
        AprsSettings::setPath(m_aprsPath->text());
        AprsSettings::setBeaconEnabled(m_aprsBeaconEnable->isChecked());
        AprsSettings::setBeaconIntervalMinutes(m_aprsBeaconInterval->value());
        AprsSettings::setBeaconText(m_aprsBeaconText->text());
        AprsSettings::setManualPosition(m_aprsManualLat->text(),
                                        m_aprsManualLon->text());
    }
    refreshAprsPositionLabel();
    refreshAprsStationTable(); // distance column tracks our own position
}

void Ax25HfPacketDecodeDialog::handleGpsUpdate()
{
    if (!m_radio || !m_aprsBeacon)
        return;
    // The GPSDO reports "N 33 33.484" (hemisphere, degrees, decimal
    // minutes), not decimal degrees; parseGpsCoordinate accepts both forms.
    double lat = 0.0, lon = 0.0;
    const bool latOk = aprs::parseGpsCoordinate(m_radio->gpsLat(), lat);
    const bool lonOk = aprs::parseGpsCoordinate(m_radio->gpsLon(), lon);
    // Position validity is normalized by the backend. An IC-705 reports usable
    // coordinates but no separate lock flag, so parsing vendor prose for
    // "Lock" would discard its position while mobile.
    const bool valid = latOk && lonOk && m_radio->gpsPositionValid()
        && (lat != 0.0 || lon != 0.0);
    m_aprsBeacon->setGpsPosition(lat, lon, valid);
    if (m_digi)
        m_digi->setGpsPosition(lat, lon, valid);
    refreshAprsPositionLabel();
}

void Ax25HfPacketDecodeDialog::refreshAprsPositionLabel()
{
    if (!m_aprsPositionValue)
        return;
    double lat = 0.0, lon = 0.0;
    if (m_aprsBeacon->currentPosition(lat, lon)) {
        m_aprsPositionValue->setText(QStringLiteral("%1  %2  %3, %4")
            .arg(m_aprsBeacon->usingGps() ? QStringLiteral("GPS")
                                          : QStringLiteral("Manual"),
                 aprs::gridSquare(lat, lon),
                 QString::number(lat, 'f', 4),
                 QString::number(lon, 'f', 4)));
    } else {
        m_aprsPositionValue->setText(QStringLiteral(
            "none — no GPS lock; enter a manual Lat/Lon to beacon"));
    }
}

void Ax25HfPacketDecodeDialog::refreshAprsStationTable()
{
    if (!m_aprsTable || !m_aprsStations)
        return;

    QString selectedCall;
    if (const auto* current = m_aprsTable->item(m_aprsTable->currentRow(), kColCall))
        selectedCall = current->data(Qt::UserRole).toString();

    double myLat = 0.0, myLon = 0.0;
    const bool haveMyPos =
        m_aprsBeacon && m_aprsBeacon->currentPosition(myLat, myLon);

    const QVector<AprsStationList::Station> stations = m_aprsStations->stations();
    m_aprsTable->setUpdatesEnabled(false);
    // Populating with sorting live makes rows re-sort mid-insert; pause it
    // and re-apply the operator's chosen column/order at the end.
    const int sortColumn = m_aprsTable->horizontalHeader()->sortIndicatorSection();
    const Qt::SortOrder sortOrder = m_aprsTable->horizontalHeader()->sortIndicatorOrder();
    m_aprsTable->setSortingEnabled(false);
    m_aprsTable->setRowCount(stations.size());
    for (int i = 0; i < stations.size(); ++i) {
        const AprsStationList::Station& s = stations.at(i);
        auto set = [&](int col, const QString& text) {
            auto* item = new AprsSortItem(text);
            m_aprsTable->setItem(i, col, item);
            return item;
        };
        const double heardMs = double(s.lastHeard.toMSecsSinceEpoch());
        auto* timeItem = set(kColTime,
            s.lastHeard.toLocalTime().toString(QStringLiteral("MM/dd HH:mm:ss")));
        timeItem->setData(kAprsSortRole, heardMs);
        set(kColCall, s.call)->setData(Qt::UserRole, s.call);

        QTableWidgetItem* symItem = nullptr;
        if (s.isWeather) {
            static const char* kWxNames[] = {
                "Weather", "Weather (rain)", "Weather (windy)" };
            const int cond = qBound(0, s.wxCondition, 2);
            symItem = set(kColSymbol, QString::fromLatin1(kWxNames[cond]));
            symItem->setIcon(aprsicons::weatherIcon(cond));
            symItem->setData(kAprsSymRole, QStringLiteral("W:%1").arg(cond));
        } else if (s.hasPosition) {
            symItem = set(kColSymbol,
                          aprs::symbolDescription(s.symbolTable, s.symbolCode));
            symItem->setIcon(aprsicons::symbolIcon(s.symbolTable, s.symbolCode));
            symItem->setData(kAprsSymRole,
                             QStringLiteral("S:%1%2")
                                 .arg(QLatin1Char(s.symbolTable))
                                 .arg(QLatin1Char(s.symbolCode)));
        } else {
            set(kColSymbol, aprs::packetTypeName(s.lastType));
        }

        auto* ageItem = set(kColAge, aprsAgeText(s.lastHeard));
        ageItem->setData(Qt::UserRole, s.lastHeard.toMSecsSinceEpoch());
        ageItem->setData(kAprsSortRole, -heardMs); // ascending age = newest first
        set(kColPackets, QString::number(s.packets))
            ->setData(kAprsSortRole, double(s.packets));
        set(kColGrid, s.hasPosition ? aprs::gridSquare(s.latitude, s.longitude)
                                    : QString());
        QString dist;
        double distKey = 1e12; // unknown distances sort to the bottom
        if (s.hasPosition && haveMyPos) {
            const double miles =
                aprs::distanceMiles(myLat, myLon, s.latitude, s.longitude);
            dist = QStringLiteral("%1 mi %2°")
                .arg(miles, 0, 'f', 1)
                .arg(qRound(aprs::bearingDeg(myLat, myLon,
                                             s.latitude, s.longitude)));
            distKey = miles;
        }
        set(kColDist, dist)->setData(kAprsSortRole, distKey);
        QString crsSpd;
        double speedKey = -1.0;
        if (s.speedKnots >= 0.0) {
            const double mph = s.speedKnots * 1.15078;
            crsSpd = QStringLiteral("%1 mph").arg(qRound(mph));
            if (s.courseDeg >= 0.0)
                crsSpd += QStringLiteral(" %1°").arg(qRound(s.courseDeg));
            speedKey = mph;
        }
        set(kColCrsSpd, crsSpd)->setData(kAprsSortRole, speedKey);
        QString text = !s.comment.isEmpty() ? s.comment : s.status;
        if (!s.comment.isEmpty() && !s.status.isEmpty())
            text = s.comment + QStringLiteral("  |  ") + s.status;
        set(kColText, text);
    }
    m_aprsTable->setSortingEnabled(true);
    m_aprsTable->sortItems(sortColumn, sortOrder);
    m_aprsTable->resizeColumnsToContents();
    // resizeColumnsToContents() packs columns shoulder-to-shoulder; pad each
    // one so the table breathes. The last column stretches regardless.
    for (int col = 0; col < kColText; ++col)
        m_aprsTable->setColumnWidth(col, m_aprsTable->columnWidth(col) + 18);
    m_aprsTable->horizontalHeader()->setSectionResizeMode(kColText, QHeaderView::Stretch);
    for (int row = 0; row < m_aprsTable->rowCount(); ++row) {
        applyAprsRowFade(m_aprsTable, row);
        if (!selectedCall.isEmpty()) {
            const auto* callItem = m_aprsTable->item(row, kColCall);
            if (callItem && callItem->data(Qt::UserRole).toString() == selectedCall)
                m_aprsTable->selectRow(row);
        }
    }
    m_aprsTable->setUpdatesEnabled(true);
}

void Ax25HfPacketDecodeDialog::refreshAprsStationAges()
{
    if (!m_aprsTable)
        return;
    for (int row = 0; row < m_aprsTable->rowCount(); ++row) {
        if (auto* item = m_aprsTable->item(row, kColAge)) {
            // QTimeZone::utc() rather than the Qt 6.5+ QTimeZone::UTC constant —
            // the Linux CI image builds against an older Qt 6.
            const QDateTime lastHeard = QDateTime::fromMSecsSinceEpoch(
                item->data(Qt::UserRole).toLongLong(), QTimeZone::utc());
            item->setText(aprsAgeText(lastHeard));
        }
        applyAprsRowFade(m_aprsTable, row);
    }
}

void Ax25HfPacketDecodeDialog::handleAprsStationMenu(const QPoint& pos)
{
    QMenu menu(m_aprsTable);

    // Station-specific actions only when the click landed on a row; the
    // roster-wide actions below are available from anywhere in the table.
    QString call;
    if (auto* hit = m_aprsTable->itemAt(pos)) {
        if (const auto* callItem = m_aprsTable->item(hit->row(), kColCall))
            call = callItem->data(Qt::UserRole).toString();
    }
    if (!call.isEmpty()) {
        menu.addAction(QStringLiteral("Send Message to %1...").arg(call),
                       this, [this, call] {
            m_aprsMsgTo->setText(call);
            m_aprsMsgText->setFocus();
        });
        menu.addAction(QStringLiteral("Station Info..."), this, [this, call] {
            showAprsStationInfo(call);
        });
        menu.addAction(QStringLiteral("View on aprs.fi"), this, [call] {
            QDesktopServices::openUrl(
                QUrl(QStringLiteral("https://aprs.fi/info/a/%1").arg(call)));
        });
        menu.addSeparator();
    }
    QAction* clearAll =
        menu.addAction(QStringLiteral("Clear All Stations..."), this, [this] {
        const int count = m_aprsStations->size();
        const auto answer = QMessageBox::question(
            this, QStringLiteral("Clear APRS Stations"),
            QStringLiteral("Remove all %1 heard station%2? "
                           "This also clears the saved roster on disk.")
                .arg(count)
                .arg(count == 1 ? QString() : QStringLiteral("s")));
        if (answer == QMessageBox::Yes)
            m_aprsStations->clear();
    });
    clearAll->setEnabled(m_aprsStations && m_aprsStations->size() > 0);

    menu.exec(m_aprsTable->viewport()->mapToGlobal(pos));
}

void Ax25HfPacketDecodeDialog::showAprsStationInfo(const QString& call)
{
    const auto station = m_aprsStations->find(call);
    if (!station)
        return;
    const AprsStationList::Station& s = *station;

    QStringList lines;
    auto add = [&lines](const QString& key, const QString& value) {
        if (!value.isEmpty())
            lines << QStringLiteral("%1  %2").arg(key.leftJustified(12), value);
    };
    add(QStringLiteral("First heard"),
        s.firstHeard.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss 'UTC'")));
    add(QStringLiteral("Last heard"),
        QStringLiteral("%1  (%2 ago)")
            .arg(s.lastHeard.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss 'UTC'")),
                 aprsAgeText(s.lastHeard)));
    add(QStringLiteral("Packets"), QString::number(s.packets));
    add(QStringLiteral("Via"), s.via);
    if (s.hasPosition) {
        add(QStringLiteral("Position"),
            QStringLiteral("%1, %2  (%3)")
                .arg(QString::number(s.latitude, 'f', 4),
                     QString::number(s.longitude, 'f', 4),
                     aprs::gridSquare(s.latitude, s.longitude)));
        add(QStringLiteral("Symbol"),
            aprs::symbolDescription(s.symbolTable, s.symbolCode));
        double myLat = 0.0, myLon = 0.0;
        if (m_aprsBeacon && m_aprsBeacon->currentPosition(myLat, myLon)) {
            add(QStringLiteral("Distance"),
                QStringLiteral("%1 mi, bearing %2°")
                    .arg(aprs::distanceMiles(myLat, myLon,
                                             s.latitude, s.longitude),
                         0, 'f', 1)
                    .arg(qRound(aprs::bearingDeg(myLat, myLon,
                                                 s.latitude, s.longitude))));
        }
        if (s.speedKnots >= 0.0) {
            add(QStringLiteral("Speed"),
                QStringLiteral("%1 mph").arg(qRound(s.speedKnots * 1.15078)));
        }
        if (s.courseDeg >= 0.0)
            add(QStringLiteral("Course"),
                QStringLiteral("%1°").arg(qRound(s.courseDeg)));
        if (s.hasAltitude)
            add(QStringLiteral("Altitude"),
                QStringLiteral("%1 ft").arg(qRound(s.altitudeFeet)));
    }
    add(QStringLiteral("Status"), s.status);
    add(QStringLiteral("Comment"), s.comment);
    add(QStringLiteral("Last packet"), s.lastInfo);

    QMessageBox box(this);
    box.setWindowTitle(call);
    box.setText(QStringLiteral("<pre>%1</pre>")
                    .arg(lines.join(QLatin1Char('\n')).toHtmlEscaped()));
    box.setTextFormat(Qt::RichText);
    box.exec();
}

void Ax25HfPacketDecodeDialog::openAprsMessagesDialog()
{
    if (!m_aprsMessagesDialog) {
        m_aprsMessagesDialog = new AprsMessagesDialog(m_aprsMessenger, this);
        connect(m_aprsMessagesDialog, &AprsMessagesDialog::replyRequested,
                this, [this](const QString& callsign) {
            m_aprsMsgTo->setText(callsign);
            raise();
            activateWindow();
            m_aprsMsgText->setFocus();
        });
    }
    m_aprsMessagesDialog->show();
    m_aprsMessagesDialog->raise();
    m_aprsMessagesDialog->activateWindow();
}

void Ax25HfPacketDecodeDialog::sendAprsMessageFromUi()
{
    const std::shared_ptr<TxController> controller = m_radio ? m_radio->localTxController() : nullptr;
    if (!controller) { return; }
    const TxController::Input input = controller->captureProgram(TxController::Activity::Mox);
    if (m_radio && !txAudioBypassesDax()) {
        m_radio->noteDaxTxInput(input.request());
    }
    if (!m_enableDecode->isChecked()) {
        (void)setTxProgram(TxProgram::Receive, true, controller, input);
    }
    applyAprsConfigFromUi(false); // pick up a freshly typed MY CALLSIGN
    if (!m_aprsMessenger->myAddress().isValid()) {
        appendSystemLine(QStringLiteral(
            "APRS message not sent: set MY CALLSIGN first."));
        return;
    }
    const QString to = m_aprsMsgTo->text().trimmed().toUpper();
    const QString text = m_aprsMsgText->text().trimmed();
    if (to.isEmpty() || text.isEmpty())
        return;
    if (!m_aprsMessenger->sendMessage(to, text, input.request())) {
        appendSystemLine(QStringLiteral(
            "APRS message not sent: \"%1\" is not a valid callsign.").arg(to));
        return;
    }
    m_aprsMsgText->clear();
}

void Ax25HfPacketDecodeDialog::seedAprsService(const QString& addressee,
                                               const QString& body,
                                               const QString& hint)
{
    // Routing-only entries (ISS/satellite) carry no addressee: leave the To and
    // message fields untouched and just surface the hint, so we don't clobber
    // whatever the operator was composing.
    if (!addressee.isEmpty()) {
        m_aprsMsgTo->setText(addressee);
        m_aprsMsgText->setText(body);
        m_aprsMsgText->setFocus();
        m_aprsMsgText->setCursorPosition(body.length());
    }
    if (!hint.isEmpty())
        appendSystemLine(hint);
}

void Ax25HfPacketDecodeDialog::updateAprsEnvelopeButton()
{
    if (!m_aprsEnvelope || !m_aprsMessenger)
        return;
    const int unread = m_aprsMessenger->unreadCount();
    m_aprsEnvelope->setText(unread > 0
        ? QStringLiteral("✉ %1").arg(unread)
        : QStringLiteral("✉"));
    m_aprsEnvelope->setToolTip(unread > 0
        ? QStringLiteral("View APRS messages (%1 unread)").arg(unread)
        : QStringLiteral("View APRS messages"));
    m_aprsEnvelope->setProperty("hasUnread", unread > 0);
    m_aprsEnvelope->style()->unpolish(m_aprsEnvelope);
    m_aprsEnvelope->style()->polish(m_aprsEnvelope);
}

// ---------------------------------------------------------------------------
// Personal Mailbox System (PMS) tab
// ---------------------------------------------------------------------------

QWidget* Ax25HfPacketDecodeDialog::buildDigiPage()
{
    auto* page = new QWidget(m_tabStack);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    auto* controlsFrame = panel(QStringLiteral("ControlsFrame"), page);
    auto* grid = new QGridLayout(controlsFrame);
    grid->setContentsMargins(12, 10, 12, 10);
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(6);

    grid->addWidget(sectionLabel(QStringLiteral("FILL-IN"), controlsFrame), 0, 0, 1, 4);
    m_digiEnable = new QCheckBox(QStringLiteral("Enable WIDE1-1 fill-in"), controlsFrame);
    markTxKeying(m_digiEnable);
    m_digiEnable->setToolTip(QStringLiteral(
        "Repeat the first unused hop when it is WIDE1-1 (home fill-in). "
        "Does not answer WIDE2-n — that is a wide-area digi's job."));
    m_digiAlsoMyCall = new QCheckBox(QStringLiteral("MYCALL"), controlsFrame);
    m_digiAlsoMyCall->setToolTip(QStringLiteral(
        "Also digipeat packets that list this station's call as the next unused hop."));
    m_digiAlsoRelay = new QCheckBox(QStringLiteral("RELAY"), controlsFrame);
    m_digiAlsoRelay->setToolTip(QStringLiteral(
        "Answer the obsolete RELAY alias used by old TNCs."));
    auto* fillRow = new QHBoxLayout;
    fillRow->setSpacing(12);
    fillRow->addWidget(m_digiEnable);
    fillRow->addWidget(m_digiAlsoMyCall);
    fillRow->addWidget(m_digiAlsoRelay);
    fillRow->addStretch(1);
    grid->addLayout(fillRow, 1, 0, 1, 4);

    grid->addWidget(sectionLabel(QStringLiteral("AIR RATE"), controlsFrame), 0, 4, 1, 2);
    m_digiHf300 = new QRadioButton(QStringLiteral("300 baud"), controlsFrame);
    m_digiVhf1200 = new QRadioButton(QStringLiteral("1200 baud"), controlsFrame);
    m_digiHf300->setToolTip(QStringLiteral(
        "Same modem as the APRS tab: 300 baud HF AFSK. One air interface."));
    m_digiVhf1200->setToolTip(QStringLiteral(
        "Same modem as the APRS tab: 1200 baud VHF AFSK. One air interface."));
    auto* baudGroup = new QButtonGroup(controlsFrame);
    baudGroup->setExclusive(true);
    baudGroup->addButton(m_digiHf300);
    baudGroup->addButton(m_digiVhf1200);
    auto* baudRow = new QHBoxLayout;
    baudRow->setSpacing(10);
    baudRow->addWidget(m_digiHf300);
    baudRow->addWidget(m_digiVhf1200);
    baudRow->addStretch(1);
    grid->addLayout(baudRow, 1, 4, 1, 2);

    grid->addWidget(sectionLabel(QStringLiteral("CALL"), controlsFrame), 2, 0);
    m_digiCall = new QLineEdit(controlsFrame);
    m_digiCall->setAccessibleName(QStringLiteral("Digipeater callsign"));
    m_digiCall->setPlaceholderText(QStringLiteral("KI6BCJ-7"));
    grid->addWidget(m_digiCall, 3, 0);
    grid->addWidget(sectionLabel(QStringLiteral("ALIAS"), controlsFrame), 2, 1);
    m_digiAlias = new QLineEdit(controlsFrame);
    m_digiAlias->setAccessibleName(QStringLiteral("Digipeater alias"));
    m_digiAlias->setPlaceholderText(QStringLiteral("WIDE1-1"));
    grid->addWidget(m_digiAlias, 3, 1);
    grid->addWidget(sectionLabel(QStringLiteral("DUPE (s)"), controlsFrame), 2, 2);
    m_digiDupeSecs = new QSpinBox(controlsFrame);
    m_digiDupeSecs->setAccessibleName(QStringLiteral("Digipeater duplicate window"));
    m_digiDupeSecs->setRange(5, 300);
    m_digiDupeSecs->setValue(30);
    grid->addWidget(m_digiDupeSecs, 3, 2);

    grid->addWidget(sectionLabel(QStringLiteral("BEACON"), controlsFrame), 2, 3, 1, 3);
    auto* beaconRow = new QHBoxLayout;
    beaconRow->setSpacing(8);
    m_digiBeaconEnable = new QCheckBox(QStringLiteral("Enable"), controlsFrame);
    markTxKeying(m_digiBeaconEnable);
    m_digiBeaconEnable->setToolTip(QStringLiteral(
        "Timed fill-in beacon. Armed only while WIDE1-1 fill-in is enabled."));
    m_digiBeaconInterval = new QSpinBox(controlsFrame);
    m_digiBeaconInterval->setAccessibleName(QStringLiteral("Digipeater beacon interval"));
    m_digiBeaconInterval->setRange(1, 1440);
    m_digiBeaconInterval->setSuffix(QStringLiteral(" min"));
    m_digiBeaconInterval->setValue(15);
    m_digiBeaconNow = new QPushButton(QStringLiteral("Now"), controlsFrame);
    markTxKeying(m_digiBeaconNow);
    m_digiBeaconNow->setToolTip(QStringLiteral(
        "Send one beacon now. Gated on fill-in being enabled."));
    beaconRow->addWidget(m_digiBeaconEnable);
    beaconRow->addWidget(m_digiBeaconInterval);
    beaconRow->addWidget(m_digiBeaconNow);
    beaconRow->addStretch(1);
    grid->addLayout(beaconRow, 3, 3, 1, 3);

    grid->addWidget(sectionLabel(QStringLiteral("SYMBOL"), controlsFrame), 4, 0);
    m_digiBeaconSymbol = new QComboBox(controlsFrame);
    m_digiBeaconSymbol->setAccessibleName(QStringLiteral("Digipeater beacon symbol"));
    fillAprsSymbolCombo(m_digiBeaconSymbol, AprsSettings::digiBeaconSymbol());
    grid->addWidget(m_digiBeaconSymbol, 5, 0);
    grid->addWidget(sectionLabel(QStringLiteral("PATH"), controlsFrame), 4, 1, 1, 2);
    m_digiBeaconPath = new QLineEdit(controlsFrame);
    m_digiBeaconPath->setAccessibleName(QStringLiteral("Digipeater beacon path"));
    m_digiBeaconPath->setPlaceholderText(QStringLiteral("WIDE2-1 (empty = direct)"));
    grid->addWidget(m_digiBeaconPath, 5, 1, 1, 2);
    grid->addWidget(sectionLabel(QStringLiteral("TEXT"), controlsFrame), 4, 3, 1, 3);
    m_digiBeaconText = new QLineEdit(controlsFrame);
    m_digiBeaconText->setAccessibleName(QStringLiteral("Digipeater beacon text"));
    m_digiBeaconText->setPlaceholderText(QStringLiteral("AetherDigi online (AX.25)"));
    grid->addWidget(m_digiBeaconText, 5, 3, 1, 3);

    grid->setColumnStretch(0, 1);
    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(2, 0);
    grid->setColumnStretch(3, 1);
    grid->setColumnStretch(4, 1);
    grid->setColumnStretch(5, 1);
    layout->addWidget(controlsFrame);

    auto* graphFrame = panel(QStringLiteral("ControlsFrame"), page);
    auto* graphLayout = new QVBoxLayout(graphFrame);
    graphLayout->setContentsMargins(16, 12, 16, 12);
    graphLayout->setSpacing(8);
    auto* graphHeader = new QHBoxLayout;
    graphHeader->addWidget(sectionLabel(QStringLiteral("TRAFFIC"), graphFrame));
    graphHeader->addStretch(1);
    m_digiWindow = new QComboBox(graphFrame);
    m_digiWindow->setAccessibleName(QStringLiteral("Digipeater graph window"));
    m_digiWindow->addItem(QStringLiteral("5 min"), 5);
    m_digiWindow->addItem(QStringLiteral("15 min"), 15);
    m_digiWindow->addItem(QStringLiteral("1 hour"), 60);
    m_digiWindow->addItem(QStringLiteral("6 hours"), 360);
    m_digiWindow->setCurrentIndex(1);
    graphHeader->addWidget(m_digiWindow);
    graphLayout->addLayout(graphHeader);
    auto* graphRow = new QHBoxLayout;
    graphRow->setSpacing(10);
    m_digiHeardGraph = new AprsRateGraph(graphFrame);
    m_digiHeardGraph->setTitle(QStringLiteral("MESSAGES"));
    m_digiHeardGraph->setAccentToken(QStringLiteral("color.accent"));
    m_digiHeardGraph->setWindowMinutes(15);
    m_digiRepeatGraph = new AprsRateGraph(graphFrame);
    m_digiRepeatGraph->setTitle(QStringLiteral("DIGIPEATS"));
    m_digiRepeatGraph->setAccentToken(QStringLiteral("color.accent.warning"));
    m_digiRepeatGraph->setWindowMinutes(15);
    m_digiDropGraph = new AprsRateGraph(graphFrame);
    m_digiDropGraph->setTitle(QStringLiteral("SKIPPED"));
    m_digiDropGraph->setAccentToken(QStringLiteral("color.text.secondary"));
    m_digiDropGraph->setWindowMinutes(15);
    graphRow->addWidget(m_digiHeardGraph, 1);
    graphRow->addWidget(m_digiRepeatGraph, 1);
    graphRow->addWidget(m_digiDropGraph, 1);
    graphLayout->addLayout(graphRow);
    m_digiStatusValue = new QLabel(graphFrame);
    m_digiStatusValue->setObjectName(QStringLiteral("StatusValue"));
    m_digiStatusValue->setWordWrap(true);
    graphLayout->addWidget(m_digiStatusValue);
    layout->addWidget(graphFrame);

    auto* logFrame = panel(QStringLiteral("LogFrame"), page);
    auto* logLayout = new QVBoxLayout(logFrame);
    logLayout->setContentsMargins(12, 10, 12, 10);
    logLayout->setSpacing(6);
    logLayout->addWidget(sectionLabel(QStringLiteral("RAW MESSAGES"), logFrame));
    m_digiLog = new QPlainTextEdit(logFrame);
    m_digiLog->setReadOnly(true);
    m_digiLog->setMaximumBlockCount(500);
    m_digiLog->setPlaceholderText(
        QStringLiteral("Heard APRS UI frames and fill-in repeats appear here."));
    QFont mono = m_digiLog->font();
    mono.setFamily(QStringLiteral("JetBrains Mono"));
    if (mono.family() != QLatin1String("JetBrains Mono"))
        mono.setFamily(QStringLiteral("Menlo"));
    mono.setPixelSize(12);
    m_digiLog->setFont(mono);
    logLayout->addWidget(m_digiLog, 1);
    layout->addWidget(logFrame, 1);

    m_digiCall->setText(AprsSettings::digiCall().isEmpty()
                            ? AprsSettings::myCall()
                            : AprsSettings::digiCall());
    m_digiAlias->setText(AprsSettings::digiAlias());
    m_digiAlsoMyCall->setChecked(AprsSettings::digiAlsoMyCall());
    m_digiAlsoRelay->setChecked(AprsSettings::digiAlsoRelay());
    m_digiDupeSecs->setValue(AprsSettings::digiDupeWindowSecs());
    m_digiBeaconInterval->setValue(AprsSettings::digiBeaconIntervalMinutes());
    m_digiBeaconText->setText(AprsSettings::digiBeaconText());
    m_digiBeaconPath->setText(AprsSettings::digiBeaconPath());
    {
        const QSignalBlocker b0(m_digiEnable);
        const QSignalBlocker b1(m_digiBeaconEnable);
        m_digiEnable->setChecked(false); // TX authorization is session-local.
        m_digiBeaconEnable->setChecked(AprsSettings::digiBeaconEnabled());
    }

    auto persist = [this] { applyDigiConfigFromUi(true); };
    connect(m_digiEnable, &QCheckBox::toggled, this,
            [this](bool enabled) { setDigiEnabled(enabled); });
    connect(m_digiCall, &QLineEdit::editingFinished, this, persist);
    connect(m_digiAlias, &QLineEdit::editingFinished, this, persist);
    connect(m_digiAlsoMyCall, &QCheckBox::toggled, this, persist);
    connect(m_digiAlsoRelay, &QCheckBox::toggled, this, persist);
    connect(m_digiDupeSecs, qOverload<int>(&QSpinBox::valueChanged), this, persist);
    connect(m_digiBeaconEnable, &QCheckBox::toggled, this, persist);
    connect(m_digiBeaconInterval, qOverload<int>(&QSpinBox::valueChanged), this, persist);
    connect(m_digiBeaconText, &QLineEdit::editingFinished, this, persist);
    connect(m_digiBeaconPath, &QLineEdit::editingFinished, this, persist);
    connect(m_digiBeaconSymbol, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this](int) { applyDigiConfigFromUi(true); });
    connect(m_digiBeaconNow, &QPushButton::clicked, this, [this] {
        applyDigiConfigFromUi(false);
        if (!m_digi->isEnabled()) {
            appendSystemLine(QStringLiteral(
                "Digi beacon skipped: enable WIDE1-1 fill-in first."));
            return;
        }
        if (m_digi)
            m_digi->sendBeaconNow();
    });
    connect(m_digiHf300, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked)
            setModemProfile(Ax25ModemProfile::Hf300, true);
    });
    connect(m_digiVhf1200, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked)
            setModemProfile(Ax25ModemProfile::Vhf1200, true);
    });
    syncBaudRadios(m_shimConfig.profile);
    connect(m_digiWindow, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        const int minutes = m_digiWindow->currentData().toInt();
        if (m_digiHeardGraph)
            m_digiHeardGraph->setWindowMinutes(minutes);
        if (m_digiRepeatGraph)
            m_digiRepeatGraph->setWindowMinutes(minutes);
        if (m_digiDropGraph)
            m_digiDropGraph->setWindowMinutes(minutes);
    });

    refreshDigiStatus();
    return page;
}

void Ax25HfPacketDecodeDialog::applyDigiConfigFromUi(bool persist)
{
    if (!m_digi)
        return;

    QString call = m_digiCall ? m_digiCall->text().trimmed().toUpper() : QString();
    if (call.isEmpty() && m_aprsMyCall)
        call = m_aprsMyCall->text().trimmed().toUpper();
    const ax25::Address addr =
        ax25::Address::parse(call).value_or(ax25::Address{});
    m_digi->setMyAddress(addr);


    const QString aliasText = m_digiAlias
        ? m_digiAlias->text().trimmed().toUpper()
        : QStringLiteral("WIDE1-1");
    m_digi->setAlias(ax25::Address::parse(aliasText).value_or(
        *ax25::Address::parse(QStringLiteral("WIDE1-1"))));
    m_digi->setAlsoMyCall(m_digiAlsoMyCall && m_digiAlsoMyCall->isChecked());
    m_digi->setAlsoRelay(m_digiAlsoRelay && m_digiAlsoRelay->isChecked());
    if (m_digiDupeSecs)
        m_digi->setDupeWindowSecs(m_digiDupeSecs->value());
    m_digi->setEnabled(m_digiEnable && m_digiEnable->isChecked());
    if (m_digiEnable && m_digiEnable->isChecked() != m_digi->isEnabled()) {
        const QSignalBlocker blocker(m_digiEnable);
        m_digiEnable->setChecked(m_digi->isEnabled());
        appendSystemLine(QStringLiteral("Fill-in requires a valid callsign and the 1200-baud profile."));
    }

    QString symbol = m_digiBeaconSymbol
        ? m_digiBeaconSymbol->currentData().toString()
        : QStringLiteral("\\#");
    if (symbol.size() != 2)
        symbol = QStringLiteral("\\#");
    m_digi->setBeaconSymbol(symbol.at(0).toLatin1(), symbol.at(1).toLatin1());

    QVector<ax25::Address> path;
    if (m_digiBeaconPath) {
        const QStringList hops =
            m_digiBeaconPath->text().split(QLatin1Char(','), Qt::SkipEmptyParts);
        for (const QString& hop : hops) {
            if (path.size() >= 8)
                break;
            if (const auto a = ax25::Address::parse(hop.trimmed().toUpper()))
                path.append(*a);
        }
    }
    m_digi->setBeaconPath(path);
    m_digi->setBeaconStatusText(m_digiBeaconText ? m_digiBeaconText->text()
                                                 : QString());
    if (m_digiBeaconInterval)
        m_digi->setBeaconIntervalMinutes(m_digiBeaconInterval->value());
    const bool fillInOn = m_digiEnable && m_digiEnable->isChecked();
    const bool beaconWanted = m_digiBeaconEnable && m_digiBeaconEnable->isChecked();
    m_digi->setBeaconEnabled(fillInOn && beaconWanted);
    if (m_digiBeaconNow)
        m_digiBeaconNow->setEnabled(fillInOn);
    if (m_digiBeaconEnable)
        m_digiBeaconEnable->setEnabled(true);

    double lat = 0.0, lon = 0.0;
    if (m_aprsBeacon && m_aprsBeacon->currentPosition(lat, lon)) {
        m_digi->setManualPosition(lat, lon, !m_aprsBeacon->usingGps());
        if (m_aprsBeacon->usingGps())
            m_digi->setGpsPosition(lat, lon, true);
    }

    if (persist) {
        AprsSettings::setDigiCall(call);
        AprsSettings::setDigiAlias(aliasText);
        AprsSettings::setDigiAlsoMyCall(m_digiAlsoMyCall && m_digiAlsoMyCall->isChecked());
        AprsSettings::setDigiAlsoRelay(m_digiAlsoRelay && m_digiAlsoRelay->isChecked());
        if (m_digiDupeSecs)
            AprsSettings::setDigiDupeWindowSecs(m_digiDupeSecs->value());
        AprsSettings::setDigiBeaconEnabled(m_digiBeaconEnable
                                           && m_digiBeaconEnable->isChecked());
        if (m_digiBeaconInterval)
            AprsSettings::setDigiBeaconIntervalMinutes(m_digiBeaconInterval->value());
        if (m_digiBeaconText)
            AprsSettings::setDigiBeaconText(m_digiBeaconText->text());
        if (m_digiBeaconPath)
            AprsSettings::setDigiBeaconPath(m_digiBeaconPath->text());
        AprsSettings::setDigiBeaconSymbol(symbol);
    }
    refreshDigiStatus();
}

void Ax25HfPacketDecodeDialog::appendDigiLog(const QString& kind, const QString& line)
{
    if (!m_digiLog)
        return;
    const QString stamp =
        QDateTime::currentDateTimeUtc().toString(QStringLiteral("HH:mm:ss"));
    const QString row = QStringLiteral("%1  %2  %3")
                            .arg(stamp, kind.leftJustified(6, QLatin1Char(' ')), line);
    const bool atBottom = m_digiLog->verticalScrollBar()
        && m_digiLog->verticalScrollBar()->value()
            >= m_digiLog->verticalScrollBar()->maximum() - 4;
    m_digiLog->appendPlainText(row);
    if (atBottom) {
        auto* bar = m_digiLog->verticalScrollBar();
        bar->setValue(bar->maximum());
    }
}

QJsonObject Ax25HfPacketDecodeDialog::digiAutomationStatus() const
{
    QJsonObject o{
        {QStringLiteral("enabled"), m_digi && m_digi->isEnabled()},
        {QStringLiteral("call"), m_digi && m_digi->myAddress().isValid()
                                     ? m_digi->myAddress().toString()
                                     : QString()},
        {QStringLiteral("alias"), m_digi ? m_digi->alias().toString()
                                         : QStringLiteral("WIDE1-1")},
        {QStringLiteral("alsoMyCall"), m_digi && m_digi->alsoMyCall()},
        {QStringLiteral("alsoRelay"), m_digi && m_digi->alsoRelay()},
        {QStringLiteral("dupeWindowSecs"), m_digi ? m_digi->dupeWindowSecs() : 30},
        {QStringLiteral("beaconEnabled"), m_digi && m_digi->beaconEnabled()},
        {QStringLiteral("beaconIntervalMin"),
         m_digi ? m_digi->beaconIntervalMinutes() : 15},
        {QStringLiteral("baud"), m_shimConfig.baud},
        {QStringLiteral("profileId"), profileSettingsValue(m_shimConfig.profile)},
    };
    if (m_digi) {
        const auto s = m_digi->stats();
        o.insert(QStringLiteral("heard"), double(s.heard));
        o.insert(QStringLiteral("repeated"), double(s.repeated));
        o.insert(QStringLiteral("droppedDupe"), double(s.droppedDupe));
        o.insert(QStringLiteral("droppedNoMatch"), double(s.droppedNoMatch));
        o.insert(QStringLiteral("droppedOwn"), double(s.droppedOwn));
        o.insert(QStringLiteral("uniqueSources"), double(m_digiUniqueSources.size()));
    }
    if (m_digiBeaconText)
        o.insert(QStringLiteral("beaconText"), m_digiBeaconText->text());
    if (m_digiBeaconPath)
        o.insert(QStringLiteral("beaconPath"), m_digiBeaconPath->text());
    return o;
}

void Ax25HfPacketDecodeDialog::refreshDigiStatus()
{
    if (!m_digiStatusValue || !m_digi)
        return;
    const auto s = m_digi->stats();
    const int unique = m_digiUniqueSources.size();
    const int pct = s.heard > 0
        ? int((s.repeated * 100 + s.heard / 2) / s.heard)
        : 0;
    QString last = QStringLiteral("never");
    if (m_digiLastRepeatUtc.isValid())
        last = aprsAgeText(m_digiLastRepeatUtc) + QStringLiteral(" ago");
    QString state = m_digi->isEnabled()
        ? QStringLiteral("TX armed (1200 baud)") : QStringLiteral("off");
    if (m_txFromDigi && m_txActive) {
        state = QStringLiteral("TX active");
    } else if (m_txFromDigi && m_txPendingStream) {
        state = QStringLiteral("TX pending");
    }
    m_digiStatusValue->setText(
        QStringLiteral("Fill-in %1  ·  heard %2  repeated %3 (%4%)  skipped %5  "
                       "unique %6  last fill-in %7  ·  %8  alias %9")
            .arg(state,
                 QString::number(s.heard),
                 QString::number(s.repeated),
                 QString::number(pct),
                 QString::number(s.droppedDupe + s.droppedNoMatch),
                 QString::number(unique),
                 last,
                 m_digi->myAddress().isValid() ? m_digi->myAddress().toString()
                                               : QStringLiteral("(no call)"),
                 m_digi->alias().toString()));
}

QWidget* Ax25HfPacketDecodeDialog::buildMailboxPage()
{
    auto* page = new QWidget(m_tabStack);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);

    auto* controlsFrame = panel(QStringLiteral("ControlsFrame"), page);
    auto* controls = new QHBoxLayout(controlsFrame);
    controls->setContentsMargins(16, 14, 16, 14);
    controls->setSpacing(20);

    auto* mboxCell = panel(QStringLiteral("ControlCell"), controlsFrame);
    auto* mboxLayout = new QVBoxLayout(mboxCell);
    mboxLayout->setContentsMargins(0, 0, 20, 0);
    mboxLayout->setSpacing(12);
    mboxLayout->addWidget(sectionLabel(QStringLiteral("MAILBOX (PMS)"), mboxCell));
    m_pmsEnable = new QCheckBox(QStringLiteral("Enable Mailbox (PMS)"), mboxCell);
    mboxLayout->addWidget(m_pmsEnable);
    m_pmsBeaconEnable = new QCheckBox(QStringLiteral("Send hourly beacon"), mboxCell);
    mboxLayout->addWidget(m_pmsBeaconEnable);
    controls->addWidget(mboxCell, 1);

    auto* callCell = panel(QStringLiteral("ControlCell"), controlsFrame);
    auto* callLayout = new QVBoxLayout(callCell);
    callLayout->setContentsMargins(0, 0, 20, 0);
    callLayout->setSpacing(12);
    callLayout->addWidget(sectionLabel(QStringLiteral("LISTEN CALLSIGN"), callCell));
    m_pmsListenCall = new QLineEdit(callCell);
    m_pmsListenCall->setPlaceholderText(QStringLiteral("e.g. KI6BCJ-10"));
    m_pmsListenCall->setToolTip(QStringLiteral(
        "Full callsign-SSID the mailbox answers on. AX.25 limits a callsign to "
        "6 characters plus an optional -SSID (0-15)."));
    m_pmsListenCall->setMaximumWidth(220);
    callLayout->addWidget(m_pmsListenCall);
    callLayout->addWidget(sectionLabel(QStringLiteral("VANITY ALIAS (OPTIONAL)"), callCell));
    m_pmsAliasCall = new QLineEdit(callCell);
    m_pmsAliasCall->setPlaceholderText(QStringLiteral("e.g. AETBBS (max 6 chars)"));
    m_pmsAliasCall->setToolTip(QStringLiteral(
        "Optional second callsign the mailbox also answers on. AX.25 limits a "
        "callsign to 6 characters plus an optional -SSID."));
    m_pmsAliasCall->setMaximumWidth(220);
    callLayout->addWidget(m_pmsAliasCall);
    controls->addWidget(callCell, 1);
    controls->addStretch(1);
    layout->addWidget(controlsFrame);

    auto* welcomeFrame = panel(QStringLiteral("ControlsFrame"), page);
    auto* welcomeLayout = new QVBoxLayout(welcomeFrame);
    welcomeLayout->setContentsMargins(16, 12, 16, 12);
    welcomeLayout->setSpacing(8);
    welcomeLayout->addWidget(sectionLabel(QStringLiteral("WELCOME / PTEXT"), welcomeFrame));
    m_pmsWelcome = new QLineEdit(welcomeFrame);
    m_pmsWelcome->setPlaceholderText(
        QStringLiteral("Shown to callers after they connect (optional)."));
    welcomeLayout->addWidget(m_pmsWelcome);
    welcomeLayout->addWidget(sectionLabel(QStringLiteral("BEACON TEXT"), welcomeFrame));
    m_pmsBeaconText = new QLineEdit(welcomeFrame);
    m_pmsBeaconText->setPlaceholderText(
        QStringLiteral("Hourly AX.25 beacon announcing the mailbox is online."));
    welcomeLayout->addWidget(m_pmsBeaconText);
    layout->addWidget(welcomeFrame);

    auto* statusFrame = statusPanel(QStringLiteral("MAILBOX STATUS"),
                                    &m_pmsStatusDot, &m_pmsStatusValue, page);
    layout->addWidget(statusFrame);

    // Statistics on the left, Last Callers on the right — each its own panel so
    // the row fills the width evenly.
    auto* infoRow = new QHBoxLayout;
    infoRow->setSpacing(8);

    auto* statsFrame = panel(QStringLiteral("StatusFrame"), page);
    auto* statsLayout = new QVBoxLayout(statsFrame);
    statsLayout->setContentsMargins(16, 12, 16, 12);
    statsLayout->setSpacing(8);
    statsLayout->addWidget(sectionLabel(QStringLiteral("STATISTICS"), statsFrame));
    m_pmsStatsValue = new QLabel(statsFrame);
    m_pmsStatsValue->setObjectName(QStringLiteral("StatusValue"));
    m_pmsStatsValue->setWordWrap(true);
    m_pmsStatsValue->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    statsLayout->addWidget(m_pmsStatsValue, 1);
    infoRow->addWidget(statsFrame, 1);

    auto* callersFrame = panel(QStringLiteral("StatusFrame"), page);
    auto* callersLayout = new QVBoxLayout(callersFrame);
    callersLayout->setContentsMargins(16, 12, 16, 12);
    callersLayout->setSpacing(8);
    callersLayout->addWidget(sectionLabel(QStringLiteral("LAST CALLERS"), callersFrame));
    m_pmsCallersValue = new QLabel(callersFrame);
    m_pmsCallersValue->setObjectName(QStringLiteral("StatusValue"));
    m_pmsCallersValue->setWordWrap(true);
    m_pmsCallersValue->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    callersLayout->addWidget(m_pmsCallersValue, 1);
    infoRow->addWidget(callersFrame, 1);

    layout->addLayout(infoRow);
    layout->addStretch(1);

    // Seed control values from settings (before signals are wired in the ctor).
    // No defaults for the callsign fields — the operator must set them.
    m_pmsListenCall->setText(AppSettings::instance()
        .value(kPmsListenCallSetting, QString()).toString());
    m_pmsAliasCall->setText(AppSettings::instance()
        .value(kPmsAliasCallSetting, QString()).toString());
    m_pmsWelcome->setText(AppSettings::instance()
        .value(kPmsWelcomeSetting, QString()).toString());
    m_pmsBeaconText->setText(AppSettings::instance()
        .value(kPmsBeaconTextSetting,
               QStringLiteral("AetherMailbox online - connect for messages")).toString());
    m_pmsBeaconEnable->setChecked(AppSettings::instance()
        .value(kPmsBeaconEnabledSetting, QStringLiteral("False")).toString()
            == QStringLiteral("True"));

    return page;
}

void Ax25HfPacketDecodeDialog::applyPmsConfigFromUi(bool persist)
{
    if (!m_pms)
        return;
    if (m_pmsListenCall)
        m_pms->setListenCallsign(m_pmsListenCall->text());
    if (m_pmsAliasCall)
        m_pms->setAliasCallsign(m_pmsAliasCall->text());
    if (m_pmsWelcome)
        m_pms->setWelcomeText(m_pmsWelcome->text());
    if (m_pmsBeaconText)
        m_pms->setBeaconText(m_pmsBeaconText->text());
    if (m_pmsBeaconEnable)
        m_pms->setBeaconEnabled(m_pmsBeaconEnable->isChecked());

    if (persist) {
        auto& s = AppSettings::instance();
        if (m_pmsListenCall)
            s.setValue(kPmsListenCallSetting, m_pmsListenCall->text().trimmed().toUpper());
        if (m_pmsAliasCall)
            s.setValue(kPmsAliasCallSetting, m_pmsAliasCall->text().trimmed().toUpper());
        if (m_pmsWelcome)
            s.setValue(kPmsWelcomeSetting, m_pmsWelcome->text());
        if (m_pmsBeaconText)
            s.setValue(kPmsBeaconTextSetting, m_pmsBeaconText->text());
        if (m_pmsBeaconEnable)
            s.setValue(kPmsBeaconEnabledSetting,
                       m_pmsBeaconEnable->isChecked() ? QStringLiteral("True")
                                                      : QStringLiteral("False"));
        s.save();
    }
    if (m_terminal) {
        recheckTerminalConokAgainstPms(
            QStringLiteral("Mailbox (PMS) now listens on %1").arg(m_terminal->myCall()));
    }
}

void Ax25HfPacketDecodeDialog::setPmsEnabled(bool enabled, bool persist,
    const std::shared_ptr<TxController>& controller, const TxController::Input& input)
{
    if (!setTxProgram(TxProgram::Pms, enabled, controller, input)) {
        const QSignalBlocker blocker(m_pmsEnable);
        m_pmsEnable->setChecked(m_pms->isEnabled());
        return;
    }
    if (persist) {
        AppSettings::instance().setValue(kPmsEnabledSetting,
            enabled ? QStringLiteral("True") : QStringLiteral("False"));
        AppSettings::instance().save();
    }

    if (enabled) {
        // The mailbox needs the modem RX tap running to receive callers.
        if (m_enableDecode && !m_enableDecode->isChecked()) {
            appendSystemLine(QStringLiteral("Enabling the modem for the mailbox (PMS)."));
            enableDecodeForProgram(TxProgram::Pms);
        }
        applyPmsConfigFromUi(false);
        if (!m_pms->hasValidAddress()) {
            appendSystemLine(QStringLiteral(
                "Mailbox: enter a valid listen callsign (e.g. KI6BCJ-10) before enabling the PMS."));
            if (m_pmsEnable) {
                QSignalBlocker blocker(m_pmsEnable);
                m_pmsEnable->setChecked(false);
            }
            refreshPmsStatus();
            return;
        }
        m_pms->setEnabled(true);
        if (m_terminal) {
            recheckTerminalConokAgainstPms(
                QStringLiteral("Mailbox (PMS) enabled on %1").arg(m_terminal->myCall()));
        }
        appendSystemLine(QStringLiteral("Mailbox (PMS) listening as %1.")
            .arg(m_pms->localAddress().toString()));
    } else {
        m_pms->setEnabled(false);
        appendSystemLine(QStringLiteral("Mailbox (PMS) disabled."));
    }
    refreshPmsStatus();
}

void Ax25HfPacketDecodeDialog::refreshPmsStatus()
{
    if (!m_pmsStatusValue || !m_pms)
        return;

    const bool enabled = m_pms->isEnabled();
    QString status;
    if (!enabled) {
        status = QStringLiteral("Disabled");
    } else if (m_pms->isCallerConnected()) {
        status = QStringLiteral("Connected: %1").arg(m_pms->connectedCaller());
    } else {
        status = QStringLiteral("Listening as %1").arg(m_pms->localAddress().toString());
    }
    m_pmsStatusValue->setText(status);
    if (m_pmsStatusDot) {
        m_pmsStatusDot->setFixedSize(12, 12);
        ThemeManager::instance().applyStyleSheet(m_pmsStatusDot, enabled
            ? QStringLiteral("background: {{color.accent.success}}; border-radius: 6px;")
            : QStringLiteral("background: {{color.canon.muted}}; border-radius: 6px;"));
    }

    if (m_pmsCallersValue) {
        const QStringList callers = m_pms->lastCallers(5);
        m_pmsCallersValue->setText(callers.isEmpty()
            ? QStringLiteral("(no callers yet)")
            : callers.join(QStringLiteral("\n")));
    }

    if (m_pmsStatsValue) {
        const qint64 freeBytes = m_pms->freeDiskBytes();
        auto humanBytes = [](qint64 bytes) -> QString {
            const char* units[] = {"B", "KB", "MB", "GB", "TB"};
            double value = static_cast<double>(bytes);
            int unit = 0;
            while (value >= 1024.0 && unit < 4) {
                value /= 1024.0;
                ++unit;
            }
            return QStringLiteral("%1 %2").arg(value, 0, 'f', 1).arg(QLatin1String(units[unit]));
        };
        m_pmsStatsValue->setText(QStringLiteral(
            "%1 message(s)  |  %2 caller(s) logged  |  %3 station(s) heard  |  %4 free")
            .arg(m_pms->messageCount())
            .arg(m_pms->callerCount())
            .arg(m_pms->heardSummary(100000).size())
            .arg(humanBytes(freeBytes)));
    }
}

} // namespace AetherSDR
