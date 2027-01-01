#include "AutomationServer.h"
#include "core/DroopCalibration.h"
#include "core/backends/AutoRfGainControl.h"
#include "AetherBuildIdentity.h"   // generated at build time; see cmake/AetherBuildIdentity.cmake
#include "core/CtcssTones.h"
#include "core/SettingsSanitizer.h"
#include "core/RadioCertification.h"
#include "LogManager.h"
#include "SettingsPaths.h"
#include "AppSettings.h"          // StationName (restore the user's real station name)
#include "DigitalVoiceWaveformProcess.h"
#include "DigitalVoiceWaveformSettings.h"
#include "TxKeyingMarker.h"       // kTxKeyingProperty — authoritative TX-guard marker
#include "AudioEngine.h"
#include "ClientQuindarTone.h"
#include "DaxTxChain.h"
#include "NvidiaBnrSettings.h"
#include "NnrSettings.h"   // BNR intensity (in-process AFX, #3902)
#include "ClientTxTestTone.h"     // testtone() verb — client-side TX test tone
#include "QsoRecorder.h"          // record() verb — Client-Side QSO recorder
#include "CallsignLookupService.h" // qrz() verb — QRZ lookup cache/service
#include "CallsignUtils.h"
#include "models/Nr2SettingsModel.h"
#include "models/RadioModel.h"
#include "models/MemoryAutomation.h"
#include "core/backends/DspParameter.h"
#include "core/backends/IRadioBackend.h"   // backend()->invokeExtension (sim faults)
#include "core/backends/HealthSnapshotMerge.h"   // mergeHealthSnapshots — family-neutral
#include <QHostAddress>                          // telemetry target <ip>
#include <QNetworkInterface>                      // directed-broadcast refusal
#include "core/backends/OfflineHealthSource.h"    // OfflineHealthRegistry (family-neutral)
#include <algorithm>
#include "core/backends/hl2/Hl2FreqCal.h"  // freqcal() verb — manual frequency calibration
#include "core/MeterSurfaces.h"
#include "models/AetherClockModel.h"  // AetherClockModel (get clock)
#include "IConnectionAutomation.h" // gui-free connect/disconnect/dialog hook
#include "MemoryTelemetry.h"

#include <QAccessible>
#include <QAction>
#include <QLocalServer>
#include <QScopeGuard>
#include <QLocalSocket>
#include <QApplication>
#include <QScreen>
#include <QWidget>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QTabBar>
#include <QEnterEvent>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QSysInfo>
#include <QPointer>
#include <QJsonObject>
#include <QJsonArray>
#include <QMap>
#include <QJsonDocument>
#include <QJsonValue>
#include <QImage>
#include <QPixmap>
#include <QBuffer>
#include <QPoint>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QStandardPaths>
#include <QCoreApplication>
#include <QRegularExpression>
#include <QSet>
#include <QThread>
#include <QTimer>
#include <QDateTime>
#include <QTime>
#include <QVariantMap>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <utility>

// Best-effort value extraction for common control types.
#include <QAbstractButton>
#include <QAbstractSlider>
#include <QAbstractItemView>
#include <QPersistentModelIndex>
#include <QItemSelectionModel>
#include <QComboBox>
#include <QLineEdit>
#include "AutomationSensitiveLineEdit.h"
#include <QLabel>
#include <QSpinBox>
#include <QProgressBar>
#include <QPushButton>   // doShowMenu: QPushButton::menu()
#include <QToolButton>   // doShowMenu: QToolButton::menu()
#include <QWidgetAction>  // describeAction: header rows (disabled QWidgetAction + QLabel)
#include <QContextMenuEvent>  // doContextMenu: synthesize a right-click menu trigger
#include <QHelpEvent>    // doTooltip: synthesize the same tooltip event as a real hover
#ifdef HAVE_WEBSOCKETS
#include <QWebSocket>         // doTci: in-process TCI client simulator (#3305)
#endif

#include <QScrollArea>   // doScrollTo: ensureWidgetVisible on the ancestor
#include <QScrollBar>    // doScrollTo: echo the resulting scrollbar positions

#ifdef AETHER_GPU_SPECTRUM
#include <QRhiWidget>
#endif

namespace AetherSDR {

namespace {

struct ResolvedAction {
    QPointer<QAction> action;
    QPointer<QMenu> menu;
};

// mark→tail correlation (#3756): doMark needs the seq/mono the log tap assigns
// to the MARK message itself, not whatever m_logSeq/back() read afterward — a
// concurrent logging thread can push between the qCInfo() and the re-lock. The
// tap runs synchronously on doMark's thread, so a thread_local sink lets only
// that thread's own tap call publish the marker's identity. Loggers on other
// threads see a null sink and leave it untouched.
struct MarkCapture {
    quint64 seq{0};
    qint64  monoUs{0};
    bool    set{false};
};
thread_local MarkCapture* g_markSink = nullptr;

QString actionDisplayText(const QAction* action)
{
    QString text = action->text();
    const int shortcutStart = text.indexOf(QLatin1Char('\t'));
    if (shortcutStart >= 0) {
        text.truncate(shortcutStart);
    }

    QString stripped;
    stripped.reserve(text.size());
    for (int i = 0; i < text.size(); ++i) {
        if (text.at(i) == QLatin1Char('&')) {
            if (i + 1 < text.size() && text.at(i + 1) == QLatin1Char('&')) {
                stripped.append(QLatin1Char('&'));
                ++i;
            }
            continue;
        }
        stripped.append(text.at(i));
    }
    return stripped.trimmed();
}

QString actionDataText(const QAction* action)
{
    const QVariant data = action->data();
    if (!data.isValid() || data.isNull()) {
        return QString();
    }
    return data.toString();
}

QString actionValue(const QAction* action)
{
    if (action->isCheckable()) {
        return action->isChecked() ? QStringLiteral("checked")
                                   : QStringLiteral("unchecked");
    }
    return actionDisplayText(action);
}

QJsonObject describeAction(const QAction* action, const QMenu* owner)
{
    QJsonObject o;
    o[QStringLiteral("class")] = QStringLiteral("QAction");
    o[QStringLiteral("role")] = QStringLiteral("action");
    o[QStringLiteral("enabled")] = action->isEnabled();
    o[QStringLiteral("visible")] = action->isVisible();

    if (!action->objectName().isEmpty()) {
        o[QStringLiteral("objectName")] = action->objectName();
    }

    // Section/header rows: a disabled QWidgetAction whose default widget is a
    // QLabel is the app's idiom for a menu section title (QMenu::addSection text
    // doesn't render under the app styling, so the S-meter context menu uses a
    // QLabel instead). actionDisplayText() is empty for a QWidgetAction, so such
    // rows would otherwise serialize blank. Read the label text and tag the row
    // as a header so a driver can assert section titles instead of empty rows
    // (#3858).
    QString headerText;
    if (auto* wa = qobject_cast<const QWidgetAction*>(action)) {
        if (auto* lbl = qobject_cast<const QLabel*>(wa->defaultWidget()))
            headerText = lbl->text();
    }

    const QString text = headerText.isEmpty() ? actionDisplayText(action) : headerText;
    if (!text.isEmpty()) {
        o[QStringLiteral("text")] = text;
        o[QStringLiteral("accessibleName")] = text;
    }
    if (!headerText.isEmpty()) {
        o[QStringLiteral("role")] = QStringLiteral("header");
        o[QStringLiteral("type")] = QStringLiteral("header");
    }

    const QString val = actionValue(action);
    if (!val.isNull()) {
        o[QStringLiteral("value")] = val;
    }

    if (action->isSeparator()) {
        o[QStringLiteral("separator")] = true;
    }
    if (action->isCheckable()) {
        o[QStringLiteral("checkable")] = true;
        o[QStringLiteral("checked")] = action->isChecked();
    }
    if (action->menu()) {
        o[QStringLiteral("hasMenu")] = true;
    }
    if (!action->toolTip().isEmpty()) {
        o[QStringLiteral("toolTip")] = action->toolTip();
    }
    if (!action->statusTip().isEmpty()) {
        o[QStringLiteral("statusTip")] = action->statusTip();
    }

    const QString data = actionDataText(action);
    if (!data.isEmpty()) {
        o[QStringLiteral("data")] = data;
    }

    if (owner && owner->isVisible()) {
        const QRect r = owner->actionGeometry(const_cast<QAction*>(action));
        if (r.isValid() && !r.isEmpty()) {
            const QPoint gp = owner->mapToGlobal(r.topLeft());
            QJsonObject geo;
            geo[QStringLiteral("x")] = gp.x();
            geo[QStringLiteral("y")] = gp.y();
            geo[QStringLiteral("w")] = r.width();
            geo[QStringLiteral("h")] = r.height();
            o[QStringLiteral("geometry")] = geo;
        }
    }

    return o;
}

// Human-meaningful "value" for a control, so an assertion can read state
// without a screenshot. Returns a null QString for widgets that have no
// natural scalar/text value (containers, custom-painted surfaces).
// Text views (QTextEdit / QPlainTextEdit) serialize a bounded prefix wherever
// `value` is reported — dump_tree and invoke's newValue echo alike (#5078).
constexpr int kTextViewValueCap = 2048;

// `truncated` (optional) reports whether the text-view cap cut the value —
// set in the same pass that builds the string, so the document is
// materialized once, not re-read for the flag (a 5k-line log would
// otherwise be built twice per dump_tree node).

// Clears the aetherComboPopup name when the named container hides, then
// removes itself. Keeps "aetherComboPopup" true only of an open drop-down so a
// grab after the popup closed cannot resolve stale geometry under a name the
// driver was told to trust (#5080). QObject-only: no QtWidgets include.
class ComboPopupNameReset : public QObject {
public:
    explicit ComboPopupNameReset(QObject* container) : QObject(container) {}
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::Hide) {
            if (watched->objectName() == QLatin1String("aetherComboPopup"))
                watched->setObjectName(QString());
            watched->removeEventFilter(this);
            deleteLater();
        }
        return false;
    }
};

// The value of a knob, fader or gain handle of our own: a control the keyboard
// reaches. A gauge has a value too, but is not one.
QAccessibleValueInterface* ownValueControl(const QWidget* w)
{
    if (w->focusPolicy() == Qt::NoFocus) {
        return nullptr;
    }
    QAccessibleInterface* a = QAccessible::queryAccessibleInterface(const_cast<QWidget*>(w));
    return a ? a->valueInterface() : nullptr;
}

QString widgetValue(const QWidget* w, bool* truncated = nullptr)
{
    if (auto* s = qobject_cast<const QAbstractSlider*>(w))
        return QString::number(s->value());
    if (auto* b = qobject_cast<const QAbstractButton*>(w)) {
        if (b->isCheckable())
            return b->isChecked() ? QStringLiteral("checked")
                                  : QStringLiteral("unchecked");
        return b->text();
    }
    if (auto* cb = qobject_cast<const QComboBox*>(w))
        return cb->currentText();
    if (auto* le = qobject_cast<const QLineEdit*>(w)) {
        // Never serialize masked fields (password / PIN / keychain secrets):
        // dumpTree is written to a temp tree.json, so returning the cleartext
        // would exfiltrate credentials. Reporting a placeholder keeps the field
        // assertable (present / non-empty) without leaking the value. (#3646)
        return automationLineEditValue(le);
    }
    // Text views (transcripts, logs, terminals) carry a bounded prefix; the `text`
    // verb returns the full document. Read via the plainText Q_PROPERTY that
    // QTextEdit/QPlainTextEdit/QTextBrowser export, so no QtWidgets include (EB2).
    // An empty view still yields a valid "" for assertions. (#5078)
    {
        const QVariant plain = w->property("plainText");
        if (plain.isValid()) {
            const QString doc = plain.toString();
            if (doc.size() <= kTextViewValueCap)
                return doc;
            // Cut on a code-point boundary: a cap landing between the halves
            // of a surrogate pair would leave a lone surrogate that the JSON
            // encoder replaces with U+FFFD.
            int cut = kTextViewValueCap;
            if (doc.at(cut - 1).isHighSurrogate())
                --cut;
            if (truncated)
                *truncated = true;
            return doc.left(cut) + QStringLiteral("…<truncated>");
        }
    }
    if (auto* sb = qobject_cast<const QSpinBox*>(w))
        return QString::number(sb->value());
    if (auto* ds = qobject_cast<const QDoubleSpinBox*>(w))
        return QString::number(ds->value());
    if (auto* pb = qobject_cast<const QProgressBar*>(w))
        return QString::number(pb->value());
    if (auto* lb = qobject_cast<const QLabel*>(w))
        return lb->text();
    // The number a screen reader is told.
    if (QAccessibleValueInterface* v = ownValueControl(w)) {
        return QString::number(v->currentValue().toDouble());
    }
    return QString();  // null -> omitted from snapshot
}

// Short class name without the AetherSDR:: (or any) namespace prefix.
QString shortClassName(const QObject* o)
{
    return QString::fromUtf8(o->metaObject()->className())
        .section(QStringLiteral("::"), -1);
}

// Human-readable name for a Qt::CursorShape.  Lets a driver assert hover
// affordance (a clickable field carries PointingHandCursor, a text field an
// IBeam) without observing the live OS cursor, which no widget grab captures.
const char* cursorShapeName(Qt::CursorShape shape)
{
    switch (shape) {
        case Qt::ArrowCursor:        return "arrow";
        case Qt::UpArrowCursor:      return "uparrow";
        case Qt::CrossCursor:        return "cross";
        case Qt::WaitCursor:         return "wait";
        case Qt::IBeamCursor:        return "ibeam";
        case Qt::SizeVerCursor:      return "sizever";
        case Qt::SizeHorCursor:      return "sizehor";
        case Qt::SizeBDiagCursor:    return "sizebdiag";
        case Qt::SizeFDiagCursor:    return "sizefdiag";
        case Qt::SizeAllCursor:      return "sizeall";
        case Qt::BlankCursor:        return "blank";
        case Qt::SplitVCursor:       return "splitv";
        case Qt::SplitHCursor:       return "splith";
        case Qt::PointingHandCursor: return "pointinghand";
        case Qt::ForbiddenCursor:    return "forbidden";
        case Qt::OpenHandCursor:     return "openhand";
        case Qt::ClosedHandCursor:   return "closedhand";
        case Qt::WhatsThisCursor:    return "whatsthis";
        case Qt::BusyCursor:         return "busy";
        case Qt::DragMoveCursor:     return "dragmove";
        case Qt::DragCopyCursor:     return "dragcopy";
        case Qt::DragLinkCursor:     return "draglink";
        default:                     return "other";
    }
}

QJsonObject describeWidget(QWidget* w, bool accessibilityAudit)
{
    QJsonObject o;
    o[QStringLiteral("class")] = QString::fromUtf8(w->metaObject()->className());
    if (!w->objectName().isEmpty())
        o[QStringLiteral("objectName")] = w->objectName();
    if (!w->accessibleName().isEmpty())
        o[QStringLiteral("accessibleName")] = w->accessibleName();
    if (!w->accessibleDescription().isEmpty()) {
        o[QStringLiteral("accessibleDescription")] = w->accessibleDescription();
    }
    // Tooltip text — some hints (e.g. the two distinct "Clear" tooltips) carry
    // the only human-meaningful distinction between otherwise-identical controls,
    // so an assertion needs them observable, not just visible on hover (#3646).
    if (!w->toolTip().isEmpty())
        o[QStringLiteral("toolTip")] = w->toolTip();
    o[QStringLiteral("enabled")] = w->isEnabled();
    o[QStringLiteral("visible")] = w->isVisible();

    if (accessibilityAudit && w->isVisible()
        && (w->focusPolicy() != Qt::NoFocus || qobject_cast<QAbstractButton*>(w))) {
        const QAccessibleInterface* iface = QAccessible::queryAccessibleInterface(w);
        const QAccessibleInterface* parent = iface ? iface->parent() : nullptr;
        // Composite controls can hide their internal editors from the accessible tree.
        if (!parent || parent->indexOfChild(iface) >= 0) {
            o[QStringLiteral("accessibilityNamed")] =
                iface && !iface->text(QAccessible::Name).trimmed().isEmpty();
        }
    }

    // Explicitly-set mouse cursor shape — only reported when this widget owns a
    // cursor (WA_SetCursor), so a driver can prove hover affordance (clickable
    // flag fields carry "pointinghand") without observing the live OS cursor,
    // which no screenshot/grab captures (#4036).
    if (w->testAttribute(Qt::WA_SetCursor)) {
        o[QStringLiteral("cursor")] = QLatin1String(cursorShapeName(w->cursor().shape()));
    }

    // Geometry in global screen coordinates so a driver can correlate with
    // computer-use / screenshots if it ever needs to.
    const QPoint gp = w->mapToGlobal(QPoint(0, 0));
    QJsonObject geo;
    geo[QStringLiteral("x")] = gp.x();
    geo[QStringLiteral("y")] = gp.y();
    geo[QStringLiteral("w")] = w->width();
    geo[QStringLiteral("h")] = w->height();
    o[QStringLiteral("geometry")] = geo;

    // Window state for top-level windows, so maximize/restore/minimize can be
    // asserted without a screenshot (#3918). Status-bar text comes from the
    // "currentMessage" dynamic property MainWindow mirrors, not the QStatusBar type:
    // core/ must not grow QtWidgets knowledge (EB2). (#4864)
    {
        const QVariant msg = w->property("currentMessage");
        if (msg.isValid() && !msg.toString().isEmpty())
            o[QStringLiteral("statusMessage")] = msg.toString();
    }

    if (w->isWindow()) {
        const Qt::WindowStates st = w->windowState();
        const char* ws = "normal";
        if (st & Qt::WindowMinimized)       ws = "minimized";
        else if (st & Qt::WindowFullScreen) ws = "fullscreen";
        else if (st & Qt::WindowMaximized)  ws = "maximized";
        o[QStringLiteral("windowState")] = QLatin1String(ws);
    }

    bool valTruncated = false;
    const QString val = widgetValue(w, &valTruncated);
    if (!val.isNull()) {
        o[QStringLiteral("value")] = val;
        // Machine-readable truncation signal: the "…<truncated>" marker is
        // in-band and a transcript could contain it itself. (#5078)
        if (valTruncated)
            o[QStringLiteral("valueTruncated")] = true;
    }

    // A checkable button reports its value as "checked"/"unchecked", which hides
    // the label that says *which* control it is (the six DSP method buttons —
    // NR2 … BNR — were indistinguishable without a screenshot). Surface the
    // button text and a boolean check-state so a driver can read both the
    // identity and the on/off state from dumpTree alone (#3856).
    if (auto* b = qobject_cast<const QAbstractButton*>(w); b && b->isCheckable()) {
        if (!b->text().isEmpty())
            o[QStringLiteral("text")] = b->text();
        o[QStringLiteral("checked")] = b->isChecked();
    }

    // Range for numeric controls — lets a driver validate against the real
    // bounds (scale) and detect wrapping/circular sliders without guessing
    // extremes (#3646).
    if (auto* s = qobject_cast<const QAbstractSlider*>(w)) {
        o[QStringLiteral("range")] = QJsonObject{{QStringLiteral("min"), s->minimum()},
                                                 {QStringLiteral("max"), s->maximum()}};
        o[QStringLiteral("sliderDown")] = s->isSliderDown();
    } else if (auto* sb = qobject_cast<const QSpinBox*>(w)) {
        o[QStringLiteral("range")] = QJsonObject{{QStringLiteral("min"), sb->minimum()},
                                                 {QStringLiteral("max"), sb->maximum()}};
    } else if (auto* ds = qobject_cast<const QDoubleSpinBox*>(w)) {
        o[QStringLiteral("range")] = QJsonObject{{QStringLiteral("min"), ds->minimum()},
                                                 {QStringLiteral("max"), ds->maximum()}};
    }

    // Full option list for a combo box, so a driver can verify the available
    // choices non-destructively — `value` reports only the active text, which
    // can't prove the rest of the set without stepping (and applying) each one
    // (#3646).
    if (auto* cb = qobject_cast<const QComboBox*>(w)) {
        QJsonArray items;
        for (int i = 0; i < cb->count(); ++i)
            items.append(cb->itemText(i));
        o[QStringLiteral("items")] = items;
        o[QStringLiteral("currentIndex")] = cb->currentIndex();
    }

    // Surface the TX-keying marker so an agent can see which controls invoke()
    // will refuse before trying them (#3646).
    if (w->property(kTxKeyingProperty).toBool())
        o[QStringLiteral("keying")] = true;
    if (isTxSetpointControl(w))
        o[QStringLiteral("txSetpoint")] = true;
    {
        const QVariant sliceId = w->property("sliceId");
        if (sliceId.isValid()) {
            o[QStringLiteral("sliceId")] = sliceId.toInt();
        }
    }
    {
        const QVariant centerLockSliceId = w->property("centerLockSliceId");
        if (centerLockSliceId.isValid()) {
            o[QStringLiteral("centerLockSliceId")] = centerLockSliceId.toInt();
            o[QStringLiteral("centerMhz")] = w->property("centerMhz").toDouble();
            o[QStringLiteral("bandwidthMhz")] = w->property("bandwidthMhz").toDouble();
            // Pan/waterfall alignment. Each waterfall row carries its own
            // frequency extent and is resampled into the current view, so a row
            // whose extent disagrees with the pan renders at the wrong
            // frequency. Publishing the last row's extent alongside the pan's
            // own geometry — plus the signed centre error in Hz — turns
            // "the waterfall looks off" into an assertable number.
            const QVariant wfLow = w->property("wfRowLowMhz");
            const QVariant wfHigh = w->property("wfRowHighMhz");
            if (wfLow.isValid() && wfHigh.isValid()) {
                const double lo = wfLow.toDouble();
                const double hi = wfHigh.toDouble();
                if (!std::isnan(lo) && !std::isnan(hi)) {
                    o[QStringLiteral("wfRowLowMhz")] = lo;
                    o[QStringLiteral("wfRowHighMhz")] = hi;
                    o[QStringLiteral("wfRowCenterMhz")] = (lo + hi) / 2.0;
                    o[QStringLiteral("wfRowSpanMhz")] = hi - lo;
                    o[QStringLiteral("wfCenterErrorHz")] =
                        ((lo + hi) / 2.0 - w->property("centerMhz").toDouble()) * 1.0e6;
                }
            }
        }
    }

    // Surface the spectrum's measured FFT noise floor (dBm) when a widget
    // exposes it as a Q_PROPERTY (SpectrumWidget). Read generically via the
    // meta-object so the core bridge stays decoupled from the GUI class. Lets
    // a driver sample post-TX floor recovery numerically (#3804). The sentinel
    // -1000 means "no measurement yet"; emit only a real reading.
    {
        const QVariant nf = w->property("noiseFloorDbm");
        if (nf.isValid() && nf.toDouble() > -500.0) {
            o[QStringLiteral("noiseFloorDbm")] = nf.toDouble();
            const QVariant df = w->property("displayFloorDbm");
            if (df.isValid() && df.toDouble() > -500.0)
                o[QStringLiteral("displayFloorDbm")] = df.toDouble();
            const QVariant pi = w->property("panIndex");
            if (pi.isValid())
                o[QStringLiteral("panIndex")] = pi.toInt();
        }
    }

    // Surface an HGauge's label/value/scale when the widget publishes them as
    // dynamic properties (custom-painted, no Q_OBJECT, so read generically via
    // the meta-object — same decoupled pattern as noiseFloorDbm above). Lets a
    // driver assert the MtrApplet °C/°F range switch and the live numeric
    // overlays (PA Temp, fan RPM) numerically, not by pixel-reading (#3886).
    {
        const QVariant gl = w->property("gaugeLabel");
        if (gl.isValid()) {
            o[QStringLiteral("gaugeLabel")] = gl.toString();
            o[QStringLiteral("gaugeUnit")] = w->property("gaugeUnit").toString();
            o[QStringLiteral("gaugeValue")] = w->property("gaugeValue").toDouble();
            // gaugeFraction is the DERIVED state — the fill actually painted,
            // after ballistics. Every other field here is an INPUT, and the
            // inputs read correct even while the bar does not, so an assertion
            // over them alone cannot see a stale fill (#3845, #4636).
            o[QStringLiteral("gaugeFraction")] = w->property("gaugeFraction").toDouble();
            QJsonObject range;
            range[QStringLiteral("min")] = w->property("gaugeMin").toDouble();
            range[QStringLiteral("max")] = w->property("gaugeMax").toDouble();
            range[QStringLiteral("redStart")] = w->property("gaugeRedStart").toDouble();
            range[QStringLiteral("yellowStart")] = w->property("gaugeYellowStart").toDouble();
            o[QStringLiteral("gaugeRange")] = range;
            o[QStringLiteral("gaugeTicks")] = w->property("gaugeTicks").toString();
            o[QStringLiteral("gaugePeak")] = w->property("gaugePeak").toDouble();
            o[QStringLiteral("gaugePeakEnabled")] =
                w->property("gaugePeakEnabled").toBool();
        }
    }

    // The custom-painted analog meters publish their live mechanics as dynamic
    // properties. Surface them generically so bridge validation can prove the
    // standard meter's native SWR filtering and the PWR applet's two calibrated
    // movements without coupling the core automation server to gui/ headers.
    {
        const QVariant txSwrSource = w->property("txSwrSource");
        if (txSwrSource.isValid()) {
            o[QStringLiteral("txSwrSource")] = txSwrSource.toString();
            o[QStringLiteral("txSwr")] = w->property("txSwr").toDouble();
            o[QStringLiteral("txSwrRaw")] = w->property("txSwrRaw").toDouble();
            o[QStringLiteral("txSwrForwardWatts")] =
                w->property("txSwrForwardWatts").toDouble();
            o[QStringLiteral("txSwrPowerEnvelopeWatts")] =
                w->property("txSwrPowerEnvelopeWatts").toDouble();
            o[QStringLiteral("txSwrMinimumForwardWatts")] =
                w->property("txSwrMinimumForwardWatts").toDouble();
            o[QStringLiteral("txSwrHeld")] = w->property("txSwrHeld").toBool();
            o[QStringLiteral("txMode")] = w->property("txMode").toString();
            o[QStringLiteral("transmitting")] =
                w->property("transmitting").toBool();
        }
        const QVariant meterStyle = w->property("meterStyle");
        if (meterStyle.isValid()) {
            o[QStringLiteral("meterStyle")] = meterStyle.toString();
        }
        const QVariant faceTheme = w->property("faceTheme");
        if (faceTheme.isValid()) {
            o[QStringLiteral("faceTheme")] = faceTheme.toString();
        }
        const QVariant designVersion = w->property("geometryDesignVersion");
        if (designVersion.isValid()) {
            o[QStringLiteral("geometryDesignVersion")] = designVersion.toInt();
            o[QStringLiteral("forwardWatts")] =
                w->property("forwardWatts").toDouble();
            o[QStringLiteral("reflectedWatts")] =
                w->property("reflectedWatts").toDouble();
            o[QStringLiteral("reflectedPowerSource")] =
                w->property("reflectedPowerSource").toString();
            o[QStringLiteral("swr")] = w->property("swr").toDouble();
            o[QStringLiteral("rangeMultiplier")] =
                w->property("rangeMultiplier").toDouble();
            o[QStringLiteral("rangeCeilingMultiplier")] =
                w->property("rangeCeilingMultiplier").toDouble();
            o[QStringLiteral("rangeForwardFullScaleWatts")] =
                w->property("rangeForwardFullScaleWatts").toDouble();
            o[QStringLiteral("rangeReflectedFullScaleWatts")] =
                w->property("rangeReflectedFullScaleWatts").toDouble();
            o[QStringLiteral("rangeHoldPending")] =
                w->property("rangeHoldPending").toBool();
            o[QStringLiteral("rangeLegendVisible")] =
                w->property("rangeLegendVisible").toBool();
            o[QStringLiteral("transmitting")] =
                w->property("transmitting").toBool();
            o[QStringLiteral("effectiveActive")] =
                w->property("effectiveActive").toBool();
            o[QStringLiteral("automationFixture")] =
                w->property("automationFixture").toBool();
            o[QStringLiteral("forwardAngleRadians")] =
                w->property("forwardAngleRadians").toDouble();
            o[QStringLiteral("reflectedAngleRadians")] =
                w->property("reflectedAngleRadians").toDouble();
            o[QStringLiteral("intersectionX")] =
                w->property("intersectionX").toDouble();
            o[QStringLiteral("intersectionY")] =
                w->property("intersectionY").toDouble();
            o[QStringLiteral("nearestSwrGuide")] =
                w->property("nearestSwrGuide").toString();
            o[QStringLiteral("nearestGuideDistancePx")] =
                w->property("nearestGuideDistancePx").toDouble();
            o[QStringLiteral("displayedForwardWatts")] =
                w->property("displayedForwardWatts").toDouble();
            o[QStringLiteral("displayedReflectedWatts")] =
                w->property("displayedReflectedWatts").toDouble();
            o[QStringLiteral("displayedForwardAngleRadians")] =
                w->property("displayedForwardAngleRadians").toDouble();
            o[QStringLiteral("displayedReflectedAngleRadians")] =
                w->property("displayedReflectedAngleRadians").toDouble();
            o[QStringLiteral("needleAnimationActive")] =
                w->property("needleAnimationActive").toBool();
        }
    }

    QJsonArray kids;
    const QObjectList children = w->children();
    for (QObject* child : children) {
        if (auto* cw = qobject_cast<QWidget*>(child)) {
            // Any child that is itself a window is already enumerated by
            // doDumpTree()'s topLevelWidgets() loop — in Qt 6 that list is
            // exactly the isWindow() set, so skipping here drops a duplicate
            // and never the only copy. This covers a floated pan's
            // PanFloatingWindow (a Qt::Window parented to MainWindow for
            // z-order/lifetime) and equally parented QMenu popups and
            // dialogs. Describing them here too serialized the whole window
            // twice, so every widget inside a floated pan appeared as a
            // duplicate — two VfoWidgets for one slice.
            if (cw->isWindow())
                continue;
            kids.append(describeWidget(cw, accessibilityAudit));
        }
    }

    if (auto* menu = qobject_cast<const QMenu*>(w)) {
        QJsonArray actions;
        for (const QAction* action : menu->actions()) {
            const QJsonObject actionNode = describeAction(action, menu);
            actions.append(actionNode);
            kids.append(actionNode);
        }
        if (!actions.isEmpty()) {
            o[QStringLiteral("actions")] = actions;
        }
    }

    if (!kids.isEmpty())
        o[QStringLiteral("children")] = kids;

    return o;
}

QJsonObject describeHitWidget(const QWidget* w)
{
    if (!w) {
        return QJsonObject{};
    }

    QJsonObject o;
    o[QStringLiteral("class")] = shortClassName(w);
    o[QStringLiteral("fullClass")] =
        QString::fromUtf8(w->metaObject()->className());
    if (!w->objectName().isEmpty()) {
        o[QStringLiteral("objectName")] = w->objectName();
    }
    if (!w->accessibleName().isEmpty()) {
        o[QStringLiteral("accessibleName")] = w->accessibleName();
    }
    if (!w->accessibleDescription().isEmpty()) {
        o[QStringLiteral("accessibleDescription")] = w->accessibleDescription();
    }
    o[QStringLiteral("visible")] = w->isVisible();
    o[QStringLiteral("enabled")] = w->isEnabled();

    const QPoint gp = w->mapToGlobal(QPoint(0, 0));
    o[QStringLiteral("geometry")] = QJsonObject{
        {QStringLiteral("x"), gp.x()},
        {QStringLiteral("y"), gp.y()},
        {QStringLiteral("w"), w->width()},
        {QStringLiteral("h"), w->height()},
    };

    QJsonArray ancestors;
    const QWidget* p = w;
    while (p) {
        QJsonObject a;
        a[QStringLiteral("class")] = shortClassName(p);
        if (!p->objectName().isEmpty()) {
            a[QStringLiteral("objectName")] = p->objectName();
        }
        if (!p->accessibleName().isEmpty()) {
            a[QStringLiteral("accessibleName")] = p->accessibleName();
        }
        if (!p->accessibleDescription().isEmpty()) {
            a[QStringLiteral("accessibleDescription")] = p->accessibleDescription();
        }
        ancestors.append(a);
        p = p->parentWidget();
    }
    o[QStringLiteral("ancestors")] = ancestors;
    return o;
}

void collectIdentityMatches(QWidget* w, const QString& target,
                            QList<QWidget*>& out)
{
    const QString fullClass = QString::fromUtf8(w->metaObject()->className());
    if (fullClass == target
        || shortClassName(w) == target
        || w->accessibleName() == target) {
        out.append(w);
    }
    const QObjectList children = w->children();
    for (QObject* child : children) {
        if (auto* cw = qobject_cast<QWidget*>(child)) {
            collectIdentityMatches(cw, target, out);
        }
    }
}

void collectObjectNameMatches(QWidget* w, const QString& target,
                              QList<QWidget*>& out)
{
    if (w->objectName() == target) {
        out.append(w);
    }
    const QObjectList children = w->children();
    for (QObject* child : children) {
        if (auto* cw = qobject_cast<QWidget*>(child)) {
            collectObjectNameMatches(cw, target, out);
        }
    }
}

// Last-resort match by a button's visible text — agents often know a control
// only by its label ("Send", "Transmit"). Lowest priority so an objectName /
// accessibleName / class always wins first.
void collectButtonTextMatches(QWidget* w, const QString& target,
                              QList<QWidget*>& out)
{
    if (auto* b = qobject_cast<QAbstractButton*>(w)) {
        if (b->text() == target) {
            out.append(w);
        }
    }
    const QObjectList children = w->children();
    for (QObject* child : children) {
        if (auto* cw = qobject_cast<QWidget*>(child)) {
            collectButtonTextMatches(cw, target, out);
        }
    }
}

int widgetResolutionRank(const QWidget* w)
{
    const bool visible = w->isVisible();
    const bool enabled = w->isEnabled();
    if (visible && enabled) {
        return 0;
    }
    if (visible) {
        return 1;
    }
    if (enabled) {
        return 2;
    }
    return 3;
}

QList<QWidget*> preferredWidgetOrder(QList<QWidget*> widgets)
{
    std::stable_sort(widgets.begin(), widgets.end(),
                     [](const QWidget* lhs, const QWidget* rhs) {
                         return widgetResolutionRank(lhs)
                             < widgetResolutionRank(rhs);
                     });
    return widgets;
}

QWidget* preferredWidget(const QList<QWidget*>& widgets)
{
    if (widgets.isEmpty()) {
        return nullptr;
    }

    const auto it = std::min_element(
        widgets.begin(), widgets.end(),
        [](const QWidget* lhs, const QWidget* rhs) {
            return widgetResolutionRank(lhs) < widgetResolutionRank(rhs);
        });
    return it == widgets.end() ? nullptr : *it;
}

QWidget* resolveWithinScopes(const QList<QWidget*>& scopes,
                             const QString& target)
{
    const QList<QWidget*> orderedScopes = preferredWidgetOrder(scopes);
    QList<QWidget*> matches;
    for (QWidget* scope : orderedScopes) {
        collectObjectNameMatches(scope, target, matches);
    }
    if (QWidget* m = preferredWidget(matches)) {
        return m;
    }

    matches.clear();
    for (QWidget* scope : orderedScopes) {
        collectIdentityMatches(scope, target, matches);
    }
    if (QWidget* m = preferredWidget(matches)) {
        return m;
    }

    matches.clear();
    for (QWidget* scope : orderedScopes) {
        collectButtonTextMatches(scope, target, matches);
    }
    return preferredWidget(matches);
}

// Collect every widget whose short class name matches `cls`, anywhere under
// `w`. Used to enumerate all SpectrumWidgets (one per pan) so `grab pan <index>`
// can pick a specific surface instead of the first match. (#3646)
void collectByClass(QWidget* w, const QString& cls, QList<QWidget*>& out)
{
    if (shortClassName(w) == cls)
        out.append(w);
    const QObjectList children = w->children();
    for (QObject* child : children)
        if (auto* cw = qobject_cast<QWidget*>(child))
            collectByClass(cw, cls, out);
}

QList<QWidget*> findWidgetsByClass(const QString& cls)
{
    QList<QWidget*> out;
    const QWidgetList tops = QApplication::topLevelWidgets();
    for (QWidget* tlw : tops)
        collectByClass(tlw, cls, out);
    return out;
}

// Keep findWidgetsByClass exact for existing callers. EQ canvases are
// ClientEqEditorCanvas subclasses, so their bridge enumeration deliberately
// uses QObject inheritance instead.
void collectClientEqCurveWidgets(QWidget* widget, QList<QWidget*>& out)
{
    if (widget->inherits("AetherSDR::ClientEqCurveWidget")) {
        out.append(widget);
    }
    const QObjectList children = widget->children();
    for (QObject* child : children) {
        if (auto* childWidget = qobject_cast<QWidget*>(child)) {
            collectClientEqCurveWidgets(childWidget, out);
        }
    }
}

QList<QWidget*> findClientEqCurveWidgets()
{
    QList<QWidget*> out;
    const QWidgetList tops = QApplication::topLevelWidgets();
    for (QWidget* topLevel : tops) {
        collectClientEqCurveWidgets(topLevel, out);
    }
    return out;
}

struct ObjectInventory {
    int count{0};
    QMap<QString, int> classes;
};

void collectObjectInventory(const QObject* object,
                            QSet<const QObject*>& seen,
                            ObjectInventory& inventory)
{
    if (!object || seen.contains(object)) {
        return;
    }
    seen.insert(object);
    ++inventory.count;
    inventory.classes[QString::fromUtf8(object->metaObject()->className())]++;
    for (const QObject* child : object->children()) {
        collectObjectInventory(child, seen, inventory);
    }
}

ObjectInventory inventoryFor(const QList<QObject*>& roots)
{
    ObjectInventory inventory;
    QSet<const QObject*> seen;
    for (const QObject* root : roots) {
        collectObjectInventory(root, seen, inventory);
    }
    return inventory;
}

ObjectInventory inventoryForObjectThread(QObject* root)
{
    if (!root) {
        return {};
    }
    QThread* owner = root->thread();
    if (!owner || owner == QThread::currentThread() || !owner->isRunning()) {
        return inventoryFor(QList<QObject*>{root});
    }

    ObjectInventory inventory;
    const bool invoked = QMetaObject::invokeMethod(
        root,
        [root, &inventory]() {
            inventory = inventoryFor(QList<QObject*>{root});
        },
        Qt::BlockingQueuedConnection);
    return invoked ? inventory : ObjectInventory{};
}

QJsonObject inventoryClassesJson(const ObjectInventory& inventory)
{
    QJsonObject classes;
    for (auto it = inventory.classes.constBegin(); it != inventory.classes.constEnd(); ++it) {
        classes.insert(it.key(), it.value());
    }
    return classes;
}

// Map a UI pan index (SpectrumWidget::panIndex) to the radio stream panId by
// ascending from the matching SpectrumWidget to its PanadapterApplet, which
// carries the panId. Both are read via the meta-object so core/ needs no GUI
// header. Empty if no such pan. (#3646 — `pan close <index>`)
QString panIdForIndex(int index)
{
    const QList<QWidget*> spectra = findWidgetsByClass(QStringLiteral("SpectrumWidget"));
    for (QWidget* sw : spectra) {
        const QVariant pi = sw->property("panIndex");
        if (!pi.isValid() || pi.toInt() != index)
            continue;
        for (QWidget* a = sw; a; a = a->parentWidget()) {
            if (shortClassName(a) == QLatin1String("PanadapterApplet")) {
                const QVariant pid = a->property("panId");
                if (pid.isValid())
                    return pid.toString();
            }
        }
    }
    return QString();
}

QWidget* panSpectrumWidgetForIndex(int index, QJsonArray* available = nullptr)
{
    const QList<QWidget*> spectra = findWidgetsByClass(QStringLiteral("SpectrumWidget"));
    QWidget* match = nullptr;
    for (QWidget* sw : spectra) {
        const QVariant pi = sw->property("panIndex");
        if (!pi.isValid()) {
            continue;
        }
        if (available) {
            available->append(pi.toInt());
        }
        // Prefer a visible surface if duplicate indices ever coexist (e.g. mid
        // float/dock reparent); otherwise the first index match wins below.
        if (pi.toInt() == index && (!match || sw->isVisible())) {
            match = sw;
        }
    }
    return match;
}

QWidget* panadapterAppletForSpectrum(QWidget* spectrum)
{
    for (QWidget* a = spectrum; a; a = a->parentWidget()) {
        if (shortClassName(a) == QLatin1String("PanadapterApplet")) {
            return a;
        }
    }
    return nullptr;
}

QWidget* spectrumForVfoWidget(QWidget* vfo)
{
    for (QWidget* a = vfo; a; a = a->parentWidget()) {
        if (shortClassName(a) == QLatin1String("SpectrumWidget")) {
            return a;
        }
    }
    return nullptr;
}

QString panIdForSpectrumWidget(QWidget* spectrum)
{
    if (QWidget* applet = panadapterAppletForSpectrum(spectrum)) {
        const QVariant pid = applet->property("panId");
        if (pid.isValid()) {
            return pid.toString();
        }
    }
    return QString();
}

QJsonObject widgetGeometryJson(const QWidget* widget)
{
    if (!widget) {
        return QJsonObject{};
    }
    const QPoint global = widget->mapToGlobal(QPoint(0, 0));
    return QJsonObject{
        {QStringLiteral("x"), global.x()},
        {QStringLiteral("y"), global.y()},
        {QStringLiteral("w"), widget->width()},
        {QStringLiteral("h"), widget->height()},
    };
}

QWidget* vfoWidgetForPanIndex(int index)
{
    const QList<QWidget*> vfos = findWidgetsByClass(QStringLiteral("VfoWidget"));
    QWidget* fallback = nullptr;
    for (QWidget* vfo : vfos) {
        for (QWidget* a = vfo; a; a = a->parentWidget()) {
            if (shortClassName(a) != QLatin1String("SpectrumWidget")) {
                continue;
            }
            const QVariant pi = a->property("panIndex");
            if (pi.isValid() && pi.toInt() == index) {
                if (vfo->isVisible()) {
                    return vfo;
                }
                if (!fallback) {
                    fallback = vfo;
                }
            }
            break;
        }
    }
    return fallback;
}

QWidget* vfoWidgetForSliceId(int sliceId)
{
    const QList<QWidget*> vfos = findWidgetsByClass(QStringLiteral("VfoWidget"));
    QWidget* fallback = nullptr;
    for (QWidget* vfo : vfos) {
        const QVariant sid = vfo->property("sliceId");
        if (!sid.isValid() || sid.toInt() != sliceId) {
            continue;
        }
        if (vfo->isVisible()) {
            return vfo;
        }
        if (!fallback) {
            fallback = vfo;
        }
    }
    return fallback;
}

QWidget* resolveVfoSelector(const QString& target)
{
    static const QRegularExpression sliceRe(
        QStringLiteral("^vfo(?:\\s+|:)slice(?:\\s+|:)(\\d+)$"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch sliceMatch = sliceRe.match(target.trimmed());
    if (sliceMatch.hasMatch()) {
        bool ok = false;
        const int sliceId = sliceMatch.captured(1).toInt(&ok);
        return ok ? vfoWidgetForSliceId(sliceId) : nullptr;
    }

    static const QRegularExpression re(
        QStringLiteral("^vfo(?:\\s+|:)(\\d+)$"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = re.match(target.trimmed());
    if (!m.hasMatch()) {
        return nullptr;
    }
    bool ok = false;
    const int index = m.captured(1).toInt(&ok);
    if (!ok) {
        return nullptr;
    }
    return vfoWidgetForPanIndex(index);
}

bool actionMatchesTarget(const QAction* action, const QString& target)
{
    return action->objectName() == target
        || action->text() == target
        || actionDisplayText(action) == target
        || action->toolTip() == target
        || action->statusTip() == target
        || actionDataText(action) == target;
}

ResolvedAction matchMenuAction(QMenu* menu, const QString& target)
{
    for (QAction* action : menu->actions()) {
        if (!action->isVisible()) {
            continue;
        }
        if (actionMatchesTarget(action, target)) {
            return {action, menu};
        }
        if (QMenu* submenu = action->menu(); submenu && submenu->isVisible()) {
            const ResolvedAction match = matchMenuAction(submenu, target);
            if (match.action) {
                return match;
            }
        }
    }
    return {};
}

ResolvedAction matchActionRecursive(QWidget* w, const QString& target)
{
    if (auto* menu = qobject_cast<QMenu*>(w)) {
        if (menu->isVisible()) {
            const ResolvedAction match = matchMenuAction(menu, target);
            if (match.action) {
                return match;
            }
        }
    }

    const QObjectList children = w->children();
    for (QObject* child : children) {
        if (auto* cw = qobject_cast<QWidget*>(child)) {
            const ResolvedAction match = matchActionRecursive(cw, target);
            if (match.action) {
                return match;
            }
        }
    }
    return {};
}

ResolvedAction resolveVisibleAction(const QString& target)
{
    const QWidgetList tops = QApplication::topLevelWidgets();
    for (QWidget* tlw : tops) {
        const ResolvedAction match = matchActionRecursive(tlw, target);
        if (match.action) {
            return match;
        }
    }
    return {};
}

// Walk a QMenu's actions WITHOUT the isVisible() gate, descending into
// submenus, so a menu-bar leaf action is reachable even while its menu is
// closed. The owning QMenu is returned so triggerMenuAction() can route through
// the closed-menu (action->trigger()) path. (#3646 fidelity — items 5 + 7)
ResolvedAction matchMenuActionUnconditional(QMenu* menu, const QString& target)
{
    for (QAction* action : menu->actions()) {
        if (action->isSeparator())
            continue;
        if (actionMatchesTarget(action, target))
            return {action, menu};
        if (QMenu* submenu = action->menu()) {
            const ResolvedAction match = matchMenuActionUnconditional(submenu, target);
            if (match.action)
                return match;
        }
    }
    return {};
}

// QMainWindow::menuBar() creates a replacement when its original menu bar has
// been moved into the title-bar layout. Query the existing widget tree instead
// so automation never alters the native menu ownership while looking it up.
QList<QMenuBar*> existingMenuBars(QMainWindow* window)
{
    if (!window) {
        return {};
    }
    return window->findChildren<QMenuBar*>(QString(), Qt::FindChildrenRecursively);
}

// Resolve a QAction anywhere in any top-level window's menu bar, regardless of
// whether the menu is currently open. This is what lets `invoke` drive
// menu-launched dialogs (AetherControl…/Network…/MQTT…/Radio Setup…/Connect…)
// and View→UI Scale→Zoom without the user first popping the menu.
ResolvedAction resolveMenuBarAction(const QString& target)
{
    const QWidgetList tops = QApplication::topLevelWidgets();
    // 1. Existing bars, including the bar embedded in TitleBar on all platforms.
    //    Searched unconditionally so a CLOSED menu resolves.
    for (QWidget* tlw : tops) {
        auto* mw = qobject_cast<QMainWindow*>(tlw);
        for (QMenuBar* mb : existingMenuBars(mw)) {
            for (QAction* topAction : mb->actions()) {
                // A top-level menu title (e.g. "Settings") matches but has no owning
                // QMenu to route through; its submenu is what carries the leaves.
                if (actionMatchesTarget(topAction, target)) {
                    return {topAction, nullptr};
                }
                if (QMenu* submenu = topAction->menu()) {
                    const ResolvedAction match = matchMenuActionUnconditional(submenu, target);
                    if (match.action) {
                        return match;
                    }
                }
            }
        }
    }
    // 2. Retain the fallback for menus exposed as top-level QMenu widgets,
    //    including native menus. Walk them unconditionally to reach closed menus. A
    //    transient context-menu/combo-popup QMenu won't carry our dialog/zoom
    //    labels, so the exact-text match stays unambiguous.
    for (QWidget* tlw : tops) {
        auto* menu = qobject_cast<QMenu*>(tlw);
        if (!menu)
            continue;
        const ResolvedAction match = matchMenuActionUnconditional(menu, target);
        if (match.action)
            return match;
    }
    return {};
}

// Capture a widget to an image. The QRhi panadapter needs a framebuffer
// readback (QWidget::grab() would return empty/garbage for a GPU surface),
// so route QRhiWidget through its own grab().
QImage grabWidget(QWidget* w)
{
    AutomationSensitiveGrabMask mask(w);
#ifdef AETHER_GPU_SPECTRUM
    // QRhiWidget inherits QWidget::grab() (which returns an empty pixmap for a
    // GPU surface); grabFramebuffer() is the real readback and returns a QImage.
    if (auto* rhi = qobject_cast<QRhiWidget*>(w))
        return rhi->grabFramebuffer();
#endif
    return w->grab().toImage();
}

// The single list of slice actions. It previously existed twice, by hand, and
// the two copies drifted: the `unknown slice action:` message omitted filter,
// agc and dsp — all of which work. That omission is not cosmetic; it is how a
// caller concludes a working action does not exist (#5102 was filed reporting
// squelch as absent when `slice dsp squelch` had implemented it all along).
QString sliceActionList()
{
    return QStringLiteral(
        "add|remove|select|tx|mode|filter|filterpreset|agc|dsp|tone|offset|diversity|"
        "centerlock|link|txant|rxant|rxsource|fixture|clearfixture");
}

QJsonObject err(const QString& msg)
{
    return QJsonObject{{QStringLiteral("ok"), false},
                       {QStringLiteral("error"), msg}};
}

// Render a frequency for an error message the way the caller typed it.
//
// 'f' with a fixed decimal count is wrong in both directions here: rounding a
// rejected value to whole MHz makes 105000.4 report as "105000, above the
// 105000 MHz ceiling", and printing a tiny one in full gives 300 leading zeros.
// 'g' with 15 significant digits keeps every realistic value in plain notation
// (it only goes exponential below 1e-5 or above 1e15, which is exactly where
// plain notation stops being readable), and 15 digits stays inside double's
// exact range so no rounding artifacts leak into a user-facing string.
QString formatMhz(double mhz)
{
    return QString::number(mhz, 'g', 15);
}

// Tunable range shared by every verb documented in MHz.
// FLOOR (0.001) matches typed VFO entry (VfoWidget.cpp / RxApplet.cpp); it stops
// nonsense like 1e-300, not unit mistakes.
// CEILING (10x the top of BandDefs.h, 10500 MHz) catches Hz passed as MHz, which
// the radio would silently ignore while the verb reports ok:true (#4550). Never
// auto-converted. Deliberately looser than the GUI's 50000 MHz XVTR cap; if one
// becomes authoritative, derive the other from it.
// kHz-for-MHz (14200) deliberately passes: it is indistinguishable from a real
// 14.2 GHz transverter request, and XVTR RF frequencies exceed the band table.
constexpr double kMinTunableMhz = 0.001;
constexpr double kMaxTunableMhz = 105'000.0;

// Top of the radio spectrum. Between kMaxTunableMhz and here an over-ceiling
// value is genuinely ambiguous rather than obviously Hz — see below.
constexpr double kSpectrumTopMhz = 300'000.0;

// Validate the frequency argument of an MHz verb (`tune`, `targettune`,
// `pan center`); the single definition so thresholds can't drift. Returns the
// refusal to send back, or nullopt with `mhz` set. NaN/inf are refused by name
// before any range check: QString::toDouble() accepts them and NaN passes every
// comparison.
std::optional<QJsonObject> refuseUntunableMhz(const QString& verb,
                                              const QString& value, double& mhz)
{
    bool parsed = false;
    mhz = value.toDouble(&parsed);
    if (!parsed || !std::isfinite(mhz) || mhz <= 0)
        return err(verb
                   + QStringLiteral(" requires a positive finite frequency in MHz"));
    if (mhz < kMinTunableMhz)
        return err(verb + QStringLiteral(" requires at least ")
                   + formatMhz(kMinTunableMhz) + QStringLiteral(" MHz — got ")
                   + formatMhz(mhz));
    if (mhz > kMaxTunableMhz) {
        // Above the ceiling but below the top of the spectrum is genuinely
        // ambiguous: it reads as an Hz-for-MHz mistake OR as a real millimetre-
        // wave allocation entered correctly in MHz (122.25 / 134 / 241 GHz).
        // Refuse either way, but present both readings — telling someone
        // dialling a 122 GHz transverter "did you mean 0.122250?" would be
        // confidently wrong, which is the failure mode this messaging exists to
        // avoid.
        if (mhz <= kSpectrumTopMhz)
            return err(verb + QStringLiteral(" takes MHz — got ") + formatMhz(mhz)
                       + QStringLiteral(", above the ") + formatMhz(kMaxTunableMhz)
                       + QStringLiteral(" MHz ceiling. If that was Hz, resend as ")
                       + QString::number(mhz / 1.0e6, 'f', 6)
                       + QStringLiteral("; if it is a millimetre-wave frequency in "
                                        "MHz, it is beyond what AetherSDR can tune"));
        return err(verb + QStringLiteral(" takes MHz, not Hz — got ") + formatMhz(mhz)
                   + QStringLiteral(" (did you mean ")
                   + QString::number(mhz / 1.0e6, 'f', 6)
                   + QStringLiteral("?)"));
    }
    return std::nullopt;
}

QJsonObject deferredResponse()
{
    return QJsonObject{{QStringLiteral("_deferred"), true}};
}

bool isDeferredResponse(const QJsonObject& response)
{
    return response.value(QStringLiteral("_deferred")).toBool(false);
}

bool writeJsonResponse(QLocalSocket* socket, const QJsonObject& response)
{
    if (!socket || socket->state() == QLocalSocket::UnconnectedState) {
        return false;
    }

    QByteArray payload = QJsonDocument(response).toJson(QJsonDocument::Compact);
    payload.append('\n');
    if (socket->write(payload) < 0) {
        qCWarning(lcAutomation) << "failed to write automation response:"
                                << socket->errorString();
        return false;
    }
    socket->flush();
    return true;
}

QJsonObject connectionRadioToJson(const RadioInfo& radio)
{
    QJsonObject o{
        {QStringLiteral("name"), radio.name},
        {QStringLiteral("model"), radio.model},
        // The wire-protocol discriminator (#4912). Without it `connect list`
        // describes a Hermes-Lite 2 in prose only — "Hermes-Lite 2" lives in
        // model, which is a display string — so a caller could not read the
        // family back and pass it to `connect ip`, and could not work around a
        // mis-resolved family either. RadioInfo has carried it since the
        // aetherd Gap B backend split; only the serialisation was missing.
        {QStringLiteral("family"),
         radio.family.isEmpty() ? QStringLiteral("flex") : radio.family.toLower()},
        {QStringLiteral("serial"), radio.serial},
        {QStringLiteral("version"), radio.version},
        {QStringLiteral("nickname"), radio.nickname},
        {QStringLiteral("callsign"), radio.callsign},
        {QStringLiteral("address"), radio.address.toString()},
        {QStringLiteral("port"), radio.port},
        {QStringLiteral("status"), radio.status},
        {QStringLiteral("inUse"), radio.inUse},
        {QStringLiteral("multiFlexEnabled"), radio.multiFlexEnabled},
        {QStringLiteral("routed"), radio.isRouted},
    };

    QJsonArray stations;
    for (const QString& station : radio.guiClientStations) {
        stations.append(station);
    }
    if (!stations.isEmpty()) {
        o[QStringLiteral("stations")] = stations;
    }

    QJsonArray handles;
    for (const QString& handle : radio.guiClientHandles) {
        handles.append(handle);
    }
    if (!handles.isEmpty()) {
        o[QStringLiteral("clientHandles")] = handles;
    }

    return o;
}

QJsonArray connectionRadioListToJson(const QList<RadioInfo>& radios)
{
    QJsonArray array;
    for (const RadioInfo& radio : radios) {
        array.append(connectionRadioToJson(radio));
    }
    return array;
}

// Parse a textual boolean from an invoke value: 1/true/on/yes/checked → true.
bool parseBool(const QString& v)
{
    const QString s = v.trimmed().toLower();
    return s == QLatin1String("1") || s == QLatin1String("true")
        || s == QLatin1String("on") || s == QLatin1String("yes")
        || s == QLatin1String("checked");
}

// TX-safety guard for invoke(): refuse a control that keys the transmitter unless
// AETHER_AUTOMATION_ALLOW_TX is set. Authoritative: the "aetherTxKeying" property
// set by markTxKeying() at creation (MOX/PTT, TUNE, ATU, CWX send, packet send).
// Fallback: a button-scoped name heuristic (sliders never key) for an unmarked
// control; it logs a warning so the control gets markTxKeying().
bool isTransmitControl(const QWidget* w)
{
    // Shared with the keyboard TX activation guard.
    const TransmitControlMatch match = transmitControlMatch(w);
    if (match == TransmitControlMatch::NameFallback) {
        qCWarning(lcAutomation).noquote()
            << "TX guard fell back to name match on" << w->property("text").toString()
            << "— add markTxKeying() at its creation site if it keys TX";
    }
    return match != TransmitControlMatch::None;
}

bool hasAnalyzerRfInChain(const QWidget* widget)
{
    for (const QWidget* current = widget; current; current = current->parentWidget()) {
        if (current->property("aetherLabRf").toBool()) { return true; }
    }
    return false;
}

bool hasTransmitControlInChain(const QWidget* widget)
{
    for (const QWidget* current = widget; current;
         current = current->parentWidget()) {
        if (isTransmitControl(current)) {
            return true;
        }
    }
    return false;
}

const QWidget* txSetpointInChain(const QWidget* widget)
{
    for (const QWidget* current = widget; current; current = current->parentWidget()) {
        if (isTxSetpointControl(current)) {
            return current;
        }
    }
    return nullptr;
}

#ifdef HAVE_WEBSOCKETS
// The first `drive:` / `tune_drive:` SET (two or more arguments, TCI's set
// convention) in a `tci send` payload, or empty. A read (`drive:0;`) is not one.
QString tciDriveSetCommand(const QString& payload)
{
    for (const QString& part : payload.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        const int colon = part.indexOf(QLatin1Char(':'));
        if (colon < 0) {
            continue;
        }
        const QString name = part.left(colon).trimmed().toLower();
        if ((name == QLatin1String("drive") || name == QLatin1String("tune_drive"))
            && part.mid(colon + 1).split(QLatin1Char(','), Qt::KeepEmptyParts).size() >= 2) {
            return part.trimmed();
        }
    }
    return {};
}

// The first `drive:` / `tune_drive:` SET in `payload` whose power is above
// `ceiling`, or that is not a plain `trx,power` pair the ceiling can be checked
// against (TciProtocol::cmdDrive sets only on exactly two arguments), or empty.
QString tciDriveSetAboveCeiling(const QString& payload, int ceiling)
{
    for (const QString& part : payload.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        if (tciDriveSetCommand(part).isEmpty()) {
            continue;
        }
        const QStringList args = part.mid(part.indexOf(QLatin1Char(':')) + 1)
                                     .split(QLatin1Char(','), Qt::KeepEmptyParts);
        bool okPower = false;
        const int power = args.size() == 2 ? args.at(1).trimmed().toInt(&okPower) : 0;
        if (!okPower || power > ceiling) {
            return part.trimmed();
        }
    }
    return {};
}
#endif

// A route that sets transmit drive by an amount the bridge cannot bound, or
// above the bound, while AETHER_AUTOMATION_TX_MAX_POWER is armed (#5851).
// `clampedRoute` names the route that does the same within the ceiling.
QString txCeilingBlockedError(const QString& target, int ceiling, const QString& clampedRoute)
{
    return QStringLiteral("blocked: '") + target
        + QStringLiteral("' would set transmit drive past the power ceiling "
                         "(AETHER_AUTOMATION_TX_MAX_POWER=%1). Use %2.")
              .arg(ceiling)
              .arg(clampedRoute);
}

// A drive-blocked result from a host with no automation handler: the fallback
// cannot be handed the power ceiling, so it refuses drive as if it were armed.
QString txDriveNoHandlerError(const QString& target)
{
    return QStringLiteral("blocked: '") + target
        + QStringLiteral("' sets transmit drive, and this host cannot pass the "
                         "power ceiling to it (no automation handler is installed).");
}

bool hasOwnTransmitMarker(const QObject* object)
{
    return object && object->property(kTxKeyingProperty).toBool();
}

bool isTransmitAction(const QAction* action, const QMenu* owner)
{
    if (hasOwnTransmitMarker(action) || hasOwnTransmitMarker(owner)) {
        return true;
    }

    // QAction labels such as "Tune to <spot>" and tooltips like "Next Tune
    // press transmits..." describe RX tuning or future behavior, not this
    // action keying TX. Keep the fallback narrow (whole-token match only); real
    // keying actions should be marked explicitly with kTxKeyingProperty.
    const QStringList hay{action->objectName(), actionDisplayText(action)};
    if (matchesTxDenyToken(hay, txDenyTokens())) {
        qCWarning(lcAutomation).noquote()
            << "TX guard fell back to QAction name match on"
            << actionDisplayText(action)
            << "— add an explicit TX marker at the action/menu creation site if it keys TX";
        return true;
    }
    return false;
}

bool triggerMenuAction(QAction* action, QMenu* menu)
{
    if (!action) {
        return false;
    }

    QPointer<QAction> actionGuard = action;
    QPointer<QMenu> menuGuard = menu;
    const QRect r = menu ? menu->actionGeometry(action) : QRect();
    if (menu && menu->isVisible() && r.isValid() && !r.isEmpty()) {
        const QPoint local = r.center();
        const QPoint global = menu->mapToGlobal(local);
        menu->setActiveAction(action);

        QMouseEvent press(QEvent::MouseButtonPress,
                          QPointF(local),
                          QPointF(local),
                          QPointF(global),
                          Qt::LeftButton,
                          Qt::LeftButton,
                          Qt::NoModifier);
        QCoreApplication::sendEvent(menu, &press);
        if (!menuGuard || !actionGuard) {
            return true;
        }

        QMouseEvent release(QEvent::MouseButtonRelease,
                            QPointF(local),
                            QPointF(local),
                            QPointF(global),
                            Qt::LeftButton,
                            Qt::NoButton,
                            Qt::NoModifier);
        QCoreApplication::sendEvent(menu, &release);
        return true;
    }

    action->trigger();
    if (menuGuard && menuGuard->isVisible()) {
        menuGuard->close();
    }
    return true;
}

// Best-effort: activate `win` so a native popup opened by a driven click has a
// valid parent QWindow; a QMenu popped from a backgrounded app can segfault in
// QWindow::geometry() on a null window. Off unless AETHER_AUTOMATION_RAISE=1,
// since activation steals focus. Only called from the deferred drive path.
void raiseWindowForPopup(QWidget* win)
{
    static const bool kEnabled = qEnvironmentVariableIsSet("AETHER_AUTOMATION_RAISE");
    if (!kEnabled || !win || !win->isVisible())
        return;          // default: no focus-steal; also don't force-show a hidden window
    win->raise();
    win->activateWindow();
}

// The app's primary top-level QMainWindow — menu-bar actions and the dialogs
// they open belong to it, so it's the window to activate before a menu trigger.
QWidget* primaryTopLevelWindow()
{
    const QWidgetList tops = QApplication::topLevelWidgets();
    for (QWidget* w : tops)
        if (qobject_cast<QMainWindow*>(w))
            return w;
    return nullptr;
}

// ---- Model snapshots for get(). Hand-built from existing getters so we don't
// have to annotate every model field as a Q_PROPERTY; one call returns the full
// assertable state an agent needs. ----

// linkedTo: peer slice id when this slice is a Slice Link member, else -1
// (supplied by the GUI's peer query — the link is client-side state).
QJsonObject sliceSnapshot(const SliceModel* s, int linkedTo,
                          const RxFilterControl& filterControl)
{
    QString filterPreset;
    for (const RxFilterPreset& preset : filterControl.presets) {
        if (preset.id == filterControl.selectedPresetId) {
            filterPreset = preset.label;
            break;
        }
    }
    QJsonObject advancedDsp;
    for (const DspParameterSpec& spec : dspParameterSpecs()) {
        const std::optional<int> value = s->dspParameter(spec.parameter);
        advancedDsp.insert(QString::fromLatin1(spec.id), !value ? QJsonValue(QJsonValue::Null)
            : spec.choices.isEmpty() ? QJsonValue(*value) : QJsonValue(spec.choices[*value]));
    }
    return QJsonObject{
        {QStringLiteral("advancedDsp"), advancedDsp},
        {QStringLiteral("sliceId"),    s->sliceId()},
        {QStringLiteral("letter"),     s->letter()},
        {QStringLiteral("panId"),      s->panId()},
        {QStringLiteral("frequency"),  s->frequency()},   // MHz
        {QStringLiteral("mode"),       s->mode()},
        {QStringLiteral("chainMode"), s->chainMode().isEmpty()
            ? QJsonValue() : QJsonValue(s->chainMode())},
        {QStringLiteral("filterLow"),  s->filterLow()},
        {QStringLiteral("filterHigh"), s->filterHigh()},
        {QStringLiteral("filterPresetId"), filterControl.selectedPresetId},
        {QStringLiteral("filterPreset"), filterPreset},
        {QStringLiteral("active"),     s->isActive()},
        {QStringLiteral("inCapture"),  s->inCapture()},
        {QStringLiteral("txSlice"),    s->isTxSlice()},
        {QStringLiteral("rxAntenna"),  s->rxAntenna()},
        {QStringLiteral("rxAntennaList"), QJsonArray::fromStringList(s->rxAntennaList())},
        {QStringLiteral("txAntennaList"), QJsonArray::fromStringList(s->txAntennaList())},
        {QStringLiteral("txAntenna"),  s->txAntenna()},   // live TX antenna — lets a driver enforce the dummy-load gate before keying (#3646)
        {QStringLiteral("rfGain"),     s->rfGain()},
        {QStringLiteral("audioGain"),  s->audioGain()},
        {QStringLiteral("flexAudioGain"), s->flexAudioGain()},
        {QStringLiteral("audioPan"),   s->audioPan()},
        {QStringLiteral("flexAudioPan"), s->flexAudioPan()},
        {QStringLiteral("audioMute"),  s->audioMute()},
        {QStringLiteral("flexAudioMute"), s->flexAudioMute()},
        {QStringLiteral("stepHz"), s->stepHz()},
        {QStringLiteral("manualSquelchLevel"), s->manualSquelchLevel()},
        {QStringLiteral("ritOn"), s->ritOn()},
        {QStringLiteral("ritFreq"), s->ritFreq()},
        {QStringLiteral("xitOn"), s->xitOn()},
        {QStringLiteral("xitFreq"), s->xitFreq()},
        {QStringLiteral("daxChannel"), s->daxChannel()},
        {QStringLiteral("locked"),     s->isLocked()},
        {QStringLiteral("diversity"),  s->diversity()},
        {QStringLiteral("diversityParent"), s->isDiversityParent()},
        {QStringLiteral("diversityChild"), s->isDiversityChild()},
        {QStringLiteral("diversityIndex"), s->diversityIndex()},
        {QStringLiteral("nb"),         s->nbOn()},
        // WHICH blanker, and NB2's fill. `nb` stays the bool it always was, so
        // an existing script reads the same field; a script that cares about the
        // second blanker reads these. This is the REQUEST — `get hostnb` is what
        // the DSP actually took.
        {QStringLiteral("nbKind"),     static_cast<int>(s->nbKind())},
        {QStringLiteral("nbFill"),     static_cast<int>(s->nbFill())},
        {QStringLiteral("nbLevel"),    s->nbLevel()},
        {QStringLiteral("nr"),         s->nrOn()},
        {QStringLiteral("nrLevel"),    s->nrLevel()},
        {QStringLiteral("anf"),        s->anfOn()},
        {QStringLiteral("apf"),        s->apfOn()},
        {QStringLiteral("apfLevel"),   s->apfLevel()},
        {QStringLiteral("externalReceiveReplacement"),
                                     s->externalReceiveReplacementActive()},
        {QStringLiteral("squelch"),    s->squelchOn()},
        {QStringLiteral("squelchLevel"), s->squelchLevel()},
        {QStringLiteral("automaticSquelch"), s->automaticSquelch()},
        {QStringLiteral("automaticSquelchMarginDb"), s->automaticSquelchMarginDb()},
        {QStringLiteral("receiveSquelch"), s->receiveSquelchOn()},
        {QStringLiteral("receiveSquelchLevel"), s->receiveSquelchLevel()},
        {QStringLiteral("flexSquelch"), s->flexSquelchOn()},
        {QStringLiteral("flexSquelchLevel"), s->flexSquelchLevel()},
        {QStringLiteral("agcMode"),    s->agcMode()},
        {QStringLiteral("agcThreshold"), s->agcThreshold()},
        {QStringLiteral("agcThresholdMode"), s->agcThresholdMode()
            ? QJsonValue(*s->agcThresholdMode() == AgcThresholdMode::Automatic
                ? QStringLiteral("auto") : QStringLiteral("manual"))
            : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("automaticAgcThresholdActiveOrPending"),
            s->automaticAgcThresholdActiveOrPending()},
        // FM / repeater duplex — readable so an automated FM session can assert
        // the repeater setup it just applied, not just fire and hope.
        {QStringLiteral("fmToneMode"),  s->fmToneMode()},
        {QStringLiteral("fmToneValue"), s->fmToneValue()},
        {QStringLiteral("repeaterOffsetDir"), s->repeaterOffsetDir()},
        {QStringLiteral("fmRepeaterOffsetFreq"), s->fmRepeaterOffsetFreq()},
        // The signed one — the number that decides where the radio transmits.
        // An FM session can assert the duplex it just applied, not just that
        // the request was accepted.
        {QStringLiteral("txOffsetFreq"), s->txOffsetFreq()},
        {QStringLiteral("receiveAgcMode"), s->receiveAgcMode()},
        {QStringLiteral("receiveAgcThreshold"), s->receiveAgcThreshold()},
        {QStringLiteral("receiveAgcOffLevel"), s->receiveAgcOffLevel()},
        {QStringLiteral("flexAgcMode"), s->flexAgcMode()},
        {QStringLiteral("flexAgcThreshold"), s->flexAgcThreshold()},
        {QStringLiteral("flexAgcOffLevel"), s->flexAgcOffLevel()},
        // Adaptive RX filter (SSB) — settings plus the live AUTO/active state, so an
        // agent can drive the controls via invoke and assert the result via get slice.
        {QStringLiteral("adaptiveFilterEnabled"), s->adaptiveFilterEnabled()},
        {QStringLiteral("adaptiveMinLowCut"),     s->adaptiveMinLowCut()},
        {QStringLiteral("adaptiveMaxHighCut"),    s->adaptiveMaxHighCut()},
        {QStringLiteral("adaptiveMinSnr"),        s->adaptiveMinSnr()},
        {QStringLiteral("adaptiveResponse"),      s->adaptiveResponse()},
        {QStringLiteral("adaptiveSplatter"),      s->adaptiveSplatter()},
        {QStringLiteral("adaptiveHetReject"),     s->adaptiveHetReject()},
        {QStringLiteral("adaptiveActive"),        s->adaptiveActive()},
        {QStringLiteral("linkedTo"),              linkedTo},
    };
}

QJsonObject panSnapshot(const PanadapterModel* p, const RadioModel* radio)
{
    const quint32 ourHandle = radio ? radio->ourClientHandle() : 0;
    const QString panId = p->panId();
    return QJsonObject{
        {QStringLiteral("panId"),        panId},
        // #3977: radio-authoritative owner of this pan; assertions on
        // multi-session tests key off these two fields. Empty string (not
        // "0x") when the radio has not yet attributed the pan.
        {QStringLiteral("clientHandle"),
         p->clientHandle().isEmpty() ? QString()
                                     : QStringLiteral("0x") + p->clientHandle()},
        {QStringLiteral("ownedByUs"),    p->ownedByClient(ourHandle)},
        {QStringLiteral("centerMhz"),    p->centerMhz()},
        {QStringLiteral("bandwidthMhz"), p->bandwidthMhz()},
        {QStringLiteral("minDbm"),       p->minDbm()},
        {QStringLiteral("maxDbm"),       p->maxDbm()},
        {QStringLiteral("rxAntenna"),    p->rxAntenna()},
        {QStringLiteral("rfGain"),       p->rfGain()},
        {QStringLiteral("wide"),         p->wideActive()},
        {QStringLiteral("fps"),          p->fps()},
        {QStringLiteral("average"),      p->average()},
        {QStringLiteral("radioReportedAverage"), p->radioReportedAverage()},
        {QStringLiteral("radioReportedFps"), p->radioReportedFps()},
        {QStringLiteral("averageIsRequest"), p->averageIsRequest()},
        {QStringLiteral("fpsIsRequest"), p->fpsIsRequest()},
        {QStringLiteral("weightedAverage"), p->weightedAverage()},
        {QStringLiteral("weightedAverageKnown"), p->weightedAverageKnown()},
        // Despite the legacy getter name this is the 1..100 rate control,
        // not milliseconds. -1 means no radio publication has arrived.
        {QStringLiteral("waterfallLineDuration"), p->waterfallLineDuration()},
        {QStringLiteral("centerKnown"), p->centerKnown()},
        {QStringLiteral("wnb"), p->wnbActive()},
        {QStringLiteral("wnbLevel"), p->wnbLevel()},
        {QStringLiteral("antennas"), QJsonArray::fromStringList(p->antList())},
        {QStringLiteral("transmitInhibited"),
         radio && radio->panTransmitInhibited(panId)},
        {QStringLiteral("transmitInhibitReason"),
         radio ? radio->panTransmitInhibitReason(panId) : QString()},
    };
}

QJsonObject vfoFlagSnapshot(QWidget* vfo, RadioModel* radio)
{
    const int sliceId = vfo->property("sliceId").toInt();
    const SliceModel* slice = radio ? radio->slice(sliceId) : nullptr;
    QWidget* spectrum = spectrumForVfoWidget(vfo);
    const QString attachedPanId = panIdForSpectrumWidget(spectrum);
    const QString expectedPanId = slice ? slice->panId() : QString();

    QJsonObject flag{
        {QStringLiteral("sliceId"), sliceId},
        {QStringLiteral("expectedPanId"), expectedPanId},
        {QStringLiteral("attachedPanId"), attachedPanId},
        {QStringLiteral("attachedToExpectedPan"),
         !expectedPanId.isEmpty() && attachedPanId == expectedPanId},
        {QStringLiteral("visible"), vfo->isVisible()},
        {QStringLiteral("enabled"), vfo->isEnabled()},
        {QStringLiteral("geometry"), widgetGeometryJson(vfo)},
    };
    if (slice) {
        flag[QStringLiteral("letter")] = slice->letter();
    }
    if (spectrum) {
        flag[QStringLiteral("spectrumObjectName")] = spectrum->objectName();
        QVariantMap overlay;
        if (QMetaObject::invokeMethod(spectrum, "automationSliceOverlay", Qt::DirectConnection,
                                      Q_RETURN_ARG(QVariantMap, overlay), Q_ARG(int, sliceId))) {
            // Attached but with no overlay for the slice: no partner presented.
            flag[QStringLiteral("splitPartnerId")] = -1;
            for (auto it = overlay.cbegin(); it != overlay.cend(); ++it) {
                flag.insert(it.key(), QJsonValue::fromVariant(it.value()));
            }
        }
        const QVariant panIndex = spectrum->property("panIndex");
        if (panIndex.isValid()) {
            flag[QStringLiteral("attachedPanIndex")] = panIndex.toInt();
        }
    }
    if (!vfo->objectName().isEmpty()) {
        flag[QStringLiteral("objectName")] = vfo->objectName();
    }
    return flag;
}

// EVALUATE THE OPTIONAL ONCE. Both …IfLive() accessors read the clock INSIDE
// themselves and compare against a staleness window, so calling one twice --
// once to test it, once to dereference it -- can find it engaged and then
// disengaged, and dereferencing a disengaged optional is undefined behaviour.
//
// The window is sub-microsecond and was reasoned from the code rather than
// observed. That is precisely the kind of race that is cheaper to remove than
// to argue about, and a caller cannot be expected to know the accessor reads a
// clock. (#5499 review)
template <typename T>
static QJsonValue jsonOrNull(std::optional<T> v)
{
    return v ? QJsonValue(*v) : QJsonValue();
}

QJsonObject radioSnapshot(const RadioModel* r)
{
    // Multi-Flex slot occupancy across the radio's whole slice capacity: each
    // slot is ours / foreign (another client, e.g. a Maestro) / empty. This is
    // why an `slice add` can be refused even when we hold only one slice — the
    // capacity is radio-wide, shared across clients. (#3646)
    QJsonArray slotArr;   // not "slots" — that's a Qt macro
    const int maxSlices = r->maxSlices();
    for (int id = 0; id < maxSlices; ++id) {
        QString state = QStringLiteral("empty");
        if (r->isSlotOurs(id))         state = QStringLiteral("ours");
        else if (r->isSlotForeign(id)) state = QStringLiteral("foreign");
        QJsonObject slot{{QStringLiteral("id"), id}, {QStringLiteral("state"), state}};
        if (state == QLatin1String("foreign"))
            slot[QStringLiteral("owner")] = r->foreignSliceOwnerStation(id);
        slotArr.append(slot);
    }

    return QJsonObject{
        {QStringLiteral("name"),         r->name()},
        {QStringLiteral("model"),        r->model()},
        {QStringLiteral("version"),      r->version()},
        {QStringLiteral("serial"),       r->serial()},
        {QStringLiteral("callsign"),     r->callsign()},
        {QStringLiteral("nickname"),     r->nickname()},
        {QStringLiteral("iaruRegion"), jsonOrNull(r->iaruRegion())},
        {QStringLiteral("connected"),    r->isConnected()},
        // The third value beside the bool, NOT a replacement for it: "idle",
        // "connecting" or "connected". A caller that issued `connect ip` and
        // reads `connected: false` cannot otherwise tell a connect that is
        // working from one that is not happening (#5413 item 3).
        {QStringLiteral("connectState"), r->connectState()},
        {QStringLiteral("fullDuplex"),   r->fullDuplexEnabled()},
        {QStringLiteral("transmitting"), r->isRadioTransmitting()},
        // Live forward power (FWDPWR), null when absent or stale; freshness matches
        // `get meters`.txMetersFresh but uses FWDPWR's own timestamp. `get
        // transmit`.rfPower is the REQUESTED drive, a different quantity. (#5499)
        {QStringLiteral("txPower"), jsonOrNull(r->meterModel().fwdPowerIfLive())},
        // Null for an absent or stale sensor, as in `get meters`. Uses MeterModel's
        // cached index: `get radio` is polled every 50 ms by the TX harness, too hot to
        // serialise every meter. Both routes share kVitalsFreshMs and the declared/fed
        // predicate; automation_persist_diagnostics_test pins that they agree.
        {QStringLiteral("paTemp"),
         MeterModel::vitalIsFresh(r->meterModel().hasPaTemp(),
                                  r->meterModel().paTempAgeMs())
             ? QJsonValue(r->meterModel().paTemp()) : QJsonValue()},
        {QStringLiteral("sliceCount"),   r->slices().size()},
        {QStringLiteral("maxSlices"),    maxSlices},
        {QStringLiteral("slots"),        slotArr},
        {QStringLiteral("panCount"),     r->panadapters().size()},
    };
}

QString gpsFixStateName(GpsFixState state)
{
    switch (state) {
    case GpsFixState::ThreeD: return QStringLiteral("3D");
    case GpsFixState::TwoD: return QStringLiteral("2D");
    case GpsFixState::TimeOnly: return QStringLiteral("TIME_ONLY");
    case GpsFixState::NoFix: return QStringLiteral("NO_FIX");
    case GpsFixState::Unknown: return QStringLiteral("Unknown");
    }
    return QStringLiteral("Unknown");
}

QJsonObject gpsSnapshot(const RadioModel* r)
{
    return QJsonObject{
        {QStringLiteral("available"), r->hasGpsHardware()
             || !r->gpsStatus().isEmpty() || r->gpsFixState() != GpsFixState::Unknown},
        {QStringLiteral("status"), r->gpsStatus()},
        {QStringLiteral("fixState"), gpsFixStateName(r->gpsFixState())},
        // Backend-normalized validity and source (GpsDelta::positionValid /
        // source), so a scenario can assert "usable fix" without parsing
        // family-specific status prose.
        {QStringLiteral("positionValid"), r->gpsPositionValid()},
        {QStringLiteral("timeValid"), r->gpsTimeValid()},
        {QStringLiteral("source"), r->gpsSource()},
        {QStringLiteral("tracked"), r->gpsTracked()},
        {QStringLiteral("visible"), r->gpsVisible()},
        {QStringLiteral("grid"), r->gpsGrid()},
        {QStringLiteral("altitude"), r->gpsAltitude()},
        {QStringLiteral("latitude"), r->gpsLat()},
        {QStringLiteral("longitude"), r->gpsLon()},
        {QStringLiteral("utcTime"), r->gpsTime()},
        {QStringLiteral("utcDate"), r->gpsDate()},
        {QStringLiteral("speed"), r->gpsSpeed()},
        {QStringLiteral("course"), r->gpsTrack()},
        {QStringLiteral("frequencyError"), r->gpsFreqError()},
        {QStringLiteral("ntpServerAddress"), r->gpsNtpServerAddress()},
        // Radio-owned NTP *client* configuration (hasGpsTimeConfiguration;
        // IC-705 SET 0167-0169 and 1A 08), distinct from the Flex-hosted NTP
        // server address above.
        {QStringLiteral("ntpClientEnabled"), r->gpsNtpEnabled()},
        {QStringLiteral("ntpClientServer"), r->gpsNtpServer()},
        {QStringLiteral("gpsTimeCorrection"), r->gpsTimeCorrectionEnabled()},
        {QStringLiteral("ntpSyncStatus"), r->gpsNtpSyncStatus()},
        {QStringLiteral("referenceSetting"), r->oscSetting()},
        {QStringLiteral("referenceActual"), r->oscState()},
        {QStringLiteral("referenceLocked"), r->oscLocked()},
    };
}

// TX-chain state (TransmitModel) — RF power, mic/processor, VOX/AM/DEXP, CW, ATU
// and APD. Lets a QA scenario assert that a TX/Phone/CW applet control actually
// reached the radio model, not just the widget (#3646 QA finding 2). Read-only:
// keying state (mox/tune/transmitting) is reported but never driven from here.
QString atuStatusName(ATUStatus s)
{
    switch (s) {
    case ATUStatus::None:         return QStringLiteral("none");
    case ATUStatus::NotStarted:   return QStringLiteral("not_started");
    case ATUStatus::InProgress:   return QStringLiteral("in_progress");
    case ATUStatus::Bypass:       return QStringLiteral("bypass");
    case ATUStatus::Successful:   return QStringLiteral("successful");
    case ATUStatus::OK:           return QStringLiteral("ok");
    case ATUStatus::FailBypass:   return QStringLiteral("fail_bypass");
    case ATUStatus::Fail:         return QStringLiteral("fail");
    case ATUStatus::Aborted:      return QStringLiteral("aborted");
    case ATUStatus::ManualBypass: return QStringLiteral("manual_bypass");
    }
    return QStringLiteral("unknown");
}

QString quindarPhaseName(ClientQuindarTone::Phase phase)
{
    using Phase = ClientQuindarTone::Phase;
    switch (phase) {
    case Phase::Idle:        return QStringLiteral("idle");
    case Phase::Engaging:    return QStringLiteral("engaging");
    case Phase::Live:        return QStringLiteral("live");
    case Phase::Disengaging: return QStringLiteral("disengaging");
    }
    return QStringLiteral("unknown");
}

QJsonObject transmitSnapshot(const TransmitModel* t,
                             bool hasDownwardExpander,
                             bool hasTxFilterControls)
{
    QJsonObject snapshot{
        // power / keying (read-only)
        {QStringLiteral("rfPower"),         t->rfPower()},
        {QStringLiteral("tunePower"),       t->tunePower()},
        {QStringLiteral("tuning"),          t->isTuning()},
        {QStringLiteral("mox"),             t->isMox()},
        {QStringLiteral("transmitting"),    t->isTransmitting()},
        {QStringLiteral("maxPowerLevel"),   t->maxPowerLevel()},
        {QStringLiteral("activeProfile"),   t->activeProfile()},
        // mic / monitor / processor
        {QStringLiteral("micSelection"),    t->micSelection()},
        {QStringLiteral("micLevel"),        t->micLevel()},
        {QStringLiteral("micAcc"),          t->micAcc()},
        {QStringLiteral("micBoost"),        t->micBoost()},
        {QStringLiteral("micBias"),         t->micBias()},
        {QStringLiteral("txDelay"),         t->txDelay()},
        {QStringLiteral("accTxDelay"),      t->accTxDelay()},
        {QStringLiteral("tx1Delay"),        t->tx1Delay()},
        {QStringLiteral("tx2Delay"),        t->tx2Delay()},
        {QStringLiteral("tx3Delay"),        t->tx3Delay()},
        {QStringLiteral("speechProc"),      t->speechProcessorEnable()},
        {QStringLiteral("speechProcLevel"), t->speechProcessorLevel()},
        // The published top of that level (2 for NOR/DX/DX+): persist seeds
        // its range contract from it rather than from Flex's presets.
        {QStringLiteral("speechProcLevelMaximum"), t->speechProcessorLevelMaximum()},
        {QStringLiteral("dax"),             t->daxOn()},
        {QStringLiteral("monitor"),         t->sbMonitor()},
        {QStringLiteral("monGainSb"),       t->monGainSb()},
        {QStringLiteral("activeMicProfile"),t->activeMicProfile()},
        // VOX / AM / DEXP
        {QStringLiteral("voxEnable"),       t->voxEnable()},
        {QStringLiteral("voxLevel"),        t->voxLevel()},
        {QStringLiteral("voxDelay"),        t->voxDelay()},
        {QStringLiteral("amCarrierLevel"),  t->amCarrierLevel()},
        // CW
        {QStringLiteral("cwSpeed"),         t->cwSpeed()},
        {QStringLiteral("cwPitch"),         t->cwPitch()},
        {QStringLiteral("cwBreakIn"),       t->cwBreakIn()},
        {QStringLiteral("cwDelay"),         t->cwDelay()},
        {QStringLiteral("cwSidetone"),      t->cwSidetone()},
        {QStringLiteral("cwIambic"),        t->cwIambic()},
        {QStringLiteral("cwIambicMode"),    t->cwIambicMode()},
        {QStringLiteral("cwSwapPaddles"),   t->cwSwapPaddles()},
        {QStringLiteral("cwlEnabled"),      t->cwlEnabled()},
        {QStringLiteral("monGainCw"),       t->monGainCw()},
        {QStringLiteral("monPanCw"),        t->monPanCw()},
        // ATU / APD
        {QStringLiteral("atuEnabled"),      t->atuEnabled()},
        {QStringLiteral("atuMemories"),     t->memoriesEnabled()},
        {QStringLiteral("atuStatus"),       atuStatusName(t->atuStatus())},
        {QStringLiteral("apdEnabled"),      t->apdEnabled()},
        {QStringLiteral("showTxInWaterfall"), t->showTxInWaterfall()},
    };
    if (const ClientQuindarTone* tone = t->quindarTone()) {
        const ClientQuindarTone::Phase phase = tone->phase();
        snapshot.insert(QStringLiteral("quindarPhase"), quindarPhaseName(phase));
        snapshot.insert(QStringLiteral("quindarActive"), t->isQuindarActive());
    }
    if (hasDownwardExpander) {
        snapshot.insert(QStringLiteral("dexp"), t->dexpOn());
        snapshot.insert(QStringLiteral("dexpLevel"), t->dexpLevel());
    }
    if (hasTxFilterControls) {
        snapshot.insert(QStringLiteral("txFilterLow"), t->txFilterLow());
        snapshot.insert(QStringLiteral("txFilterHigh"), t->txFilterHigh());
    }
    // Absent until the radio reports it: firmware before v4.3 has no such key.
    if (t->havePttMicOverride()) {
        snapshot.insert(QStringLiteral("pttMicOverride"), t->pttMicOverride());
    }
    return snapshot;
}

// CWX keyer snapshot — the queue-drain watch that the #3949 fix rests on.
// `cwxEndIndex` is the radio_index of the last char in the batch we're waiting
// to drain (-1 = not tracking); `sentIndex` is the radio's live `cwx sent=`
// counter. When sentIndex reaches cwxEndIndex, queueEmpty() fires and TX is
// released. There is no widget exposing this state, so this is the only
// non-hardware-poll way to assert the fix (cf. `get dsp`).
QJsonObject cwxSnapshot(const CwxModel* c, bool active)
{
    return QJsonObject{
        {QStringLiteral("active"),      active},           // TX in flight (RadioModel::cwxActive)
        {QStringLiteral("tracking"),    c->cwxEndIndex() >= 0},
        {QStringLiteral("cwxEndIndex"), c->cwxEndIndex()}, // batch-end radio_index being watched
        {QStringLiteral("sentIndex"),   c->sentIndex()},   // live `cwx sent=` counter
        {QStringLiteral("speed"),       c->speed()},
        {QStringLiteral("speedStep"),   c->speedStep()},
        {QStringLiteral("delay"),       c->delay()},
        {QStringLiteral("qsk"),         c->qskOn()},
        {QStringLiteral("live"),        c->isLive()},
    };
}

QJsonObject audioSnapshot(const AudioEngine* audio)
{
    return QJsonObject{
        {QStringLiteral("muted"), audio->isMuted()},
        {QStringLiteral("rxStreaming"), audio->isRxStreaming()},
        {QStringLiteral("txStreaming"), audio->isTxStreaming()},
        {QStringLiteral("kiwiSdrTransmitMuted"),
            audio->kiwiSdrAudioTransmitMuted()},
        {QStringLiteral("rxBufferBytes"),
            static_cast<qint64>(audio->rxBufferBytes())},
        {QStringLiteral("rxBufferPeakBytes"),
            static_cast<qint64>(audio->rxBufferPeakBytes())},
        {QStringLiteral("rxBufferUnderrunCount"),
            static_cast<double>(audio->rxBufferUnderrunCount())},
        {QStringLiteral("rxBufferSampleRate"),
            audio->rxBufferSampleRate()},
        {QStringLiteral("receivePresentationOutputSignalEmitCount"),
            static_cast<double>(
                audio->receivePresentationOutputSignalEmitCount())},
        {QStringLiteral("receivePresentationOutputSignalSuppressedCount"),
            static_cast<double>(
                audio->receivePresentationOutputSignalSuppressedCount())},
        {QStringLiteral("opusTxPacing"),
            audio->opusTxPacingDiagnostics()},
        {QStringLiteral("endpoints"),
            audio->audioEndpointDiagnostics()},
    };
}

QJsonObject audioSnapshotOnObjectThread(AudioEngine* audio, bool* ok)
{
    *ok = false;
    if (!audio) {
        return {};
    }

    if (!audio->thread() || audio->thread() == QThread::currentThread()) {
        *ok = true;
        return audioSnapshot(audio);
    }

    QJsonObject snapshot;
    const bool invoked = QMetaObject::invokeMethod(
        audio,
        [audio, &snapshot]() {
            snapshot = audioSnapshot(audio);
        },
        Qt::BlockingQueuedConnection);
    *ok = invoked;
    return snapshot;
}

// Client-side AetherDSP NR state (#3856): the six mutually exclusive AudioEngine
// modules (NR2/NR4/MNR/DFNR/RN2/BNR). `active` names the enabled one or "none";
// `available` mirrors the compile-time gating the selector uses. Engine-owned
// fields only; the caller merges NR2/NR4 AppSettings params on the main thread.
// Runs on the AudioEngine thread (m_bnr/m_dfnr are not main-thread safe).
QJsonObject dspEngineSnapshot(const AudioEngine* a)
{
    struct Mod { const char* name; bool enabled; bool available; };
    const Mod mods[] = {
        {"NR2",  a->nr2Enabled(),  true},
        {"NR4",  a->nr4Enabled(),
#ifdef HAVE_SPECBLEACH
                                   true},
#else
                                   false},
#endif
        {"MNR",  a->mnrEnabled(),
#ifdef Q_OS_MACOS
                                   true},
#else
                                   false},
#endif
        {"DFNR", a->dfnrEnabled(),
#ifdef HAVE_DFNR
                                   true},
#else
                                   false},
#endif
        {"RN2",  a->rn2Enabled(),  true},
        {"BNR",  a->nvAfxEnabled(),
#ifdef HAVE_NVIDIA_AFX
                                   true},
#else
                                   false},
#endif
        // Always available: both trained models are compiled into the
        // vendored WDSP, so there is no library to find and no GPU to require.
        {"NNR",  a->nnrEnabled(),  true},
    };

    QJsonObject methods;
    QString active = QStringLiteral("none");
    for (const Mod& m : mods) {
        methods[QLatin1String(m.name)] =
            QJsonObject{{QStringLiteral("enabled"), m.enabled},
                        {QStringLiteral("available"), m.available}};
        if (m.enabled) active = QLatin1String(m.name);
    }

    // Engine-owned tuning (the slider params that have live engine getters).
    QJsonObject tuning;
    tuning[QStringLiteral("nr2Runtime")] = a->nr2RuntimeDiagnostics();
    tuning[QStringLiteral("mnr")] =
        QJsonObject{{QStringLiteral("strength"), a->mnrStrength()}};
    tuning[QStringLiteral("dfnr")] =
        QJsonObject{{QStringLiteral("attenLimitDb"), a->dfnrAttenLimit()}};
    // BNR is now the in-process NVIDIA AFX denoiser (#3902): no container, so
    // the old address/connected fields are gone; report the persisted intensity.
    tuning[QStringLiteral("bnr")] =
        QJsonObject{{QStringLiteral("intensity"), NvidiaBnrSettings::intensity()}};
    tuning[QStringLiteral("nnr")] =
        QJsonObject{{QStringLiteral("strength"), a->nnrStrength()},
                    {QStringLiteral("model"), a->nnrModel()},
                    {QStringLiteral("appliedSlot"), a->nnrAppliedSlot()},
                    {QStringLiteral("rxModeCw"), a->rxModeCw()},
                    {QStringLiteral("alpha"), NnrSettings::alpha()},
                    {QStringLiteral("alphaKneeDb"), NnrSettings::alphaKnee()},
                    {QStringLiteral("tauSeconds"), NnrSettings::tau()},
                    {QStringLiteral("maxGainDb"), NnrSettings::maxGain()},
                    {QStringLiteral("smoothAttackMs"), NnrSettings::smoothAttackMs()},
                    {QStringLiteral("smoothReleaseMs"), NnrSettings::smoothReleaseMs()}};

    return QJsonObject{{QStringLiteral("active"), active},
                       {QStringLiteral("methods"), methods},
                       {QStringLiteral("tuning"), tuning}};
}

QJsonObject dspSnapshotOnObjectThread(AudioEngine* audio, bool* ok)
{
    *ok = false;
    if (!audio) return {};
    if (!audio->thread() || audio->thread() == QThread::currentThread()) {
        *ok = true;
        return dspEngineSnapshot(audio);
    }
    QJsonObject snapshot;
    const bool invoked = QMetaObject::invokeMethod(
        audio,
        [audio, &snapshot]() { snapshot = dspEngineSnapshot(audio); },
        Qt::BlockingQueuedConnection);
    *ok = invoked;
    return snapshot;
}

// 8-band graphic EQ (RX + TX). Lets a scenario assert EQ-applet slider changes
// reached the model (#3646). Bands keyed by their short labels (63 … 8k).
QJsonObject equalizerSnapshot(const EqualizerModel* e)
{
    QJsonObject rx, tx;
    for (int i = 0; i < EqualizerModel::BandCount; ++i) {
        const auto band = static_cast<EqualizerModel::Band>(i);
        const QString key = EqualizerModel::bandLabel(band);
        rx[key] = e->rxBand(band);
        tx[key] = e->txBand(band);
    }
    return QJsonObject{
        {QStringLiteral("rxEnabled"), e->rxEnabled()},
        {QStringLiteral("txEnabled"), e->txEnabled()},
        {QStringLiteral("rx"), rx},
        {QStringLiteral("tx"), tx},
    };
}

// Annotate meters known to be unreliable on the connected radio, mirroring the
// curation the UI already does, so a consumer of the raw `all` table doesn't
// trust a bad reading. Today this is exactly one entry: PACURRENT on the
// FLEX-8000 series, where the declared 10 A meter range is below real PA draw so
// it clips (SMART-11281) — the GUI omits it (see MeterApplet.h), and freshness
// (age_ms) can't catch a fresh-but-clipped value. Keep this list in sync with
// the UI; it is intentionally a small explicit table, not a heuristic. (#3729)
QString unreliableMeterNote(const QString& meterName, const QString& radioModel)
{
    if (meterName == QLatin1String("PACURRENT")
        && radioModel.startsWith(QStringLiteral("FLEX-8"))) {
        return QStringLiteral("clips at the declared 10A cap on FLEX-8000 series "
                              "(SMART-11281); omitted from the UI — do not trust");
    }
    return QString();
}

// A scalar constructor default is not a meter reading. Keep support, liveness
// and units beside the value for the low-rate vitals as well as the TX meters.
//
// The budget matches FRESH_MS in tools/tx_meter_test.py, which reports the same
// rows. It applies to the LOW-RATE vitals rather than the TX meters that
// MeterModel::kTxMeterStaleMs governs: Icom polls "+13.8A" on a 1000 ms budget
// (IcomMeters.cpp), so this leaves roughly half a poll interval of slack before
// an ordinary scheduler delay reads as stale. Shorten it and a healthy radio
// starts reporting `stale` between polls.
constexpr qint64 kVitalsFreshMs = MeterModel::kVitalsFreshMs;

QJsonObject meterObservation(const QJsonArray& meters, const QString& name)
{
    QJsonObject selected;
    bool supported = false;
    // ANY flagged row, not merely the freshest one. metersSnapshot's own
    // contract says duplicate-named meters are routine ("one live, one
    // floored"), so testing `reliable` on `selected` alone let a name whose
    // flagged row was not the freshest come back `fresh` here while
    // reported_meter() — which tests every row, before it picks one — answered
    // `unreliable`. That is the bridge/harness disagreement this pair exists to
    // prevent (#5516 review).
    bool trusted = true;
    for (const QJsonValue& item : meters) {
        const QJsonObject row = item.toObject();
        if (row.value(QStringLiteral("name")).toString() != name
            || row.value(QStringLiteral("source")).toString() == QLatin1String("AMP")) {
            continue;
        }
        supported = true;
        if (row.value(QStringLiteral("reliable")) == QJsonValue(false)) {
            trusted = false;
        }
        if (selected.isEmpty() || (row.value(QStringLiteral("has_value")).toBool()
            && (!selected.value(QStringLiteral("has_value")).toBool()
                || row.value(QStringLiteral("age_ms")).toDouble()
                    < selected.value(QStringLiteral("age_ms")).toDouble()))) {
            selected = row;
        }
    }
    const qint64 age = selected.value(QStringLiteral("age_ms")).toInteger(-1);
    // A FINITE NUMBER, not merely a flag. reported_meter() validates the value
    // too, so a row carrying has_value with a NaN would have come back `fresh`
    // here and `never-fed` there -- and a NaN serialises to JSON null, so the
    // reply would have claimed a fresh reading whose value was null (#5516).
    const QJsonValue reading = selected.value(QStringLiteral("value"));
    const bool numeric = reading.isDouble() && std::isfinite(reading.toDouble());
    const bool fed = selected.value(QStringLiteral("has_value")).toBool()
        && age >= 0 && numeric;
    // A meter this snapshot annotated `reliable:false` is never a qualified reading,
    // matching reported_meter() in tools/tx_meter_test.py; `trusted` accumulates over
    // every matching row as there. `unit`/`ageMs` use "" and -1 rather than None so
    // each key keeps one type (docs/automation-bridge.md).
    const bool fresh = fed && trusted && age < kVitalsFreshMs;
    // An undefined QJsonValue is DROPPED on insert rather than stored as null,
    // so default the unit: otherwise an unsupported vital omits the key while
    // its neighbours carry it, and a client doing obs["unit"] gets a KeyError
    // on one meter and "" on the next.
    const QJsonValue unit = selected.value(QStringLiteral("unit"));
    return {{QStringLiteral("status"), !supported ? QStringLiteral("unsupported")
        : !trusted ? QStringLiteral("unreliable")
        : !fed ? QStringLiteral("never-fed")
        : fresh ? QStringLiteral("fresh") : QStringLiteral("stale")},
        {QStringLiteral("value"), fresh ? selected.value(QStringLiteral("value")) : QJsonValue()},
        {QStringLiteral("unit"), unit.isUndefined() ? QJsonValue(QString()) : unit},
        {QStringLiteral("ageMs"), age}};
}

// Every declared meter with the known-bad annotation applied, shared by
// metersSnapshot and radioSnapshot so both qualify against the same rows.
QJsonArray annotatedMeters(const MeterModel& m, const QString& radioModel)
{
    QJsonArray all = m.allMeters();
    for (int i = 0; i < all.size(); ++i) {
        QJsonObject meter = all[i].toObject();
        const QString note = unreliableMeterNote(meter.value(QStringLiteral("name")).toString(),
                                                 radioModel);
        if (!note.isEmpty()) {
            meter[QStringLiteral("reliable")] = false;
            meter[QStringLiteral("note")]     = note;
            all[i] = meter;
        }
    }
    return all;
}

// Live meter readout. Flat fields are the headline TX meters with age (ms, -1 if
// never) so stale values can be rejected; PACURRENT arrives only ~1 s into TX.
// `all` carries every meter with index/source_index/age_ms (duplicate names are
// distinguishable) and `reliable:false`+`note` on known-bad meters. (#3646, #3729)
QJsonObject metersSnapshot(MeterModel* m, const QString& radioModel)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    auto age = [now](qint64 ts) -> qint64 { return ts > 0 ? now - ts : -1; };

    const QJsonArray all = annotatedMeters(*m, radioModel);

    const QJsonObject temperature = meterObservation(all, QStringLiteral("PATEMP"));
    const QJsonObject voltage = meterObservation(all, QStringLiteral("+13.8A"));
    return QJsonObject{
        {QStringLiteral("temperature"), temperature},
        {QStringLiteral("voltage"), voltage},
        {QStringLiteral("fwdPower"),        m->fwdPower()},           // Display watts, direct at slow cadence
        {QStringLiteral("fwdPowerInstant"), m->fwdPowerInstant()},    // Watts (peak)
        {QStringLiteral("fwdPowerAgeMs"),   age(m->fwdPowerUpdatedAtMs())},
        {QStringLiteral("reflectedPower"),  m->reflectedPower()},
        {QStringLiteral("reflectedPowerAgeMs"),
         age(m->reflectedPowerUpdatedAtMs())},
        {QStringLiteral("reflectedPowerMeasured"),
         m->hasRecentReflectedPower(500)},
        // Null rather than a stale ratio, matching SWR in `all` (#4533); swrAgeMs says
        // why. swrIfLive() is evaluated once: it reads the clock internally.
        {QStringLiteral("swr"), jsonOrNull(m->swrIfLive())},
        {QStringLiteral("swrAgeMs"),        age(m->swrUpdatedAtMs())},
        {QStringLiteral("paTemp"),          temperature.value(QStringLiteral("value"))},
        {QStringLiteral("supplyVolts"),     voltage.value(QStringLiteral("value"))},
        {QStringLiteral("alc"), QJsonObject{
            {QStringLiteral("value"), m->alcUpdatedAtMs() > 0 ? QJsonValue(m->alcValue()) : QJsonValue()},
            {QStringLiteral("unit"), m->alcUnit()},
            {QStringLiteral("ageMs"), age(m->alcUpdatedAtMs())}}},
        {QStringLiteral("swAlc"), m->swAlc()}, // Legacy normalized TCI value; see alc for physical units
        {QStringLiteral("hwAlc"),           m->hwAlc()},              // dBFS external HW-ALC
        {QStringLiteral("micPeak"),         m->micPeak()},            // dBFS
        {QStringLiteral("micLevel"),        m->micLevel()},           // dBFS
        {QStringLiteral("compPeak"),        m->compPeak()},           // dB compression (peak)
        {QStringLiteral("compLevel"),       m->compLevel()},          // dB compression
        {QStringLiteral("hasCompression"),  m->hasCompressionMeterValue()},
        // Null rather than a fabricated floor, for the same reason and under the
        // same rule as swr above (#4533). MeterModel::m_sLevel was written in
        // exactly one place — clear(), to -130.0f — so this field answered
        // -130 dBm for 1304 consecutive samples while the SLC:LEVEL row in
        // `all`, the same quantity in the same reply, moved around a median of
        // -83.9. sLevelIfLive() declines when more than one receiver declares a
        // LEVEL meter, because then the scalar has no single answer and `all`
        // is where a client names the receiver it means. (#5499 item 2)
        {QStringLiteral("sLevel"), jsonOrNull(m->sLevelIfLive())},           // dBm
        // Same constant the SWR gate uses, so "the TX meters are fresh" and "the
        // SWR is live" cannot drift apart as two different literals.
        {QStringLiteral("txMetersFresh"),
         m->hasRecentTxMeters(MeterModel::kTxMeterStaleMs)},
        {QStringLiteral("txMetersAgeMs"),   age(m->txMetersUpdatedAtMs())},
        {QStringLiteral("all"),             all},                     // every meter + age_ms + reliability
    };
}

} // namespace

int AutomationServer::sliceLinkPeerOf(const SliceModel* s) const
{
    return (m_sliceLinkPeerQuery && s) ? m_sliceLinkPeerQuery(s->sliceId()) : -1;
}

AutomationServer::AutomationServer(QObject* parent)
    : QObject(parent), m_activityTimer(new QTimer(this))
{
    m_activityTimer->setSingleShot(true);
    m_activityTimer->setTimerType(Qt::PreciseTimer);
    m_activityTimer->setInterval(std::chrono::minutes(5));
    connect(m_activityTimer, &QTimer::timeout, this, &AutomationServer::clearAgentActivity);
}

void AutomationServer::clearAgentActivity()
{
    m_activityTimer->stop();
    m_activityOwner.clear();
    if (!m_activityText.isEmpty()) {
        m_activityText.clear();
        emit agentActivityChanged({}, {});
    }
}

QJsonObject AutomationServer::setAgentActivity(QLocalSocket* socket, const QString& text)
{
    if (!socket)
        return err(QStringLiteral("activity requires a live connection"));
    if (m_activityOwner && m_activityOwner != socket)
        return err(QStringLiteral("busy"));
    if (text.isEmpty()) {
        clearAgentActivity();
    } else {
        // Whitespace controls become spaces first; the remaining control and format
        // characters (bidi controls, zero-width marks) are then stripped.
        static const QRegularExpression controls(QStringLiteral(
            R"([\p{Cc}\p{Cf}])"));
        QString cleaned = text.simplified();
        std::u32string points = cleaned.remove(controls).simplified().toStdU32String();
        if (points.empty())
            return err(QStringLiteral("activity must contain display text; send an empty string to release"));
        constexpr std::size_t maxActivityCharacters = 64;
        if (points.size() > maxActivityCharacters)
            points.resize(maxActivityCharacters);
        const QString line = QString::fromStdU32String(points);
        m_activityOwner = socket;
        m_activityTimer->start();
        if (m_activityText != line) {
            m_activityText = line;
            emit agentActivityChanged(line, m_agentStation);
        }
    }
    QJsonObject reply{{QStringLiteral("ok"), true}, {QStringLiteral("active"), !text.isEmpty()}};
    if (!text.isEmpty())
        reply.insert(QStringLiteral("expiresInMs"), m_activityTimer->remainingTime());
    return reply;
}

AutomationServer::~AutomationServer()
{
    stop();
    delete m_memoryAutomation.data();
#ifdef HAVE_WEBSOCKETS
    // The QWebSockets are parented to this and Qt reaps them, but the
    // TciSimClient structs that own their bookkeeping are raw and are otherwise
    // only freed on the `tci stop` path — so any simulator still running at
    // shutdown leaks one. Harmless at process exit in the app; not harmless in
    // tests, which run this class under ASAN.
    qDeleteAll(m_tciSims);
    m_tciSims.clear();
#endif
}

bool AutomationServer::start(const QString& serverName)
{
    if (m_server)
        return true;

    m_serverName = serverName;
    m_server = new QLocalServer(this);

    // Restrict the socket to the owning user (0600 / per-user pipe ACL). The
    // endpoint can key TX and its path is advertised in a shared-temp discovery
    // file, so another local user must not be able to connect and drive the GUI.
    m_server->setSocketOptions(QLocalServer::UserAccessOption);

    // Clear any stale socket left by a crashed run so we can rebind.
    QLocalServer::removeServer(serverName);

    if (!m_server->listen(serverName)) {
        qCWarning(lcAutomation) << "failed to listen on" << serverName << ':'
                                << m_server->errorString();
        delete m_server;
        m_server = nullptr;
        return false;
    }

    connect(m_server, &QLocalServer::newConnection,
            this, &AutomationServer::onNewConnection);

    // Discovery info, both best-effort: (1) a per-pid {pid,socket,label} file in a
    // discovery directory so concurrent instances can be enumerated, each removing
    // only its own entry (#3646); (2) the legacy single file, removed on stop only
    // if it still names our pid.
    m_label = qEnvironmentVariable("AETHER_AUTOMATION_LABEL");
    const QString tmp = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    QJsonObject disc;
    disc[QStringLiteral("socket")]  = fullServerName();
    disc[QStringLiteral("name")]    = serverName;
    disc[QStringLiteral("pid")]     = static_cast<qint64>(QCoreApplication::applicationPid());
    disc[QStringLiteral("version")] = QCoreApplication::applicationVersion();
    if (!m_label.isEmpty())
        disc[QStringLiteral("label")] = m_label;
    disc[QStringLiteral("startedAt")] = QDateTime::currentMSecsSinceEpoch();
    const QByteArray discJson = QJsonDocument(disc).toJson(QJsonDocument::Compact);

    m_discoveryDir = QDir(tmp).filePath(QStringLiteral("aethersdr-automation"));
    if (QDir().mkpath(m_discoveryDir)) {
        m_discoveryEntry = QDir(m_discoveryDir)
                               .filePath(QString::number(QCoreApplication::applicationPid())
                                         + QStringLiteral(".json"));
        QFile ef(m_discoveryEntry);
        if (ef.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            ef.write(discJson);
            ef.close();
        } else {
            m_discoveryEntry.clear();
        }
    }

    m_discoveryFile = QDir(tmp).filePath(QStringLiteral("aethersdr-automation.json"));
    QFile df(m_discoveryFile);
    if (df.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        df.write(discJson);
        df.close();
    } else {
        m_discoveryFile.clear();
    }

    // TX safety rails (#3646): the watchdog force-unkeys the radio if an
    // automation-originated transmission stays keyed past a limit.
    // Read the key-time / power-ceiling limits UNCONDITIONALLY so they also
    // apply when TX is enabled later via the GUI toggle (setTxAllowed) — they
    // are watchdog policy, not an env-only feature. Permission starts the poll
    // timer; only an accepted TX-capable bridge action claims a transmission.
    if (qEnvironmentVariableIsSet("AETHER_AUTOMATION_TX_MAX_MS"))
        m_txMaxKeyMs = qEnvironmentVariableIntValue("AETHER_AUTOMATION_TX_MAX_MS");
    if (qEnvironmentVariableIsSet("AETHER_AUTOMATION_TX_MAX_POWER"))
        m_txMaxPower = qEnvironmentVariableIntValue("AETHER_AUTOMATION_TX_MAX_POWER");
    m_txAllowed = qEnvironmentVariableIsSet("AETHER_AUTOMATION_ALLOW_TX");
    if (m_txAllowed) {
        m_txWatchdog = new QTimer(this);
        m_txWatchdog->setInterval(500);
        connect(m_txWatchdog, &QTimer::timeout, this, &AutomationServer::onTxWatchdog);
        m_txWatchdog->start();
        qCInfo(lcAutomation).noquote()
            << "TX automation ENABLED — watchdog max key" << m_txMaxKeyMs << "ms,"
            << "power ceiling" << (m_txMaxPower < 0 ? QStringLiteral("none")
                                                    : QString::number(m_txMaxPower));
    }

    // Observability suite (#3646): start the monotonic clock, tap the log
    // funnel into a ring buffer, and arm the (idle) drain timer used by
    // `log subscribe`. The tap runs on arbitrary logging threads, so it only
    // touches the mutex-guarded ring — never a socket.
    m_monoClock.start();
    m_logTapId = LogManager::instance().addTap(
        [this](QtMsgType type, const QString& cat, const QString& msg) {
            QMutexLocker lk(&m_logMutex);
            LogEvent e;
            e.seq    = ++m_logSeq;
            e.monoUs = m_monoClock.nsecsElapsed() / 1000;
            e.wall   = QTime::currentTime().toString(QStringLiteral("HH:mm:ss.zzz"));
            e.type   = static_cast<int>(type);
            e.cat    = cat;
            e.msg    = msg;
            // If doMark armed a capture sink on this thread, this is the MARK's
            // own tap call (#3756) — publish the seq/mono we just assigned so the
            // caller bracket can't be skewed by a concurrent push afterward.
            if (g_markSink) {
                g_markSink->seq    = e.seq;
                g_markSink->monoUs = e.monoUs;
                g_markSink->set    = true;
            }
            m_logRing.push_back(std::move(e));
            while (m_logRing.size() > static_cast<size_t>(kLogRingMax))
                m_logRing.pop_front();
        });
    m_logDrain = new QTimer(this);
    m_logDrain->setInterval(50);
    connect(m_logDrain, &QTimer::timeout, this, &AutomationServer::onLogDrain);

    // Agent station identity (#3646): announce the agent's name to other
    // MultiFlex clients. Apply now if already connected; on every (re)connect —
    // which re-runs the handshake's own `client station <user>` send — re-apply
    // shortly after so the agent name is what sticks.
    m_agentStation = AppSettings::instance().automationAgentName();
    if (m_agentStation.isEmpty()) {
        m_agentStation = qEnvironmentVariableIsSet("AETHER_AUTOMATION_STATION")
                             ? qEnvironmentVariable("AETHER_AUTOMATION_STATION")
                             : QStringLiteral("Automation");
    }
    if (m_radioModel) {
        m_stationConnection = connect(m_radioModel, &RadioModel::connectionStateChanged, this,
                &AutomationServer::onStationConnectionState);
        if (m_radioModel->isConnected())
            applyAgentStation(m_agentStation);
    }

    qCInfo(lcAutomation).noquote()
        << "automation bridge listening on" << fullServerName()
        << QStringLiteral("(verbs: %1)").arg(verbNamesJoined())
        << QStringLiteral("(get models: %1)")
               .arg(getModelNamesJoined(QStringLiteral(", ")));
    return true;
}

void AutomationServer::stop()
{
#ifdef HAVE_WEBSOCKETS
    clearTciMonitor();
#endif
    if (m_memoryAutomation) { m_memoryAutomation->cancelPending(); }
    clearAgentActivity();
    ++m_stationScheduleRevision;
    disconnect(m_stationConnection);
    const QPointer<AutomationServer> self(this);
    forceUnkey("automation bridge stopping");
    if (!self) {
        return;
    }
    if (m_meterWindowActive) {
        sampleMeterWindow();
        m_meterWindowActive = false;
        m_meterWindowTimer->stop();
        disconnect(m_meterWindowSamples);
    }
    if (!m_server)
        return;

    // A phaseful gesture owns a synthetic left-button press. Release it before
    // clients/widgets are torn down so a slider never remains logically down
    // after the bridge stops.
    cancelGesture(nullptr, QStringLiteral("automation bridge stopping"));

    // Restore the user's real station name so live MultiFlex peers stop seeing
    // the agent name immediately (don't wait for the disconnect to drop it).
    restoreStation();
    if (m_txWatchdog) {
        m_txWatchdog->stop();
        m_txWatchdog->deleteLater();
        m_txWatchdog = nullptr;
    }
    // Detach the log tap before teardown so no logging thread can touch us.
    if (m_logTapId >= 0) {
        LogManager::instance().removeTap(m_logTapId);
        m_logTapId = -1;
    }
    if (m_logDrain) {
        m_logDrain->stop();
        m_logDrain->deleteLater();
        m_logDrain = nullptr;
    }
    if (m_memoryTimer) {
        m_memoryTimer->stop();
    }
    m_memorySeries.clear();
    m_memoryClock.invalidate();
    m_memoryLastSampleMs = -1;
    m_logSubscribers.clear();
    for (const std::shared_ptr<ConnectWait>& wait : m_connectWaits) {
        if (!wait) {
            continue;
        }
        if (wait->timer) {
            wait->timer->stop();
            wait->timer->deleteLater();
            wait->timer = nullptr;
        }
        QObject::disconnect(wait->connection);
        wait->complete = true;
    }
    m_connectWaits.clear();

    for (auto it = m_buffers.constBegin(); it != m_buffers.constEnd(); ++it)
        it.key()->deleteLater();
    m_buffers.clear();

    m_server->close();
    m_server->deleteLater();
    m_server = nullptr;

    // Our own per-pid entry is always ours to remove.
    if (!m_discoveryEntry.isEmpty()) {
        QFile::remove(m_discoveryEntry);
        m_discoveryEntry.clear();
    }
    // The legacy shared pointer: remove it only if it still points at US, so an
    // exiting sibling can't blind a still-running instance that owns it now.
    if (!m_discoveryFile.isEmpty()) {
        QFile lf(m_discoveryFile);
        if (lf.open(QIODevice::ReadOnly)) {
            const QJsonObject o = QJsonDocument::fromJson(lf.readAll()).object();
            lf.close();
            if (o.value(QStringLiteral("pid")).toVariant().toLongLong()
                == QCoreApplication::applicationPid())
                QFile::remove(m_discoveryFile);
        }
        m_discoveryFile.clear();
    }
}

void AutomationServer::setAuthToken(const QString& token)
{
    if (m_authToken != token) {
#ifdef HAVE_WEBSOCKETS
        clearTciMonitor();
#endif
        m_authToken = token;
        if (m_memoryAutomation) { m_memoryAutomation->cancelPending(); }
        const QPointer<AutomationServer> self(this);
        forceUnkey("automation authorization rotated");
        if (self)
            clearAgentActivity();
    }
}

void AutomationServer::setReadOnly(bool readOnly)
{
    if (m_readOnly != readOnly) {
        m_readOnly = readOnly;
#ifdef HAVE_WEBSOCKETS
        if (readOnly) {
            clearTciMonitor();
        }
#endif
        if (readOnly && m_memoryAutomation) { m_memoryAutomation->cancelPending(); }
        const QPointer<AutomationServer> self(this);
        forceUnkey("automation observe-only permission changed");
        if (self)
            clearAgentActivity();
    }
}

void AutomationServer::setTxAllowed(bool allowed)
{
    if (m_txAllowed == allowed)
        return;  // idempotent
    m_txAllowed = allowed;
    const QPointer<AutomationServer> self(this);
    forceUnkey("TX automation permission changed");
    if (!self || m_txAllowed != allowed) {
        return;
    }
    if (allowed) {
        // Start the force-unkey poller (mirrors the start()-time setup). The
        // TX_MAX_MS / TX_MAX_POWER limits are read unconditionally in start(),
        // so the same key-time and power-ceiling policy applies on this GUI
        // path as on the env path. Enabling permission does not claim TX.
        if (!m_txWatchdog) {
            m_txWatchdog = new QTimer(this);
            m_txWatchdog->setInterval(500);
            connect(m_txWatchdog, &QTimer::timeout, this, &AutomationServer::onTxWatchdog);
            m_txWatchdog->start();
        }
        qCInfo(lcAutomation).noquote()
            << "TX automation ENABLED by operator — watchdog max key"
            << m_txMaxKeyMs << "ms, power ceiling"
            << (m_txMaxPower < 0 ? QStringLiteral("none") : QString::number(m_txMaxPower));
    } else {
        // Disabling terminates a bridge-owned transmission, but leaves any
        // unrelated local/DAX/TCI transmission alone.
        if (m_txWatchdog) {
            m_txWatchdog->stop();
            m_txWatchdog->deleteLater();
            m_txWatchdog = nullptr;
        }
        qCInfo(lcAutomation).noquote() << "TX automation DISABLED by operator";
    }
}

bool AutomationServer::isRunning() const
{
    return m_server && m_server->isListening();
}

QString AutomationServer::fullServerName() const
{
    return m_server ? m_server->fullServerName() : QString();
}

void AutomationServer::onNewConnection()
{
    while (m_server && m_server->hasPendingConnections()) {
        QLocalSocket* sock = m_server->nextPendingConnection();
        m_buffers.insert(sock, QByteArray());
        connect(sock, &QLocalSocket::readyRead,
                this, &AutomationServer::onReadyRead);
        connect(sock, &QLocalSocket::disconnected,
                this, &AutomationServer::onDisconnected);
        qCDebug(lcAutomation) << "client connected;" << m_buffers.size() << "active";
    }
}

void AutomationServer::onReadyRead()
{
    QPointer<QLocalSocket> sock = qobject_cast<QLocalSocket*>(sender());
    if (!sock) {
        return;
    }

    QLocalSocket* socket = sock.data();
    QHash<QLocalSocket*, QByteArray>::iterator it = m_buffers.find(socket);
    if (it == m_buffers.end()) {
        return;
    }
    it.value().append(socket->readAll());

    while (sock) {
        QByteArray line;
        {
            socket = sock.data();
            if (!socket) {
                return;
            }

            it = m_buffers.find(socket);
            if (it == m_buffers.end()) {
                return;
            }

            QByteArray& buf = it.value();
            const int nl = buf.indexOf('\n');
            if (nl < 0) {
                break;
            }
            line = buf.left(nl);
            buf.remove(0, nl + 1);
        }
        if (line.trimmed().isEmpty()) {
            continue;
        }
        const QJsonObject resp = handleLine(line, sock);
        socket = sock.data();
        if (!socket || m_buffers.find(socket) == m_buffers.end()
            || socket->state() == QLocalSocket::UnconnectedState) {
            qCDebug(lcAutomation)
                << "dropping automation response because client disconnected during request";
            return;
        }

        if (isDeferredResponse(resp)) {
            continue;
        }

        if (!writeJsonResponse(socket, resp)) {
            return;
        }
    }
}

void AutomationServer::onDisconnected()
{
    auto* sock = qobject_cast<QLocalSocket*>(sender());
    if (!sock)
        return;
    if (sock == m_activityOwner)
        clearAgentActivity();
    cancelGesture(sock, QStringLiteral("gesture owner disconnected"));
    m_buffers.remove(sock);
    if (m_logSubscribers.remove(sock) && m_logSubscribers.isEmpty() && m_logDrain)
        m_logDrain->stop();
    const auto newEnd = std::remove_if(
        m_connectWaits.begin(), m_connectWaits.end(),
        [sock](const std::shared_ptr<ConnectWait>& wait) {
            if (!wait || wait->socket != sock) {
                return false;
            }
            if (wait->timer) {
                wait->timer->stop();
                wait->timer->deleteLater();
            }
            QObject::disconnect(wait->connection);
            wait->complete = true;
            return true;
        });
    m_connectWaits.erase(newEnd, m_connectWaits.end());
    sock->deleteLater();
    qCDebug(lcAutomation) << "client disconnected;" << m_buffers.size() << "active";
}

// ── Verb registry (#4174) ────────────────────────────────────────────────────
// One self-contained entry per bridge verb: canonical name, aliases, a
// one-line help summary (surfaced by the `verbs` verb), a bare-line positional
// parser, and the dispatcher. The startup banner and the "unknown command"
// error are DERIVED from this table — never hand-list verbs anywhere else.
// Adding a verb is adding one entry here (plus its doVerb body); nothing else
// to keep in sync. JSON requests normally bypass the parsers (fields map 1:1
// onto VerbArgs in handleLine); the optional `args` field explicitly asks the
// registry to parse the same positional arguments as a bare request.

struct AutomationServer::VerbArgs {
    QJsonObject params;
    QString target, path, action, value, model, selector, property;
    QString id, title, detail, tone;
    QString token;                       // shared-secret auth (#3646); JSON `token` field
    int timeoutMs{0};
};

struct AutomationServer::VerbSpec {
    QString name;                                   // canonical spelling
    QStringList aliases;                            // exact-match synonyms
    QString help;                                   // one-line positional summary
    // Fill VerbArgs from the space-split bare line; a non-empty return rejects
    // the request (e.g. `tooltip <t> hide <extras>`).
    std::function<QJsonObject(const QList<QByteArray>&, VerbArgs&)> parse;
    std::function<QJsonObject(AutomationServer&, VerbArgs&, QLocalSocket*)> dispatch;
};

namespace {

// Requests that are pure introspection — allowed even in observe-only mode
// (#4188 area 6). Some diagnostic verbs mix read and write actions, so the
// action must be checked as well as the canonical verb name. Everything else
// (drive/connect/capture/keying) is refused when m_readOnly is set.
bool isReadOnlyRequest(const QString& name, const QString& action,
                       const QString& value = {})
{
    if (name == QLatin1String("net")) {
        return action == QLatin1String("list") || action == QLatin1String("get")
            || action == QLatin1String("open");
    }
    static const QSet<QString> kSafe = {
        QStringLiteral("ping"),     QStringLiteral("verbs"),
        QStringLiteral("whoami"),   QStringLiteral("dumpTree"),
        QStringLiteral("grab"),     QStringLiteral("get"),
        QStringLiteral("text"),
        QStringLiteral("floors"),   QStringLiteral("hitTest"),
        // Reads backend telemetry; keys nothing and sets nothing.
        QStringLiteral("health"),   QStringLiteral("devices"),
        // Reads one item-view cell's roles and selection state; scrolls
        // nothing. The `tooltip ... cell` form stays outside: it scrolls the
        // view and raises a tip.
        QStringLiteral("cell"),
        // Reads a meter's published state; moves nothing.
        QStringLiteral("gauge"), QStringLiteral("gauges"),
    };
    if (kSafe.contains(name)) {
        return true;
    }

    if (name == QLatin1String("memory")) {
        return action == QLatin1String("list") || action == QLatin1String("get");
    }
    const QString normalizedAction = action.trimmed().toLower();
    if (name == QLatin1String("lab")) {
        // Stop remains available in observe-only mode to cancel analyzer RF.
        return normalizedAction.isEmpty() || normalizedAction == QLatin1String("status")
            || normalizedAction == QLatin1String("devices") || normalizedAction == QLatin1String("stop");
    }
    if (name == QLatin1String("connect") && normalizedAction == QLatin1String("profiles")) {
        return true;
    }
    // The probe constructs only an isolated TransmitModel and touches no session.
    if (name == QLatin1String("interlock") && action == QLatin1String("probe")) {
        return true;
    }
    if (name == QLatin1String("radiocert") && normalizedAction == QLatin1String("persist")) {
        return true;  // snapshot only; the external supervisor owns transitions
    }
    if (name == QLatin1String("log")) {
        static const QSet<QString> kSafeLogActions = {
            QString(), QStringLiteral("categories"), QStringLiteral("get"),
            QStringLiteral("tail"), QStringLiteral("subscribe"),
            QStringLiteral("unsubscribe"),
        };
        return kSafeLogActions.contains(normalizedAction);
    }
    if (name == QLatin1String("streams")) {
        static const QSet<QString> kSafeStreamActions = {
            QString(), QStringLiteral("radio"), QStringLiteral("inventory"),
        };
        return kSafeStreamActions.contains(normalizedAction);
    }
    if (name == QLatin1String("applet")) {
        return normalizedAction == QLatin1String("state");  // snapshot only
    }
    if (name == QLatin1String("gesture")) {
        return normalizedAction == QLatin1String("status");
    }
    if (name == QLatin1String("daxTx")) {
        return normalizedAction == QLatin1String("status");
    }
    // `modem`/`link` mix introspection with actions that key the radio
    // (link connect transmits a SABM), so only the status reads are safe here.
    if (name == QLatin1String("modem") || name == QLatin1String("link")) {
        if (normalizedAction.isEmpty() || normalizedAction == QLatin1String("status"))
            return true;
        // `modem digi` / `modem digi status` is introspection; `modem digi on`
        // and `modem digi beacon` key the radio and stay gated.
        if (name == QLatin1String("modem")
            && normalizedAction == QLatin1String("digi")) {
            const QString v = value.trimmed().toLower();
            return v.isEmpty() || v == QLatin1String("status");
        }
        return false;
    }
    if (name == QLatin1String("tci")) {
        return normalizedAction == QLatin1String("status")
            || normalizedAction == QLatin1String("routes");
    }
    if (name == QLatin1String("civ")) {
        return normalizedAction == QLatin1String("trace")
            || normalizedAction == QLatin1String("profile")
            || normalizedAction == QLatin1String("session")
            || normalizedAction == QLatin1String("scheduler");
    }
    return false;
}

QString vtok(const QList<QByteArray>& p, int i)
{
    return QString::fromUtf8(p.value(i));
}

QString vjoin(const QList<QByteArray>& p, int from)
{
    QStringList rest;
    for (int i = from; i < p.size(); ++i)
        rest << vtok(p, i);
    return rest.join(QLatin1Char(' '));
}

// Canonical model names handled by doGet(). Kept as a list so the startup
// banner, missing-model error and unknown-model error cannot drift apart.
const QStringList& getModelNames()
{
    static const QStringList kModels{
        QStringLiteral("audio"),        QStringLiteral("dsp"),
        QStringLiteral("hostnb"),       QStringLiteral("clients"),
        QStringLiteral("dax"),          QStringLiteral("waveforms"),
        QStringLiteral("repaintstats"), QStringLiteral("eqstats"),
        QStringLiteral("renderstats"),  QStringLiteral("panstats"),
        QStringLiteral("display"),      QStringLiteral("tracedebug"),
        QStringLiteral("rhi"),          QStringLiteral("wavestats"),
        QStringLiteral("sync"),         QStringLiteral("kiwi"),
        QStringLiteral("txtimer"),      QStringLiteral("serial"),
        QStringLiteral("titlebar"),     QStringLiteral("clock"),
        QStringLiteral("radio"),        QStringLiteral("gps"),
        QStringLiteral("daxtx"),        QStringLiteral("ntp"),
        QStringLiteral("transmit"),     QStringLiteral("cwx"),
        QStringLiteral("equalizer"),    QStringLiteral("meters"),
        QStringLiteral("slices"),       QStringLiteral("pans"),
        QStringLiteral("flags"),        QStringLiteral("slice"),
        QStringLiteral("pan"),
    };
    return kModels;
}

} // namespace

const std::vector<AutomationServer::VerbSpec>& AutomationServer::verbRegistry()
{
    static const std::vector<VerbSpec> kVerbs = [] {
        using A = VerbArgs;

        // ── Shared bare-line parse shapes ───────────────────────────────────
        // Most verbs fit one of these; bespoke parsers live inline in their
        // entry. Local lambdas (not free functions) because VerbArgs is a
        // private nested type.
        auto parseNothing = [](const QList<QByteArray>&, A&) -> QJsonObject {
            return {};
        };
        // Historical default for verbs with no dedicated parse arm ("whoami
        // and friends"): target = tok(1), path = tok(2).
        auto parseTargetPath = [](const QList<QByteArray>& p, A& a) -> QJsonObject {
            a.target = vtok(p, 1);
            a.path = vtok(p, 2);
            return {};
        };
        auto parseTargetOnly = [](const QList<QByteArray>& p, A& a) -> QJsonObject {
            a.target = vtok(p, 1);
            return {};
        };
        auto parseTargetXY = [](const QList<QByteArray>& p, A& a) -> QJsonObject {
            a.target = vtok(p, 1);
            a.value = vtok(p, 2) + QLatin1Char(' ') + vtok(p, 3);
            return {};
        };
        auto parseTargetRest = [](const QList<QByteArray>& p, A& a) -> QJsonObject {
            a.target = vtok(p, 1);
            a.value = vjoin(p, 2);
            return {};
        };
        auto parseActionOnly = [](const QList<QByteArray>& p, A& a) -> QJsonObject {
            a.action = vtok(p, 1);
            return {};
        };
        auto parseActionValue = [](const QList<QByteArray>& p, A& a) -> QJsonObject {
            a.action = vtok(p, 1);
            a.value = vtok(p, 2);
            return {};
        };
        // Like parseActionValue, but REFUSES a trailing operand instead of
        // dropping it. parseActionValue keeps p[2] and discards everything
        // after, so `transmit rfpower 30 90` set the drive to 30 and answered
        // ok — the tail vanished before any handler could object to it, which
        // is why this has to be enforced in the parser and not downstream.
        auto parseActionValueExact = [](const QList<QByteArray>& p,
                                        A& a) -> QJsonObject {
            if (p.size() > 3) {
                return err(QString::fromUtf8(p.value(0))
                           + QStringLiteral(" takes exactly one value; got ")
                           + QString::number(p.size() - 2)
                           + QStringLiteral(" ('")
                           + QString::fromUtf8(p.value(3))
                           + QStringLiteral("' is unexpected)"));
            }
            a.action = vtok(p, 1);
            a.value = vtok(p, 2);
            return {};
        };
        auto parseActionRest = [](const QList<QByteArray>& p, A& a) -> QJsonObject {
            a.action = vtok(p, 1);
            a.value = vjoin(p, 2);
            return {};
        };
        auto parseValueOnly = [](const QList<QByteArray>& p, A& a) -> QJsonObject {
            a.value = vtok(p, 1);
            return {};
        };
        auto parseValueId = [](const QList<QByteArray>& p, A& a) -> QJsonObject {
            a.value = vtok(p, 1);
            a.id = vtok(p, 2);
            return {};
        };
        auto parseValueRest = [](const QList<QByteArray>& p, A& a) -> QJsonObject {
            a.value = vjoin(p, 1);
            return {};
        };

        std::vector<VerbSpec> v;
        auto add = [&v](QString name, QStringList aliases, QString help,
                        std::function<QJsonObject(const QList<QByteArray>&, A&)> parse,
                        std::function<QJsonObject(AutomationServer&, A&, QLocalSocket*)>
                            dispatch) {
            v.push_back({std::move(name), std::move(aliases), std::move(help),
                         std::move(parse), std::move(dispatch)});
        };

        add("agentActivity", {}, "Report operator-visible activity on a held connection (JSON text, empty to release)",
            parseNothing,
            [](AutomationServer& self, A& args, QLocalSocket* sock) {
                return self.setAgentActivity(sock, args.value);
            });

        add("ping", {}, "liveness check → app + version + build identity + whether a token is required",
            parseNothing,
            [](AutomationServer& self, A&, QLocalSocket*) {
                // `version` alone cannot tell two builds apart: main and a
                // branch carrying unmerged changes both answer the same
                // release string. `build` is captured at build time (#5804),
                // so a harness can check which binary it is talking to.
                const QJsonObject build = AutomationServer::buildIdentityJson(
                    QStringLiteral(AETHER_BUILD_DESCRIBE), QStringLiteral(AETHER_BUILD_SHA),
                    QStringLiteral(AETHER_BUILD_BASELINE), AETHER_BUILD_COMMITS_SINCE_TAG,
                    AETHER_BUILD_DIRTY);
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("app"), QStringLiteral("AetherSDR")},
                    {QStringLiteral("version"), QCoreApplication::applicationVersion()},
                    {QStringLiteral("build"), build},
                    {QStringLiteral("authRequired"), !self.m_authToken.isEmpty()},
                    {QStringLiteral("readOnly"), self.m_readOnly},
                };
            });

        add("verbs", {}, "list every bridge verb with aliases and help (this table)",
            parseNothing,
            [](AutomationServer&, A&, QLocalSocket*) {
                QJsonArray arr;
                for (const VerbSpec& spec : verbRegistry()) {
                    QJsonObject o{{QStringLiteral("name"), spec.name},
                                  {QStringLiteral("help"), spec.help}};
                    if (!spec.aliases.isEmpty()) {
                        o[QStringLiteral("aliases")] =
                            QJsonArray::fromStringList(spec.aliases);
                    }
                    arr.append(o);
                }
                return QJsonObject{{QStringLiteral("ok"), true},
                                   {QStringLiteral("count"), arr.size()},
                                   {QStringLiteral("verbs"), arr}};
            });

        add("dumpTree", {}, "serialize the full widget tree as JSON (action accessibility adds audit fields)",
            parseTargetPath,
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doDumpTree(a.action == QLatin1String("accessibility"));
            });

        add("repaintScheduling", {}, "repaintScheduling <on|off> — compare display-paced window repaint delivery; does not change radio state",
            parseValueOnly,
            [](AutomationServer&, A& a, QLocalSocket*) -> QJsonObject {
                if (a.value != QLatin1String("on") && a.value != QLatin1String("off")) {
                    return err(QStringLiteral("expected on or off"));
                }
                int count = 0;
                const bool enabled = a.value == QLatin1String("on");
                for (QWidget* window : QApplication::topLevelWidgets()) {
                    for (QObject* scheduler : window->findChildren<QObject*>(
                             QStringLiteral("windowRepaintScheduler"), Qt::FindDirectChildrenOnly)) {
                        if (QMetaObject::invokeMethod(scheduler, "setEnabledForProcess", Qt::DirectConnection,
                                                     Q_ARG(bool, enabled))) { ++count; }
                    }
                }
                if (!count) { return err(QStringLiteral("no active window repaint schedulers")); }
                return QJsonObject{{QStringLiteral("ok"), true},
                    {QStringLiteral("enabled"), enabled}, {QStringLiteral("count"), count}};
            });

        add("floors", {}, "per-pan measured noise + display floor (dBm)",
            parseTargetPath,
            [](AutomationServer& s, A&, QLocalSocket*) { return s.doFloors(); });

        // Monitoring a meter means sampling it repeatedly, and dumpTree is
        // the whole widget tree -- hundreds of kilobytes for four numbers.
        // This is the same state, for one gauge or all of them.
        add("gauge", {QStringLiteral("gauges")},
            "gauge [<target>] — value, peak and painted fraction of one gauge, "
            "or every gauge when no target is given",
            // Joins the rest of the line rather than taking one token: these
            // are addressed by accessible name, and an accessible name is a
            // phrase ("Forward power"). A single-token parse silently
            // truncates it to "Forward" and reports the widget missing.
            [](const QList<QByteArray>& p, A& a) -> QJsonObject {
                a.target = vjoin(p, 1);
                return {};
            },
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                return s.doGauge(a.target);
            });

        add("text", {QStringLiteral("getText")},
            "text <target> — full plain text of a QTextEdit/QPlainTextEdit view",
            parseTargetOnly,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.target.isEmpty())
                    return err(QStringLiteral("text requires a target widget"));
                return s.doGetText(a.target);
            });

        add("grab", {}, "grab <target|pan|pan-visible [index]> [path] — PNG capture",
            [](const QList<QByteArray>& p, A& a) -> QJsonObject {
                a.target = vtok(p, 1);
                if (a.target == QLatin1String("pan")
                    || a.target == QLatin1String("pan-visible")
                    || a.target == QLatin1String("pan-composite")) {
                    a.selector = vtok(p, 2);   // pan index → "grab pan-visible 1 [path]"
                    a.path = vtok(p, 3);
                } else {
                    a.path = vtok(p, 2);       // "grab SpectrumWidget [path]"
                }
                return {};
            },
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.target.isEmpty())
                    return err(QStringLiteral("grab requires a target widget"));
                if (a.target == QLatin1String("pan"))
                    return s.doGrabPan(a.selector, a.path);
                if (a.target == QLatin1String("pan-visible")
                    || a.target == QLatin1String("pan-composite"))
                    return s.doGrabPanVisible(a.selector, a.path);
                return s.doGrab(a.target, a.path);
            });

        add("close", {}, "close <target> — close the target's top-level window",
            parseTargetOnly,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.target.isEmpty())
                    return err(QStringLiteral("close requires a target widget/window"));
                return s.doClose(a.target);
            });

        add("hover", {}, "hover <target> [leave] — synthetic mouse hover",
            [](const QList<QByteArray>& p, A& a) -> QJsonObject {
                a.target = vtok(p, 1);
                a.action = vtok(p, 2);  // optional "leave" → fade after exit
                return {};
            },
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.target.isEmpty())
                    return err(QStringLiteral("hover requires a target widget"));
                return s.doHover(a.target, a.action);
            });

        add("tooltip", {}, "tooltip <target> [hide|text…] — force-show a native tooltip",
            [](const QList<QByteArray>& p, A& a) -> QJsonObject {
                a.target = vtok(p, 1);
                if (vtok(p, 2) == QLatin1String("hide")) {
                    // "hide" with trailing tokens must not silently become an
                    // override that force-SHOWS a tip reading "hide …" (#4122
                    // review). An override literally starting with "hide" is
                    // available via the JSON form's explicit value field.
                    if (p.size() != 3) {
                        return err(QStringLiteral(
                            "tooltip hide takes no extra arguments"));
                    }
                    a.action = QStringLiteral("hide");
                } else if (vtok(p, 2) == QLatin1String("cell")) {
                    // Item-view form: "tooltip <view> cell <row> <col>" (#5503).
                    // Wrong arity is an error, as for "hide" above — it must not
                    // degrade into an override that force-SHOWS a tip reading
                    // "cell …". An override literally starting with "cell" is
                    // available via the JSON form's explicit value field; the
                    // JSON cell form is action:"cell" with value:"<row> <col>".
                    if (p.size() != 5) {
                        return err(QStringLiteral(
                            "tooltip cell takes exactly <row> <col>"));
                    }
                    a.action = QStringLiteral("cell");
                    a.value = vtok(p, 3) + QLatin1Char(' ') + vtok(p, 4);
                } else {
                    a.value = vjoin(p, 2);
                }
                return {};
            },
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.target.isEmpty())
                    return err(QStringLiteral("tooltip requires a target widget"));
                return s.doTooltip(a.target, a.action, a.value);
            });

        add("cell", {}, "cell <target> <row> <col> — read an item-view cell: text, tooltip, selection",
            parseTargetRest,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.target.isEmpty()) {
                    return err(QStringLiteral("cell requires a target item view"));
                }
                return s.doCell(a.target, a.value);
            });

        add("scrollTo", {QStringLiteral("ensureVisible")},
            "scrollTo <target> — scroll a widget into its scroll-area viewport",
            parseTargetPath,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.target.isEmpty())
                    return err(QStringLiteral("scrollTo requires a target widget"));
                return s.doScrollTo(a.target);
            });

        add("drag", {QStringLiteral("mouse")},
            "drag <target> <dx> <dy> — synthesize press→move→release",
            parseTargetXY,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.target.isEmpty())
                    return err(QStringLiteral("drag requires a target and '<dx> <dy>'"));
                return s.doDrag(a.target, a.value);
            });

        add("wheel", {QStringLiteral("scroll")},
            "wheel <target> <x> <y> <steps> [modifiers] — synthesize a wheel event "
            "(positive steps = scroll up); drives wheel VFO tuning",
            parseTargetRest,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.target.isEmpty())
                    return err(QStringLiteral(
                        "wheel requires a target and '<x> <y> <steps>'"));
                return s.doWheel(a.target, a.value);
            });

        add("dragAt", {},
            "dragAt <target> <x> <y> <dx> <dy> [control|meta|shift|alt,...]",
            parseTargetRest,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.target.isEmpty()) {
                    return err(QStringLiteral("dragAt requires a target and '<x> <y> <dx> <dy>'"));
                }
                return s.doDragAt(a.target, a.value);
            });

        add("gesture", {},
            "gesture <begin|move|end|cancel|status> — phaseful pointer gesture",
            [](const QList<QByteArray>& p, A& a) -> QJsonObject {
                a.action = vtok(p, 1);
                if (a.action == QLatin1String("begin")) {
                    a.target = vtok(p, 2);
                    a.value = vjoin(p, 3);
                } else {
                    a.value = vjoin(p, 2);
                }
                return {};
            },
            [](AutomationServer& s, A& a, QLocalSocket* sock) -> QJsonObject {
                return s.doGesture(a.action, a.target, a.value, sock);
            });

        add("showMenu", {QStringLiteral("openMenu")},
            "showMenu <target> — pop a button's drop-down menu",
            parseTargetOnly,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.target.isEmpty())
                    return err(QStringLiteral("showMenu requires a target button"));
                return s.doShowMenu(a.target);
            });

        add("contextMenu", {}, "contextMenu <target> [x y] — Qt context-menu path",
            parseTargetXY,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.target.isEmpty())
                    return err(QStringLiteral("contextMenu requires a target widget"));
                return s.doContextMenu(a.target, a.value);
            });

        add("rightClick", {}, "rightClick <target> [x y] — mousePressEvent menu path",
            parseTargetXY,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.target.isEmpty()) {
                    return err(QStringLiteral("rightClick requires a target widget"));
                }
                return s.doRightClick(a.target, a.value);
            });

        add("hitTest", {QStringLiteral("hittest")},
            "hitTest <target> [x y] — read-only widget-owner probe",
            parseTargetXY,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.target.isEmpty())
                    return err(QStringLiteral("hitTest requires a target widget"));
                return s.doHitTest(a.target, a.value);
            });

        add("doubleClick", {QStringLiteral("doubleclick"), QStringLiteral("dblClick")},
            "doubleClick <target> [x y] — double-click a widget (centre by default)",
            parseTargetXY,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                return s.doDoubleClick(a.target, a.value);
            });

        add("doubleClickAt", {QStringLiteral("doubleclickat"), QStringLiteral("dblClickAt")},
            "doubleClickAt <x> <y> | doubleClickAt <target> <x> <y> — coordinate double-click",
            [](const QList<QByteArray>& p, A& a) -> QJsonObject {
                // Same overload rule as clickAt: a numeric first token means
                // the global form, anything else names a target.
                bool firstIsNumber = false;
                vtok(p, 1).toInt(&firstIsNumber);
                if (firstIsNumber) {
                    a.value = vtok(p, 1) + QLatin1Char(' ') + vtok(p, 2);
                } else {
                    a.target = vtok(p, 1);
                    a.value = vtok(p, 2) + QLatin1Char(' ') + vtok(p, 3);
                }
                return {};
            },
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                return s.doClickAt(a.target, a.value, ClickKind::Double);
            });

        add("clickAt", {QStringLiteral("clickat")},
            "clickAt <x> <y> | clickAt <target> <x> <y> — TX-guarded coordinate click",
            [](const QList<QByteArray>& p, A& a) -> QJsonObject {
                // Overloaded: "clickAt <x> <y>" (global) vs "clickAt <target> <x> <y>"
                // (target-local). Disambiguate on whether the first token is numeric.
                bool firstIsNumber = false;
                vtok(p, 1).toInt(&firstIsNumber);
                if (firstIsNumber) {
                    a.value = vtok(p, 1) + QLatin1Char(' ') + vtok(p, 2);
                } else {
                    a.target = vtok(p, 1);
                    a.value = vtok(p, 2) + QLatin1Char(' ') + vtok(p, 3);
                }
                return {};
            },
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doClickAt(a.target, a.value);
            });

        add("invoke", {}, "invoke <target> <action> [value…] — drive a control (TX-guarded)",
            [](const QList<QByteArray>& p, A& a) -> QJsonObject {
                a.target = vtok(p, 1);
                a.action = vtok(p, 2);
                a.value = vjoin(p, 3);
                return {};
            },
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.target.isEmpty() || a.action.isEmpty())
                    return err(QStringLiteral("invoke requires a target and an action"));
                return s.doInvoke(a.target, a.action, a.value);
            });

        add("get", {}, "get <model> [selector] [property] — live model snapshot; get eqstats [selector] [reset] reports Client EQ paint/cache counters",
            [](const QList<QByteArray>& p, A& a) -> QJsonObject {
                a.model = vtok(p, 1);
                if (a.model == QLatin1String("daxtx")) {
                    if (p.size() > 3) {
                        return err(QStringLiteral("get daxtx accepts only one optional property"));
                    }
                    a.property = vtok(p, 2);
                } else if (a.model == QLatin1String("ntp")) {
                    if (p.size() > 3) {
                        return err(QStringLiteral("get ntp accepts only one optional property"));
                    }
                    a.property = vtok(p, 2);
                } else {
                    a.selector = vtok(p, 2);
                    a.property = vtok(p, 3);
                }
                return {};
            },
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.model.isEmpty())
                    return err(QStringLiteral("get requires a model (")
                               + getModelNamesJoined(QStringLiteral("|"))
                               + QLatin1Char(')'));
                return s.doGet(a.model, a.selector, a.property);
            });

        add("daxTx", {QStringLiteral("daxtx")},
            "daxTx <take|release|status> — this client's DAX TX stream ownership; never keys TX",
            [](const QList<QByteArray>& p, A& a) -> QJsonObject {
                if (p.size() != 2) {
                    return err(QStringLiteral("daxTx requires exactly one action (take|release|status)"));
                }
                a.action = vtok(p, 1);
                return {};
            },
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                return s.doDaxTx(a.action);
            });

        add("meterwindow", {}, "meterwindow <start [duration_ms]|status|stop> — bounded meter ages and unrounded peaks; never keys TX",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                return s.doMeterWindow(a.action, a.value);
            });

        add("connect", {}, "connect <list|profiles|profile stations|operators <id>|show|hide|local|ip|wait> [args]",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket* sock) -> QJsonObject {
                if (a.action.isEmpty()) {
                    return err(QStringLiteral(
                        "connect requires an action (list|show|hide|local|ip|wait)"));
                }
                return s.doConnect(a.action, a.value, sock);
            });

        add("disconnect", {}, "disconnect from the radio",
            parseTargetPath,
            [](AutomationServer& s, A&, QLocalSocket*) { return s.doDisconnect(); });

        add("txtest", {}, "txtest <twotone|off> — TX-gated test signal",
            parseActionOnly,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.action.isEmpty())
                    return err(QStringLiteral("txtest requires an action (twotone|off)"));
                return s.doTxTest(a.action);
            });

        add("atu", {}, "atu <bypass|start> — antenna tuner (start is TX-gated)",
            parseActionOnly,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.action.isEmpty())
                    return err(QStringLiteral("atu requires an action (bypass|start)"));
                return s.doAtu(a.action);
            });

        add("slice", {}, "slice <action> [args] — slice lifecycle/config (see doSlice)",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.action.isEmpty())
                    return err(QStringLiteral(
                        "slice requires an action (")
                        + sliceActionList() + QStringLiteral(")"));
                return s.doSlice(a.action, a.value);
            });

        add("notch", {},
            "notch <list|add|set|remove|enable> [args] — manual notch filters "
            "(add <freqMhz> [widthHz]; set <id> [freq=<mhz>] [width=<hz>]; "
            "remove <id>; enable <0|1>)",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.action.isEmpty())
                    return err(QStringLiteral(
                        "notch requires an action (list|add|set|remove|enable)"));
                return s.doNotch(a.action, a.value);
            });

        add("interlock", {},
            "interlock probe source=<tokens> [vox=0|1] [owner=local|other] — isolated production TX-state reconciliation; no radio or device access",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                return s.doInterlock(a.action, a.value);
            });

        add("gps", {},
            "gps <fixture|fixfixture|clearfixture> [profile|fix] — disconnected GPS test data",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.action.isEmpty()) {
                    return err(QStringLiteral(
                        "gps requires an action (fixture|fixfixture|clearfixture)"));
                }
                return s.doGps(a.action, a.value);
            });

        add("waveform", {},
            "waveform <start|stop|unregister|resync> [args] — digital-voice service",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.action.isEmpty()) {
                    return err(QStringLiteral(
                        "waveform requires an action (start|stop|unregister|resync)"));
                }
                return s.doWaveform(a.action, a.value);
            });

        add("tune", {}, "tune <mhz> [sliceId] — set a slice frequency (default: the active slice)",
            parseValueId,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.value.isEmpty())
                    return err(QStringLiteral("tune requires a frequency in MHz"));
                return s.doTune(a.value, a.id);
            });

        // Help stays ONE literal: gen_bridge_docs.py's _ADD_RE captures a single
        // quoted string for the help field, so a split string loses everything
        // after the first half in the generated verb table.
        add("freqcal", {},
            "freqcal [get|set <ppb>|from_vfo <reference_mhz>|reset] — manual frequency calibration (radios that cannot calibrate themselves)",
            parseActionValue,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                return s.doFreqCal(a.action, a.value);
            });

        add("bandscope", {},
            "bandscope [status|on|off] — Hermes-Lite 2 wideband bandscope gate (endpoint 0x04); uncalibrated pre-DDC ADC headroom, reported in `health`",
            parseActionValue,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                return s.doBandscope(a.action);
            });

        add("droopcal", {},
            "droopcal [status|start|stop|apply|discard] — ANAN-G2 DDC droop calibration sweep (radios with a measured DDC edge droop)",
            parseActionValue,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                return s.doDroopCal(a.action, a.value);
            });

        add("targettune", {},
            "targettune <mhz> — absolute tune through band-stack preselection",
            parseValueOnly,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.value.isEmpty()) {
                    return err(QStringLiteral(
                        "targettune requires a frequency in MHz"));
                }
                return s.doTargetTune(a.value);
            });

        add("memory", {}, "memory activate <index> [panId] | list|get|create|update|delete — manage saved channels",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket* socket) -> QJsonObject {
                if (a.action.trimmed().compare(QStringLiteral("activate"), Qt::CaseInsensitive) == 0) {
                    return s.doMemory(a.action, a.value);
                }
                if (!s.m_memoryAutomation) { return err(QStringLiteral("Memory store unavailable.")); }
                if (!a.value.isEmpty()) { return err(QStringLiteral("Supply structured memory arguments in params.")); }
                if (a.action == "list" || a.action == "get") {
                    QJsonObject response;
                    s.m_memoryAutomation->execute(a.action, a.params, [&response](const QJsonObject& result) {
                        response = result;
                    });
                    return response;
                }
                if (!socket) { return err(QStringLiteral("Memory writes require a reply socket.")); }
                const QPointer<QLocalSocket> target(socket);
                s.m_memoryAutomation->execute(a.action, a.params, [target](const QJsonObject& result) {
                    if (target) { writeJsonResponse(target.data(), result); }
                });
                return deferredResponse();
            });

        add("cwx", {}, "cwx <send|speed|stop> [args] — CWX keyer (send is TX-gated)",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doCwx(a.action, a.value);
            });

        add("sim",
            {},
            "sim <swr|dropslice|stallscope|disconnect|malformed|clear> [arg] — "
            "demo fault injection (RFC #4288; only valid when the demo is connected)",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doSimFault(a.action, a.value);
            });

        add("record", {}, "record <start|stop|status|path|dir> [args]",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doRecord(a.action, a.value);
            });

        add("testtone", {}, "testtone <on|off> [freqHz levelDb]",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doTestTone(a.action, a.value);
            });

        // parseActionRest, not parseActionValue: `pan rfgain <panId> <dB>` needs
        // BOTH remaining tokens. parseActionValue keeps only the first, so the dB
        // was dropped and the two-argument form could never work — doPan()'s
        // rfgain branch already splits the joined value and handles both shapes,
        // so the handler was right and only the parser choice was wrong.
        add("pan", {},
            "pan <create|add|remove|close|center|range|rfgain|autorfgain|float|dock> [value] — "
            "float/dock drive PanadapterStack's real reparent path (#4864); "
            "autorfgain takes on|off, 'mode <bandscope|ramp|probe|binary>' for which "
            "control law, or 'floor <dB>' for how far below the "
            "operator's own RF gain an automatic control may go",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.action.isEmpty())
                    return err(QStringLiteral(
                        "pan requires an action "
                        "(create|add|remove|close|center|range|rfgain|autorfgain|float|dock)"));
                return s.doPan(a.action, a.value);
            });

        add("workspace", {},
            "workspace <status|enable|disable|edit|place|list|switch|create|"
            "bind|import-floats|pan-layout|palette|window|move|add> — the canvas, its "
            "workspaces and its extra windows as data; arg shapes in "
            "docs/automation-bridge.md (#4887 ph4/ph6/ph7)",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                Q_UNUSED(s);
                if (a.action.isEmpty())
                    return err(QStringLiteral(
                        "workspace requires an action (status|enable|disable|place|pan-layout)"));
                QWidget* mw = primaryTopLevelWindow();
                if (!mw)
                    return err(QStringLiteral("no main window"));
                QVariantMap snap;
                if (!QMetaObject::invokeMethod(mw, "automationWorkspace",
                                               Qt::DirectConnection,
                                               Q_RETURN_ARG(QVariantMap, snap),
                                               Q_ARG(QString, a.action),
                                               Q_ARG(QString, a.value))) {
                    return err(QStringLiteral(
                        "MainWindow::automationWorkspace failed"));
                }
                if (snap.contains(QStringLiteral("error")))
                    return err(snap.value(QStringLiteral("error")).toString());
                QJsonObject out = QJsonObject::fromVariantMap(snap);
                out[QStringLiteral("ok")] = true;
                return out;
            });

        add("layout", {}, "layout <rearrange <id>|get> — splitter layout exerciser",
            parseActionValue,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.action.isEmpty()) {
                    return err(QStringLiteral("layout requires an action (rearrange|get)"));
                }
                return s.doLayout(a.action, a.value);
            });

        add("scale", {}, "scale [pct] — report/persist the UI scale factor",
            parseValueOnly,
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doScale(a.value);
            });

        add("panmessage", {},
            "panmessage <add|remove|clear|list> <pan> [id timeout [tone=…] title|detail]",
            [](const QList<QByteArray>& p, A& a) -> QJsonObject {
                a.action = vtok(p, 1);            // add | remove | clear | list
                a.target = vtok(p, 2);            // pan index | active
                a.id = vtok(p, 3);                // message id for add/remove
                if (a.action == QLatin1String("add")) {
                    bool okTimeout = false;
                    a.timeoutMs = vtok(p, 4).toInt(&okTimeout);
                    int textStart = 5;
                    if (!okTimeout) {
                        // Timeout omitted — tok(4) is the first text token, not a
                        // number; don't swallow it into the failed parse. (#3999 review)
                        a.timeoutMs = 0;
                        textStart = 4;
                    }
                    if (vtok(p, textStart).startsWith(QStringLiteral("tone="),
                                                      Qt::CaseInsensitive)) {
                        a.tone = vtok(p, textStart).section(QLatin1Char('='), 1).trimmed();
                        ++textStart;
                    }
                    const QString text = vjoin(p, textStart);
                    const int sep = text.indexOf(QLatin1Char('|'));
                    if (sep >= 0) {
                        a.title = text.left(sep).trimmed();
                        a.detail = text.mid(sep + 1).trimmed();
                    } else {
                        a.title = text.trimmed();
                        a.detail.clear();
                    }
                }
                return {};
            },
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.action.isEmpty()) {
                    return err(QStringLiteral(
                        "panmessage requires an action (add|remove|clear|list)"));
                }
                return s.doPanMessage(a.action, a.target, a.id, a.title, a.detail,
                                      a.timeoutMs, a.tone);
            });

        add("dss", {}, "dss <snapshot|reset|inject|scrollback|live> [pan] [args]",
            [](const QList<QByteArray>& p, A& a) -> QJsonObject {
                a.action = vtok(p, 1);
                a.target = vtok(p, 2);            // pan index, optional for snapshot
                a.value = vjoin(p, 3);
                return {};
            },
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.action.isEmpty()) {
                    return err(QStringLiteral(
                        "dss requires an action (snapshot|reset|inject|scrollback|live)"));
                }
                return s.doDss(a.action, a.target.isEmpty() ? a.selector : a.target,
                               a.value);
            });

        add("streams", {}, "streams [radio|inventory|resync|refresh|reset] — stream diagnostics",
            parseActionOnly,
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doStreams(a.action);
            });

        add("lab", {},
            "lab <status|devices|connect index|sweep startHz stopHz intervals isolated|stop|disconnect> — RigExpert Stick USB PoC (RF requires AETHER_AUTOMATION_ALLOW_LAB_RF=1)",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doLab(a.action, a.value);
            });

        add("devices", {},
            "devices <list|ulanzi|ulanzi-start|ulanzi-stop> — external-device diagnostics and lifecycle control",
            parseActionOnly,
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doDeviceDiagnostics(a.action);
            });

        add("modem", {"aethermodem"},
            "modem <status|profile hf300|profile vhf1200|on|off|preamble <flags|auto>|digi [status|on|off|beacon]> — AetherModem demod profile, TXDELAY, RX tap, WIDE1-1 fill-in digipeater, and decoder health",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doModemAutomation(QStringLiteral("modem"), a.action, a.value);
            });

        add("link", {"ax25"},
            "link <status|connect <call> [via <digi>]|disconnect|mycall <call>|listen <call>|alias <call>|pms on|off> — connected-mode AX.25 terminal + mailbox, with measured RTT vs configured T1",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doModemAutomation(QStringLiteral("link"), a.action, a.value);
            });

        add("memprofile", {},
            "memprofile <snapshot|start|sample|status|report|samples|stop|reset> [intervalMs maxSamples]",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doMemoryProfile(a.action.isEmpty() ? QStringLiteral("snapshot")
                                                            : a.action,
                                         a.value);
            });

        // The help below is one string literal on purpose, with nothing between
        // the aliases and it: tools/gen_bridge_docs.py matches a single quoted
        // help field directly after `{aliases},`, so either a comment there or
        // adjacent-literal concatenation drops this row from the verb table.
        add("tci", {},
            "tci start|status|stop|send|trace|monitor|routes [@id] [rx=N] — TCI simulator (multi-client: @id names a client, rx=N its audio_start receiver) and protocol diagnostics",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.action.isEmpty()) {
                    return err(QStringLiteral(
                        "tci requires start|status|stop|send|trace|monitor|routes"));
                }
                return s.doTci(a.action, a.value);
            });

        add("audioCapture", {},
            "audioCapture <start|stop|status|read|probeNr2Stereo|probeDspStereo> [args] — RN2 probe accepts rate=Legacy24k|Native48k output=PreserveRxStereo|ProcessedMono blocks=<frames,...>",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doAudioCapture(a.action.isEmpty() ? QStringLiteral("status")
                                                           : a.action,
                                        a.value, a.path);
            });

        add("txwaterfall", {}, "txwaterfall <on|off> — show keyed TX in the waterfall",
            parseValueOnly,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                // Whether keyed-up TX renders rows in the waterfall: radio-held on a
                // Flex (`transmit set show_tx_in_waterfall`), a client flag where the
                // backend declares one (RadioCapabilities::txWaterfallClientFlag), by
                // the same route as Radio Setup. Off by default (#3646/#3804).
                if (!s.m_radioModel)
                    return err(QStringLiteral("no radio model available"));
                const QString v = a.value.trimmed().toLower();
                const bool on = (v == QLatin1String("on") || v == QLatin1String("1")
                                 || v == QLatin1String("true") || v == QLatin1String("enable"));
                const bool off = (v == QLatin1String("off") || v == QLatin1String("0")
                                  || v == QLatin1String("false") || v == QLatin1String("disable"));
                if (!on && !off)
                    return err(QStringLiteral("txwaterfall requires on|off"));
                const ReceiveDispatch dispatch = s.m_radioModel->requestRadioSetup(
                    {RadioSetupField::ShowTxInWaterfall, on});
                if (dispatch == ReceiveDispatch::Unsupported) {
                    return err(QStringLiteral("TX waterfall setting not dispatched"));
                }
                if (dispatch == ReceiveDispatch::LocalOnly) {
                    return QJsonObject{
                        {QStringLiteral("ok"), true},
                        {QStringLiteral("txwaterfall"), on},
                        {QStringLiteral("note"),
                         QStringLiteral("client-side flag on this radio, applied now; "
                                        "get transmit showTxInWaterfall reads it")}};
                }
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("txwaterfall"), on},
                    {QStringLiteral("note"),
                     QStringLiteral("radio echoes status; re-read with get transmit showTxInWaterfall")}};
            });

        add("liveness", {},
            "liveness — per-class data ages and the producer->consumer meter join",
            parseValueOnly,
            [](AutomationServer& s, A&, QLocalSocket*) -> QJsonObject {
                return s.doLiveness();
            });

        add("civ", {},
            "civ <wake <model-id-hex> <address-hex>|send <hex>|trace [all]|profile|dualwatch on|off|scopesource main|sub|scopepreset <range> <slot> [lower-Hz upper-Hz]|scopeslot <receiver> <slot>|session|scheduler|incident> — CI-V "
            "inject, frame trace, receiver profile, lease/scheduler health, or last incident "
            "(Icom; send is TX-gated)",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                return s.doCiv(a.action, a.value);
            });

        add("controls", {},
            "controls <map|meters|scrub [id|plane]> — the CI-V control and meter "
            "registry joined "
            "against what is actually wired, and a linkage check that drives every "
            "settable control without moving any of them (Icom)",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                return s.doControls(a.action, a.value);
            });

        add("radiocert", {},
            "radiocert <tune|rx|tx|meters|all|persist> [freqMhz] [sql=<MHz>] [tone=<dBFS>] — bring-up diagnostic; sql= is the steady carrier the meters squelch-scale stage measures; tone= is the rf and meter-scale stages' test-tone level (default -20, -60 to -3); persist is a read-only snapshot for tools/radiocert_persist.py (tx/meters key)",
            // Rest, not Value: Value keeps one token and drops the rest, which
            // lost `sql=` after a frequency in the line form.
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                return s.doRadioCert(a.action, a.value);
            });

        add("transmit", {},
            "transmit <rfpower|tunepower> <0..100> — transmit drive (bounded by the power ceiling)",
            parseActionValueExact,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.action.isEmpty())
                    return err(QStringLiteral(
                        "transmit requires an action (rfpower|tunepower)"));
                return s.doTransmit(a.action, a.value);
            });
        add("key", {}, "key <ptt on|off | mox> — semantic keying (TX-gated)",
            parseActionValue,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.action.isEmpty())
                    return err(QStringLiteral("key requires a name (ptt on|off, mox)"));
                return s.doKey(a.action, a.value);
            });

        add("station", {}, "station <name> — set the GUI-client station name",
            parseValueOnly,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.value.isEmpty())
                    return err(QStringLiteral("station requires a name"));
                return s.doStation(a.value);
            });

        add("resize", {}, "resize <w> <h> [target] — resize a window",
            [](const QList<QByteArray>& p, A& a) -> QJsonObject {
                a.value = vtok(p, 1) + QLatin1Char(' ') + vtok(p, 2);
                a.target = vtok(p, 3);
                return {};
            },
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doResize(a.value, a.target);
            });

        add("window", {}, "window <maximize|restore|minimize|fullscreen> [target]",
            [](const QList<QByteArray>& p, A& a) -> QJsonObject {
                a.action = vtok(p, 1);
                a.target = vtok(p, 2);   // optional window target
                return {};
            },
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doWindow(a.action, a.target);
            });

        add("titlebar", {},
            "titlebar <selectRadio <id>|showRadioMenu <id>|showDiscovery|minimize|maximize|close> "
            "— drive the unified title bar's own controls",
            [](const QList<QByteArray>& p, A& a) -> QJsonObject {
                a.action = vtok(p, 1);
                a.target = vtok(p, 2);   // radio id, for selectRadio
                return {};
            },
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doTitleBar(a.action, a.target);
            });

        add("applet", {},
            "applet <dock <left|right>|float <on|off>|show|hide|state> "
            "— drive the applet panel's dock side, floating and visibility",
            [](const QList<QByteArray>& p, A& a) -> QJsonObject {
                a.action = vtok(p, 1);
                a.value  = vtok(p, 2);   // left|right for dock, on|off for float
                return {};
            },
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doAppletPanel(a.action, a.value);
            });

        add("shortcut", {}, "shortcut <id> — fire a ShortcutManager/MIDI action (TX-gated)",
            parseTargetOnly,
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doShortcut(a.target.isEmpty() ? a.id : a.target);
            });

        add("keyevent", {},
            "keyevent <press|release> <action-id|key-seq> — inject a real key edge through "
            "the app event filter (momentary shortcuts only — PTT hold, and the CW keys "
            "once bound: their ids ship unbound, so KeyInjectUnbound until the operator "
            "binds them in Configure Shortcuts; press is TX-gated; a literal Tab/Backtab "
            "moves focus yet reports consumed)",
            [](const QList<QByteArray>& p, A& a) -> QJsonObject {
                a.action = vtok(p, 1);
                a.value = vtok(p, 2);
                return {};
            },
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doKeyEvent(a.action, a.value);
            });

        add("midi", {}, "midi cc <0-127> — inject a learned VFO Tune Knob CC event",
            parseActionValue,
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doMidi(a.action, a.value);
            });

        add("menu", {}, "menu list | open <name> — menu-bar menus",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doMenu(a.action.isEmpty() ? QStringLiteral("list") : a.action,
                                a.value);
            });

        add("whoami", {}, "bridge instance info: pid, socket, label, station, txAllowed",
            parseTargetPath,
            [](AutomationServer& s, A&, QLocalSocket*) { return s.doWhoami(); });

        add("health", {}, "backend health snapshot — what the RADIO reports, not what was asked for",
            parseTargetPath,
            [](AutomationServer& s, A&, QLocalSocket*) { return s.doHealth(); });

        add("telemetry", {}, "telemetry target <ip|off> — aim a discovered radio's "
                             "offline health source WITHOUT connecting (read-only)",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doTelemetry(a.action, a.value);
            });

        add("log", {}, "log <categories|get|set|reset|tail|subscribe|unsubscribe> [args]",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket* sock) {
                return s.doLog(a.action.isEmpty() ? QStringLiteral("categories")
                                                  : a.action,
                               a.value, sock);
            });

        add("mark", {}, "mark <text> — timestamped annotation in the log ring",
            parseValueRest,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (a.value.isEmpty())
                    return err(QStringLiteral("mark requires annotation text"));
                return s.doMark(a.value);
            });

        add("net", {}, "net list|get|add|edit|delete|open — manage local net reminders",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) -> QJsonObject {
                if (!s.m_netReminderHandler) {
                    return {{"ok", false}, {"outcome", "refused"}, {"reason", "no_gui"}};
                }
                if (!a.value.isEmpty()) {
                    return err(QStringLiteral("net arguments belong in the JSON params object"));
                }
                return s.m_netReminderHandler(a.action, a.params);
            });

        add("qrz", {}, "qrz <status|cached|lookup|spottext> [args]",
            parseActionRest,
            [](AutomationServer& s, A& a, QLocalSocket*) {
                return s.doQrz(a.action.isEmpty() ? QStringLiteral("status") : a.action,
                               a.value);
            });

        return v;
    }();
    return kVerbs;
}

const AutomationServer::VerbSpec* AutomationServer::findVerb(const QString& cmd)
{
    static const QHash<QString, const VerbSpec*> kIndex = [] {
        QHash<QString, const VerbSpec*> idx;
        for (const VerbSpec& spec : verbRegistry()) {
            idx.insert(spec.name, &spec);
            for (const QString& alias : spec.aliases)
                idx.insert(alias, &spec);
        }
        return idx;
    }();
    return kIndex.value(cmd, nullptr);
}

QString AutomationServer::verbNamesJoined()
{
    QStringList names;
    for (const VerbSpec& spec : verbRegistry())
        names << spec.name;
    return names.join(QStringLiteral(", "));
}

QString AutomationServer::getModelNamesJoined(const QString& separator)
{
    return getModelNames().join(separator);
}

QJsonObject AutomationServer::handleLine(const QByteArray& line, QLocalSocket* sock)
{
    QString cmd;
    VerbArgs a;
    QJsonValue activityText(QJsonValue::Undefined);


    const QByteArray trimmed = line.trimmed();
    if (trimmed.startsWith('{')) {
        // JSON request, e.g.
        //   {"cmd":"invoke","target":"masterVolume","action":"setValue","value":"30"}
        //   {"cmd":"get","model":"slice","selector":"active","property":"frequency"}
        QJsonParseError perr{};
        const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &perr);
        if (perr.error != QJsonParseError::NoError || !doc.isObject())
            return err(QStringLiteral("invalid JSON: ") + perr.errorString());
        const QJsonObject obj = doc.object();
        cmd        = obj.value(QStringLiteral("cmd")).toString();
        if (cmd == QLatin1String("daxTx") || cmd == QLatin1String("daxtx")) {
            for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
                if (it.key() != QLatin1String("cmd") && it.key() != QLatin1String("action")
                    && it.key() != QLatin1String("args") && it.key() != QLatin1String("token")) {
                    return err(QStringLiteral("daxTx accepts only an action; stream identity is fixed to this client"));
                }
            }
            if (obj.contains(QStringLiteral("args")) && obj.contains(QStringLiteral("action"))) {
                return err(QStringLiteral("daxTx accepts either action or positional args, not both"));
            }
        }
        if ((cmd == QLatin1String("net") || cmd == QLatin1String("memory")) && obj.contains("params")) {
            if (!obj.value("params").isObject()) {
                return err(QStringLiteral("params must be an object"));
            }
            a.params = obj.value("params").toObject();
        }
        a.target   = obj.value(QStringLiteral("target")).toString();
        a.path     = obj.value(QStringLiteral("path")).toString();
        a.action   = obj.value(QStringLiteral("action")).toString();
        // value may be a string, number, or bool — normalize to text.
        const QJsonValue v = obj.value(QStringLiteral("value"));
        if (v.isString())      a.value = v.toString();
        else if (v.isDouble()) a.value = QString::number(v.toDouble());
        else if (v.isBool())   a.value = v.toBool() ? QStringLiteral("true")
                                                    : QStringLiteral("false");
        if (cmd == QLatin1String("agentActivity"))
            activityText = obj.value(QStringLiteral("text"));
        a.model    = obj.value(QStringLiteral("model")).toString();
        a.selector = obj.value(QStringLiteral("selector")).toString();
        a.property = obj.value(QStringLiteral("property")).toString();
        // id may arrive as a JSON number (e.g. tune's slice id) — normalize
        // like `value` above; a bare .toString() would silently coerce a
        // numeric id to "" and the request would act on the wrong target.
        const QJsonValue idv = obj.value(QStringLiteral("id"));
        if (idv.isString()) {
            a.id = idv.toString();
        } else if (idv.isDouble()) {
            // Keep enough precision for downstream integer validation. The
            // default six significant digits can round 1.0000001 to "1" and
            // silently retarget a request to a real slice.
            a.id = QString::number(idv.toDouble(), 'g',
                                   std::numeric_limits<double>::max_digits10);
        } else if (obj.contains(QStringLiteral("id"))) {
            // An omitted id intentionally selects the active/default target;
            // an explicitly malformed id must not collapse to that sentinel.
            return err(QStringLiteral("id must be a string or number"));
        }
        a.title    = obj.value(QStringLiteral("title")).toString();
        a.detail   = obj.value(QStringLiteral("detail")).toString();
        a.tone     = obj.value(QStringLiteral("tone")).toString();
        a.token    = obj.value(QStringLiteral("token")).toString();
        a.timeoutMs = obj.value(QStringLiteral("timeoutMs")).toInt(0);
        // Authenticated clients cannot use a bare request because the token is
        // a JSON field. Let them keep the registry's positional protocol via
        // {"cmd":"...","args":"...","token":"..."} rather than forcing
        // every generic bridge client to duplicate all verb-specific mappings.
        const QJsonValue positionalArgs = obj.value(QStringLiteral("args"));
        if (!positionalArgs.isUndefined()) {
            if (!positionalArgs.isString()) {
                return err(QStringLiteral("JSON args must be a string"));
            }
            if (const VerbSpec* spec = findVerb(cmd)) {
                QByteArray bareRequest = cmd.toUtf8();
                const QByteArray args = positionalArgs.toString().toUtf8().trimmed();
                if (!args.isEmpty()) {
                    bareRequest.append(' ');
                    bareRequest.append(args);
                }
                const QJsonObject parseError = spec->parse(bareRequest.split(' '), a);
                if (!parseError.isEmpty()) {
                    return parseError;
                }
            }
        }
        // `get ntp` can start a long wait on the radio (#8174), so a malformed read is
        // refused here, before toString() or the positional parse can hide the mistake.
        if (cmd == QLatin1String("get") && a.model == QLatin1String("ntp")) {
            for (const QLatin1String key : {QLatin1String("selector"), QLatin1String("property")}) {
                if (!obj.contains(key)) {
                    continue;
                }
                if (!positionalArgs.isUndefined()) {
                    return err(QStringLiteral("get ntp accepts either args or a property, not both"));
                }
                if (!obj.value(key).isString()) {
                    return err(QStringLiteral("get ntp property must be a string"));
                }
            }
        }
        // Coordinate click verbs accept numeric x/y, folded into `value` as "x y";
        // explicit `value` wins. Once either key is present both must be JSON numbers,
        // since toInt() turns a missing or string field into 0 and a real click
        // (doubleClick without coordinates means widget centre). Resolve the canonical
        // verb through the registry so every alias and new coordinate verb is covered.
        const VerbSpec* coordinateSpec = findVerb(cmd);
        const bool coordinateVerb =
            coordinateSpec
            && (coordinateSpec->name == QLatin1String("clickAt")
                || coordinateSpec->name == QLatin1String("doubleClickAt")
                || coordinateSpec->name == QLatin1String("doubleClick"));
        if (coordinateVerb && a.value.isEmpty()) {
            const bool hasX = obj.contains(QStringLiteral("x"));
            const bool hasY = obj.contains(QStringLiteral("y"));
            if (hasX || hasY) {
                const QJsonValue x = obj.value(QStringLiteral("x"));
                const QJsonValue y = obj.value(QStringLiteral("y"));
                if (!x.isDouble() || !y.isDouble()) {
                    return err(QStringLiteral("%1 JSON coordinates require numeric x and y")
                                   .arg(coordinateSpec->name));
                }
                a.value = QString::number(x.toInt())
                          + QLatin1Char(' ')
                          + QString::number(y.toInt());
            }
        }
    } else {
        // Bare line: positional tokens, parsed by the verb's registry entry
        // (e.g. "invoke <target> <action> [value…]"). Unknown verbs skip the
        // parse and fall through to the shared unknown-command error below.
        const QList<QByteArray> p = trimmed.split(' ');
        cmd = QString::fromUtf8(p.value(0));
        if (const VerbSpec* spec = findVerb(cmd)) {
            const QJsonObject parseError = spec->parse(p, a);
            if (!parseError.isEmpty())
                return parseError;
        }
    }

    qCDebug(lcAutomation) << "request:" << cmd << a.target << a.action << a.model
                          << a.selector;

    const VerbSpec* spec = findVerb(cmd);
    if (!spec)
        return err(QStringLiteral("unknown command: ") + cmd);

    // Shared-secret gate (#3646). When a token is configured, every verb
    // except `ping` must present a matching `token` field. The Unix socket /
    // named pipe only enforces same-user access; the token is what stops a
    // *different* local process (a stray agent) from driving the radio once
    // the operator has opted a specific client in via Radio Setup -> Network.
    // ping stays open (see its registry entry, which reports authRequired) so
    // a client can detect the bridge without holding the secret. Constant-time
    // compare so a wrong token leaks no length/prefix timing signal.
    if (!m_authToken.isEmpty() && cmd != QLatin1String("ping")) {
        const QByteArray want = m_authToken.toUtf8();
        const QByteArray got = a.token.toUtf8();
        // Never index `got` out of range — when it's shorter (or empty),
        // substitute a zero byte rather than reading got[0], which segfaults
        // on an empty QByteArray.
        int diff = static_cast<int>(want.size() ^ got.size());
        for (int i = 0; i < want.size(); ++i) {
            const char g = (i < got.size()) ? got.at(i) : char(0);
            diff |= want.at(i) ^ g;
        }
        if (diff != 0) {
            qCWarning(lcAutomation)
                << "rejected unauthenticated request:" << cmd
                << "(missing or invalid token)";
            return err(QStringLiteral(
                "unauthorized: this bridge requires a token. Set AETHER_MCP_TOKEN "
                "in your MCP client from Radio Setup -> Network -> Agent "
                "Automation."));
        }
    }

    // Observe-only gate (#4188 area 6). When the operator has enabled
    // read-only mode (Radio Setup -> Network -> "Observe only"), refuse any
    // verb that isn't pure introspection — no driving, no connect/capture, no
    // keying. Enforced HERE in the bridge (not the MCP client) so it can't be
    // bypassed by talking to the socket directly. Uses the resolved canonical
    // name so aliases are covered.
    if (m_readOnly && !isReadOnlyRequest(spec->name, a.action, a.value)) {
        qCWarning(lcAutomation) << "read-only mode: refused" << spec->name;
        return err(QStringLiteral("read-only mode: '") + spec->name
                   + QStringLiteral("' is blocked. This bridge is observe-only "
                                    "— uncheck \"Observe only\" in Radio Setup "
                                    "-> Network to allow driving."));
    }

    if (spec->name == QLatin1String("agentActivity")) {
        if (!a.action.isEmpty() || !activityText.isString())
            return err(QStringLiteral("agentActivity requires a text string"));
        a.value = activityText.toString();
    }
    return spec->dispatch(*this, a, sock);
}

QJsonObject AutomationServer::doDumpTree(bool accessibilityAudit) const
{
    QJsonArray roots;
    const QWidgetList tops = QApplication::topLevelWidgets();
    for (QWidget* w : tops) {
        // Skip the transient/internal helper windows Qt creates so the
        // snapshot stays focused on real UI.
        if (w->objectName() == QLatin1String("qt_scrollarea_viewport"))
            continue;
        roots.append(describeWidget(w, accessibilityAudit));
    }
    QJsonObject reply{
        {QStringLiteral("ok"), true},
        {QStringLiteral("roots"), roots},
    };
    if (accessibilityAudit) {
        reply[QStringLiteral("accessibilityAudit")] = true;
    }
    return reply;
}

// Lightweight read of every spectrum's measured noise floors, keyed by
// panIndex. dumpTree serialises ~2600 widgets (~250 ms) which is far too slow
// to sample a sub-second post-TX transient; this only touches widgets that
// expose the noiseFloorDbm Q_PROPERTY and builds a tiny payload, so a driver
// can poll it at 20+ Hz to trace floor recovery (#3804/#3646).
QJsonObject AutomationServer::doFloors() const
{
    QJsonArray arr;
    QSet<const QWidget*> visited;
    const QWidgetList tops = QApplication::topLevelWidgets();
    for (QWidget* tlw : tops) {
        QList<QWidget*> scan = tlw->findChildren<QWidget*>();
        scan.prepend(tlw);
        for (QWidget* w : scan) {
            // findChildren() recurses straight through a parented Qt::Window,
            // which is ALSO its own entry in tops — so a floated pan's
            // SpectrumWidget was reached twice and emitted two entries with the
            // same panIndex. floors is documented for 20 Hz polling, so a driver
            // that averages or zips the array silently double-weighted every
            // floated pan. Visit each widget once. (#4674)
            if (visited.contains(w))
                continue;
            visited.insert(w);
            const QVariant nf = w->property("noiseFloorDbm");
            if (!nf.isValid())
                continue;   // not a spectrum — property absent
            QJsonObject o;
            o[QStringLiteral("panIndex")] = w->property("panIndex").toInt();
            o[QStringLiteral("visible")]  = w->isVisible();
            if (nf.toDouble() > -500.0)
                o[QStringLiteral("noiseFloorDbm")] = nf.toDouble();
            const QVariant df = w->property("displayFloorDbm");
            if (df.isValid() && df.toDouble() > -500.0)
                o[QStringLiteral("displayFloorDbm")] = df.toDouble();
            arr.append(o);
        }
    }
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("floors"), arr}};
}

QJsonObject AutomationServer::doGrab(const QString& target, const QString& path) const
{
    QWidget* w = resolveWidget(target);
    if (!w) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"),
                            QStringLiteral("widget not found: ") + target}};
    }
    return saveWidgetGrab(w, target, path);
}

// One JSON object per gauge. gaugeValue is what was last set; gaugeFraction
// is what is actually painted, and the two disagree for the whole length of a
// ballistics animation -- a monitor that reads only the former will report a
// settled meter while the bar is still travelling (#3845).
static QJsonObject gaugeStateOf(QWidget* w, const QString& name)
{
    QJsonObject o;
    o[QStringLiteral("target")]   = name;
    o[QStringLiteral("label")]    = w->property("gaugeLabel").toString();
    o[QStringLiteral("unit")]     = w->property("gaugeUnit").toString();
    o[QStringLiteral("value")]    = w->property("gaugeValue").toDouble();
    o[QStringLiteral("fraction")] = w->property("gaugeFraction").toDouble();
    o[QStringLiteral("peak")]     = w->property("gaugePeak").toDouble();
    o[QStringLiteral("peakHeld")] = w->property("gaugePeakEnabled").toBool();
    QJsonObject range;
    range[QStringLiteral("min")]         = w->property("gaugeMin").toDouble();
    range[QStringLiteral("max")]         = w->property("gaugeMax").toDouble();
    range[QStringLiteral("redStart")]    = w->property("gaugeRedStart").toDouble();
    range[QStringLiteral("yellowStart")] = w->property("gaugeYellowStart").toDouble();
    o[QStringLiteral("range")] = range;
    o[QStringLiteral("visible")] = w->isVisible();
    return o;
}

QJsonObject AutomationServer::doGauge(const QString& target) const
{
    // A gauge is identified by carrying the published state, not by class:
    // HGauge has no Q_OBJECT, so there is nothing to qobject_cast to, and a
    // future meter that publishes the same properties should answer here too.
    const auto isGauge = [](QWidget* w) {
        return w->property("gaugeLabel").isValid();
    };

    if (!target.isEmpty()) {
        QWidget* w = resolveWidget(target);
        if (!w)
            return err(QStringLiteral("widget not found: ") + target);
        if (!isGauge(w))
            return err(QStringLiteral("not a gauge: ") + target
                       + QStringLiteral(" (") + shortClassName(w) + QLatin1Char(')'));
        QJsonObject o = gaugeStateOf(w, target);
        o[QStringLiteral("ok")] = true;
        o[QStringLiteral("class")] = shortClassName(w);
        return o;
    }

    // No target: every gauge currently constructed, named by whatever a
    // driver could address it by. Accessible name first -- the object name is
    // often unset on these, and the accessible name is what the a11y tree and
    // the invoke verb already use.
    QJsonArray all;
    const auto widgets = QApplication::allWidgets();
    for (QWidget* w : widgets) {
        if (!w || !isGauge(w)) continue;
        QString name = w->accessibleName();
        if (name.isEmpty()) name = w->objectName();
        if (name.isEmpty()) name = shortClassName(w);
        all.append(gaugeStateOf(w, name));
    }
    return QJsonObject{{QStringLiteral("ok"), true},
                       {QStringLiteral("count"), all.size()},
                       {QStringLiteral("gauges"), all}};
}

// Full document for one resolved text view. dumpTree carries only a capped
// prefix (see widgetValue); this is the full-fidelity read a transcript
// assertion needs. Read-only: nothing is set and nothing is keyed. (#5078)
QJsonObject AutomationServer::doGetText(const QString& target) const
{
    QWidget* w = resolveWidget(target);
    if (!w)
        return err(QStringLiteral("widget not found: ") + target);

    // Same meta-object read as widgetValue(): the plainText property exists
    // only on QTextEdit/QPlainTextEdit (and subclasses), so validity is the
    // text-view test and no QtWidgets include is needed (EB2).
    const QVariant plain = w->property("plainText");
    if (!plain.isValid())
        return err(QStringLiteral("not a text view: ") + target
                   + QStringLiteral(" (") + shortClassName(w) + QLatin1Char(')'));
    const QString doc = plain.toString();

    return QJsonObject{{QStringLiteral("ok"), true},
                       {QStringLiteral("target"), target},
                       {QStringLiteral("class"), shortClassName(w)},
                       {QStringLiteral("length"), doc.size()},
                       // Count lines the way the pane shows them: a trailing
                       // newline ends the last line, it does not start another.
                       {QStringLiteral("lines"), doc.isEmpty() ? 0
                            : doc.count(QLatin1Char('\n'))
                              + (doc.endsWith(QLatin1Char('\n')) ? 0 : 1)},
                       {QStringLiteral("text"), doc}};
}

// Capture a specific pan's spectrum surface by SpectrumWidget::panIndex, so a
// driver can grab pan 1 (etc.) in a multi-pan layout instead of always getting
// the first SpectrumWidget. panIndex is read via the meta-object (Q_PROPERTY) so
// core/ stays free of any GUI include. (#3646)
QJsonObject AutomationServer::doGrabPan(const QString& indexStr, const QString& path) const
{
    bool okIdx = false;
    const int index = indexStr.toInt(&okIdx);
    if (!okIdx || index < 0)
        return err(QStringLiteral("grab pan requires a non-negative pan index "
                                  "(e.g. 'grab pan 1')"));

    QJsonArray available;
    QWidget* match = panSpectrumWidgetForIndex(index, &available);
    if (!match) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"),
                            QStringLiteral("no pan with index ") + QString::number(index)},
                           {QStringLiteral("available"), available}};
    }

    QJsonObject r = saveWidgetGrab(match, QStringLiteral("pan") + QString::number(index), path);
    if (r.value(QStringLiteral("ok")).toBool())
        r[QStringLiteral("panIndex")] = index;
    return r;
}

// Capture the whole visible pan applet by index, not just the raw GPU surface.
// This is the screenshot agents usually want for UI overlays: VFO flags,
// side buttons, and child widgets are painted above the SpectrumWidget and are
// therefore absent from `grab pan`, which intentionally returns only the
// QRhiWidget framebuffer.
QJsonObject AutomationServer::doGrabPanVisible(const QString& indexStr,
                                               const QString& path) const
{
    bool okIdx = false;
    const int index = indexStr.toInt(&okIdx);
    if (!okIdx || index < 0) {
        return err(QStringLiteral("grab pan-visible requires a non-negative pan index "
                                  "(e.g. 'grab pan-visible 1')"));
    }

    QJsonArray available;
    QWidget* spectrum = panSpectrumWidgetForIndex(index, &available);
    if (!spectrum) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"),
                            QStringLiteral("no pan with index ") + QString::number(index)},
                           {QStringLiteral("available"), available}};
    }

    QWidget* applet = panadapterAppletForSpectrum(spectrum);
    if (!applet) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"),
                            QStringLiteral("pan ") + QString::number(index)
                                + QStringLiteral(" has no PanadapterApplet ancestor")}};
    }

    QJsonObject r = saveWidgetGrab(applet,
                                   QStringLiteral("pan-visible") + QString::number(index),
                                   path);
    if (r.value(QStringLiteral("ok")).toBool()) {
        r[QStringLiteral("panIndex")] = index;
        r[QStringLiteral("surfaceClass")] = shortClassName(spectrum);
    }
    return r;
}

// Shared tail for grab / grab pan: read the widget back to a PNG (framebuffer
// readback for the GPU panadapter) and describe the result. `label` names the
// default temp file and is echoed as `target`.
QJsonObject AutomationServer::saveWidgetGrab(QWidget* w, const QString& label,
                                             const QString& path) const
{
    const QImage img = grabWidget(w);
    if (img.isNull()) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"),
                            QStringLiteral("grab produced an empty image for ") + label}};
    }

    QString outPath = path;
    if (outPath.isEmpty()) {
        QString safe = label;
        safe.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_.-]")),
                     QStringLiteral("_"));
        outPath = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                      .filePath(QStringLiteral("aether-grab-") + safe + QStringLiteral(".png"));
    }

    if (!img.save(outPath, "PNG")) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"),
                            QStringLiteral("failed to write PNG: ") + outPath}};
    }

    const qint64 bytes = QFileInfo(outPath).size();
    qCInfo(lcAutomation).noquote()
        << "grabbed" << shortClassName(w) << "->" << outPath
        << QStringLiteral("(%1x%2, %3 bytes)").arg(img.width()).arg(img.height()).arg(bytes);

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("target"), label},
        {QStringLiteral("class"), shortClassName(w)},
        {QStringLiteral("path"), outPath},
        {QStringLiteral("width"), img.width()},
        {QStringLiteral("height"), img.height()},
        {QStringLiteral("bytes"), bytes},
    };
}

QWidget* AutomationServer::resolveWidget(const QString& target)
{
    const QWidgetList tops = QApplication::topLevelWidgets();

    // VFO shortcuts: "vfo slice 1" resolves the flag for slice 1, and
    // "vfo 1" resolves the first flag inside pan index 1. The slice form is
    // preferred when a pan contains multiple VFOs.
    if (QWidget* vfo = resolveVfoSelector(target)) {
        return vfo;
    }

    static const QRegularExpression panScopeRe(
        QStringLiteral("^pan(?:-visible)?(?:\\s+|:)(\\d+)/(.*)$"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch panScopeMatch =
        panScopeRe.match(target.trimmed());
    if (panScopeMatch.hasMatch()) {
        bool okIndex = false;
        const int panIndex = panScopeMatch.captured(1).toInt(&okIndex);
        const QString inner = panScopeMatch.captured(2);
        if (okIndex && !inner.isEmpty()) {
            if (QWidget* spectrum = panSpectrumWidgetForIndex(panIndex)) {
                if (QWidget* applet = panadapterAppletForSpectrum(spectrum)) {
                    if (QWidget* m = resolveWithinScopes({applet}, inner)) {
                        return m;
                    }
                }
            }
        }
    }

    // 0. Scoped target "<scope>/<name>" disambiguates duplicate accessibleNames
    //    across applets — e.g. "RxApplet/AF gain" vs "PanadapterApplet/AF gain",
    //    which both exist and would otherwise both resolve to whichever comes
    //    first in tree order. <scope> matches an ancestor by objectName, class
    //    (short or full), or accessibleName; <name> is resolved within that
    //    subtree. Falls through to flat resolution if it doesn't resolve, so a
    //    literal '/' in a control name still works.
    const int slash = target.indexOf(QLatin1Char('/'));
    if (slash > 0) {
        const QString scope = target.left(slash);
        const QString inner = target.mid(slash + 1);
        QList<QWidget*> scopes;
        for (QWidget* tlw : tops) {
            collectObjectNameMatches(tlw, scope, scopes);
            collectIdentityMatches(tlw, scope, scopes);
        }

        if (QWidget* m = resolveWithinScopes(scopes, inner)) {
            return m;
        }
    }

    // 1. Exact objectName. Duplicate object names exist in hidden menus and
    //    applet clones, so prefer visible/enabled matches but keep hidden
    //    widgets addressable when no visible match exists.
    QList<QWidget*> matches;
    for (QWidget* tlw : tops) {
        collectObjectNameMatches(tlw, target, matches);
    }
    if (QWidget* m = preferredWidget(matches)) {
        return m;
    }
    // 2. Class name or accessibleName (e.g. "SpectrumWidget" for the panadapter).
    matches.clear();
    for (QWidget* tlw : tops) {
        collectIdentityMatches(tlw, target, matches);
    }
    if (QWidget* m = preferredWidget(matches)) {
        return m;
    }
    // 3. Button visible text, last resort (e.g. "Send", "Transmit").
    matches.clear();
    for (QWidget* tlw : tops) {
        collectButtonTextMatches(tlw, target, matches);
    }
    if (QWidget* m = preferredWidget(matches)) {
        return m;
    }
    return nullptr;
}

QJsonObject AutomationServer::doInvoke(const QString& target, const QString& action,
                                       const QString& value)
{
    QWidget* w = resolveWidget(target);
    if (!w) {
        // An open menu wins (it carries live geometry for a real mouse trigger);
        // otherwise reach the action in a CLOSED menu bar so menu-launched
        // dialogs and Zoom are drivable without first popping the menu. (#3646)
        ResolvedAction resolved = resolveVisibleAction(target);
        if (!resolved.action)
            resolved = resolveMenuBarAction(target);
        QAction* menuAction = resolved.action;
        QMenu* menu = resolved.menu;
        if (!menuAction) {
            return err(QStringLiteral("widget or menu action not found: ") + target);
        }

        if (menuAction->isSeparator()) {
            return err(QStringLiteral("action '") + target + QStringLiteral("' is a separator"));
        }
        if (!menuAction->isEnabled()) {
            return err(QStringLiteral("action '") + target + QStringLiteral("' is disabled"));
        }

        const bool transmitAction = isTransmitAction(menuAction, menu);
        if (transmitAction && !m_txAllowed) {
            qCWarning(lcAutomation).noquote()
                << "BLOCKED transmit-related QAction invoke on" << target;
            return err(QStringLiteral("blocked: '") + target
                       + QStringLiteral("' is a transmit-keying action (TX-safety guard). "
                                        "Enable \"Allow TX via MCP\" in Radio Setup → Network "
                                        "(or set AETHER_AUTOMATION_ALLOW_TX=1) to override."));
        }

        if (transmitAction) {
            return invokeTxAction(menuAction, target, action, value);
        }
        QPointer<QAction> actionGuard = menuAction;
        const QString text = actionDisplayText(menuAction);
        const QString data = actionDataText(menuAction);
        bool done = false;
        bool deferred = false;
        if (action == QLatin1String("trigger") || action == QLatin1String("click")
            || action == QLatin1String("toggle")) {
            // Crash safety: a menu action may open a modal dialog whose exec() would re-enter
            // the event loop inside the QLocalSocket read callback, corrupting the notifier
            // and segfaulting later. Defer the trigger to a clean main-loop turn. (#3646)
            QPointer<QAction> ag = menuAction;
            QPointer<QMenu> mg = menu;
            deferInvokeAction([ag, mg]() {
                if (!ag) return;
                // Activate the main window first so a menu action that opens a
                // dialog / pops a menu has a valid active window (avoids the
                // backgrounded null-QWindow popup crash). (#3646 follow-up)
                raiseWindowForPopup(primaryTopLevelWindow());
                triggerMenuAction(ag, mg);
            }, transmitAction);
            done = true;
            deferred = true;
        } else if (action == QLatin1String("setChecked")) {
            if (!menuAction->isCheckable()) {
                return err(QStringLiteral("action '") + target
                           + QStringLiteral("' is not checkable"));
            }
            menuAction->setChecked(parseBool(value));
            done = true;
        } else {
            return err(QStringLiteral("unknown QAction action: ") + action
                       + QStringLiteral(" (use trigger|click|toggle|setChecked)"));
        }

        if (!done) {
            return err(QStringLiteral("failed to invoke QAction: ") + target);
        }
        if (transmitAction && !deferred) {
            markTxBridgeInitiated();
        }

        qCInfo(lcAutomation).noquote()
            << "invoke" << action << "on" << target << "(QAction)";

        QJsonObject r{
            {QStringLiteral("ok"), true},
            {QStringLiteral("target"), target},
            {QStringLiteral("class"), QStringLiteral("QAction")},
            {QStringLiteral("action"), action},
        };
        if (!text.isEmpty()) {
            r[QStringLiteral("text")] = text;
        }
        if (!data.isEmpty()) {
            r[QStringLiteral("data")] = data;
        }
        if (deferred) {
            // The trigger runs on the next main-loop turn (it may open a modal
            // dialog), so any post-state must be re-read (dumpTree / menu list)
            // rather than trusted from this synchronous reply.
            r[QStringLiteral("deferred")] = true;
        } else if (actionGuard) {
            const QString nv = actionValue(actionGuard);
            if (!nv.isNull()) {
                r[QStringLiteral("newValue")] = nv;
            }
        }
        return r;
    }

    if (!w->isVisible()) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"),
                            QStringLiteral("refused: '") + target
                                + QStringLiteral("' is not visible")},
                           {QStringLiteral("hidden"), true},
                           {QStringLiteral("class"), shortClassName(w)}};
    }

    // Refuse to drive a disabled control. Qt's setValue()/setChecked() still
    // mutate a disabled widget, so without this the bridge would report a happy
    // newValue while the radio never sees the change (the control is greyed out
    // for a reason — wrong mode, not connected, etc.). Surfacing it as an error
    // turns a silent no-op into an explicit, assertable signal. (#3646)
    if (!w->isEnabled()) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"),
                            QStringLiteral("refused: '") + target
                                + QStringLiteral("' is disabled — the radio won't accept the change")},
                           {QStringLiteral("disabled"), true},
                           {QStringLiteral("class"), shortClassName(w)}};
    }

    if (hasAnalyzerRfInChain(w)) {
        return err(QStringLiteral("Use lab sweep for analyzer RF; generic UI automation cannot confirm physical isolation"));
    }

    // TX-safety guard — never key a live radio from the test bridge unless the
    // operator has explicitly opted in. (#3646 Phase 1 safety requirement.)
    const bool transmitControl = isTransmitControl(w);
    if (transmitControl && txActionRequiresPermission(w, action, value) && !m_txAllowed) {
        qCWarning(lcAutomation).noquote()
            << "BLOCKED transmit-related invoke on" << target
            << "(" << shortClassName(w) << ")";
        return err(QStringLiteral("blocked: '") + target
                   + QStringLiteral("' is a transmit-keying control (TX-safety guard). "
                                    "Enable \"Allow TX via MCP\" in Radio Setup → Network "
                                    "(or set AETHER_AUTOMATION_ALLOW_TX=1) to override."));
    }

    if (transmitControl) {
        return invokeTxAction(w, target, action, value);
    }

    // Power-ceiling rail (#3646): clamp every TX setpoint (RF/Tune power, the
    // per-band power edits) to AETHER_AUTOMATION_TX_MAX_POWER so automation
    // can't command more power than the connected load can take. Keyed off the
    // marker, not the name, so a renamed or translated setpoint stays bounded
    // (#5851). A wheel notch has no target value to clamp: refused while armed.
    QString effValue = value;
    if (m_txMaxPower >= 0 && isTxSetpointControl(w)) {
        if (action == QLatin1String("wheel")) {
            qCWarning(lcAutomation).noquote()
                << "BLOCKED wheel on TX setpoint" << target << "— power ceiling armed";
            return err(txCeilingBlockedError(
                target, m_txMaxPower,
                QStringLiteral("`invoke '") + target
                    + (qobject_cast<QAbstractSlider*>(w) ? QStringLiteral("' setValue <n>`")
                                                         : QStringLiteral("' setText <n>`"))
                    + QStringLiteral(", which clamps")));
        }
        if (action == QLatin1String("setValue") || action == QLatin1String("setText")
            || action == QLatin1String("editText") || action == QLatin1String("submit")) {
            bool okN = false;
            const int n = value.toInt(&okN);
            if (okN && n > m_txMaxPower) {
                effValue = QString::number(m_txMaxPower);
                qCWarning(lcAutomation).noquote()
                    << "power ceiling: clamped" << target << n << "->" << m_txMaxPower;
            }
        }
    }

    bool done = false;
    bool deferred = false;
    QString selectedRowText;   // selectRow: first-column text of the chosen row
    int     selectedRow = -1;
    if (action == QLatin1String("click") || action == QLatin1String("toggle")) {
        // Crash safety: a click can open a popup menu or modal dialog with a nested event
        // loop; run synchronously inside the QLocalSocket read callback it corrupts
        // socket/window state (SIGSEGV in QWindow::geometry()). Defer to a clean
        // main-loop turn, as the menu-action path does. (#3646)
        if (auto* b = qobject_cast<QAbstractButton*>(w)) {
            const bool useToggle =
                action == QLatin1String("toggle") && b->isCheckable();
            QPointer<QAbstractButton> bg = b;
            QPointer<QWidget> win = b->window();
            deferInvokeAction([bg, win, useToggle]() {
                if (!bg) return;
                // Activate the button's window first so a popup menu it raises
                // has a valid active window (backgrounded automation otherwise
                // segfaults in QWindow::geometry()). (#3646 follow-up)
                raiseWindowForPopup(win);
                if (useToggle) bg->toggle();
                else           bg->click();
            }, transmitControl);
            done = true;
            deferred = true;
        }
    } else if (action == QLatin1String("setChecked")) {
        if (auto* b = qobject_cast<QAbstractButton*>(w); b && b->isCheckable()) {
            b->setChecked(parseBool(value)); done = true;
        }
    } else if (action == QLatin1String("setValue")) {
        bool okNum = false;
        const int n = effValue.toInt(&okNum);
        if (auto* s = qobject_cast<QAbstractSlider*>(w)) {
            if (!okNum) return err(QStringLiteral("setValue needs an integer"));
            s->setValue(n); done = true;
        } else if (auto* sb = qobject_cast<QSpinBox*>(w)) {
            if (!okNum) return err(QStringLiteral("setValue needs an integer"));
            sb->setValue(n); done = true;
        } else if (auto* ds = qobject_cast<QDoubleSpinBox*>(w)) {
            bool okD = false; const double d = effValue.toDouble(&okD);
            if (!okD) return err(QStringLiteral("setValue needs a number"));
            ds->setValue(d); done = true;
        } else if (QAccessibleValueInterface* v = ownValueControl(w)) {
            // What a screen reader sets.
            bool okD = false; const double d = effValue.toDouble(&okD);
            if (!okD) return err(QStringLiteral("setValue needs a number"));
            v->setCurrentValue(d); done = true;
        }
    } else if (action == QLatin1String("wheel")) {
        bool okNum = false;
        const int steps = value.isEmpty() ? 1 : value.toInt(&okNum);
        if (!value.isEmpty() && !okNum) {
            return err(QStringLiteral("wheel needs an integer step count"));
        }
        if (steps == 0 || steps < -1 || steps > 1) {
            return err(QStringLiteral("wheel accepts one notch per call (-1 or 1)"));
        }
        const QPoint pos(w->width() / 2, w->height() / 2);
        const QPoint globalPos = w->mapToGlobal(pos);
        QWheelEvent ev(QPointF(pos), QPointF(globalPos),
                       QPoint(), QPoint(0, steps * 120),
                       Qt::NoButton, Qt::NoModifier,
                       Qt::ScrollUpdate, false);
        QCoreApplication::sendEvent(w, &ev);
        done = true;
    } else if (action == QLatin1String("setText")) {
        if (auto* le = qobject_cast<QLineEdit*>(w)) { le->setText(effValue); done = true; }
    } else if (action == QLatin1String("editText") || action == QLatin1String("commit")) {
        auto* le = qobject_cast<QLineEdit*>(w);
        if (!le || !le->property("aetherAutomationEditCommit").toBool()) {
            return err(QStringLiteral("field has not opted into editText/commit"));
        }
        if (le->isReadOnly()) {
            return err(QStringLiteral("field is read-only"));
        }
        if (action == QLatin1String("editText")) {
            // setText resets modified; only an actual edit arms the owner's
            // editingFinished handler. Empty text is a supported edit.
            if (le->text() != effValue) {
                const QPointer<QLineEdit> edit(le);
                const QString previous = le->text();
                const bool modified = le->isModified();
                le->setText(effValue);
                if (!edit) {
                    return err(QStringLiteral("field was destroyed during edit"));
                }
                edit->setModified(modified || edit->text() != previous);
            }
        } else {
            if (!value.isEmpty()) {
                return err(QStringLiteral("commit takes no value; use editText first"));
            }
            if (!le->hasAcceptableInput()) {
                return err(QStringLiteral("field input is not acceptable"));
            }
            QPointer<QLineEdit> edit = le;
            const QPointer<AutomationServer> self(this);
            const quint64 epoch = m_txPermissionEpoch;
            const QString entered = le->text();
            deferInvokeAction([edit, self, epoch, entered]() {
                if (self && !self->m_readOnly && epoch == self->m_txPermissionEpoch
                    && edit && edit->text() == entered
                    && edit->isVisible() && edit->isEnabled() && !edit->isReadOnly()
                    && edit->hasAcceptableInput()
                    && edit->property("aetherAutomationEditCommit").toBool()) {
                    emit edit->editingFinished();
                }
            }, false);
            deferred = true;
        }
        done = true;
    } else if (action == QLatin1String("submit")) {
        // Commit a line edit: optionally set the value, then fire returnPressed —
        // the signal that actually drives the action (a frequency retune, etc.).
        // setText alone is intentionally side-effect-free, because other
        // bridge-reachable fields (SmartLink login, manual-connect host, DX
        // cluster command) attach irreversible actions to returnPressed; commit
        // must be an explicit, opt-in verb. (#3646 fidelity — item 6)
        if (auto* le = qobject_cast<QLineEdit*>(w)) {
            if (!value.isEmpty()) le->setText(effValue);
            emit le->returnPressed();
            done = true;
        }
    } else if (action == QLatin1String("setCurrentText")) {
        if (auto* cb = qobject_cast<QComboBox*>(w)) {
            const int row = cb->findText(value);
            if (row < 0 && !cb->isEditable()) {
                return err(QStringLiteral("no combo item labeled '%1'").arg(value));
            }
            if (row >= 0) {
                const QModelIndex index = cb->model()->index(row, cb->modelColumn(), cb->rootModelIndex());
                if (!(cb->model()->flags(index) & Qt::ItemIsEnabled)) {
                    return err(QStringLiteral("combo item is disabled"));
                }
            }
            cb->setCurrentText(value);
            done = true;
        }
        else if (auto* tb = qobject_cast<QTabBar*>(w)) {
            // Select a tab by its label — the only way to reach deferred
            // setup-dialog tabs (built on first selection) from the bridge.
            for (int i = 0; i < tb->count(); ++i) {
                if (tb->tabText(i).compare(value, Qt::CaseInsensitive) == 0) {
                    tb->setCurrentIndex(i);
                    done = true;
                    break;
                }
            }
            if (!done)
                return err(QStringLiteral("no tab labeled '%1'").arg(value));
        } else if (auto* view = qobject_cast<QAbstractItemView*>(w)) {
            QAbstractItemModel* model = view->model();
            if (!model) {
                return err(QStringLiteral("view has no model"));
            }

            std::function<QModelIndex(const QModelIndex&)> findItem;
            findItem = [&](const QModelIndex& parent) -> QModelIndex {
                const int rows = model->rowCount(parent);
                for (int row = 0; row < rows; ++row) {
                    const QModelIndex index = model->index(row, 0, parent);
                    if ((model->flags(index) & Qt::ItemIsSelectable)
                        && model->data(index, Qt::DisplayRole).toString()
                            .compare(value, Qt::CaseInsensitive) == 0) {
                        return index;
                    }
                    const QModelIndex childMatch = findItem(index);
                    if (childMatch.isValid()) {
                        return childMatch;
                    }
                }
                return {};
            };

            const QModelIndex match = findItem({});
            if (!match.isValid()) {
                return err(QStringLiteral("no item labeled '%1'").arg(value));
            }
            view->setCurrentIndex(match);
            view->scrollTo(match, QAbstractItemView::PositionAtCenter);
            done = true;
        }
    } else if (action == QLatin1String("setCurrentIndex")) {
        if (auto* cb = qobject_cast<QComboBox*>(w)) {
            bool valid = false;
            const int row = value.toInt(&valid);
            if (!valid || row < -1 || row >= cb->count()) {
                return err(QStringLiteral("combo index is out of range"));
            }
            const QModelIndex index = cb->model()->index(row, cb->modelColumn(), cb->rootModelIndex());
            if (row >= 0 && !(cb->model()->flags(index) & Qt::ItemIsEnabled)) {
                return err(QStringLiteral("combo item is disabled"));
            }
            cb->setCurrentIndex(row);
            done = true;
        }
        else if (auto* tb = qobject_cast<QTabBar*>(w)) { tb->setCurrentIndex(value.toInt()); done = true; }
    } else if (action == QLatin1String("selectRow")) {
        // Select a whole row in an item view (QTableWidget / QTreeWidget /
        // QListWidget / any QAbstractItemView) so the dialog's row-scoped
        // buttons (Tune / Edit / Remove / Disable) — which read the view's
        // current row or selection — become drivable. invoke click on those
        // buttons was useless without first selecting a row. (#3918)
        if (auto* view = qobject_cast<QAbstractItemView*>(w)) {
            QAbstractItemModel* m = view->model();
            if (!m) return err(QStringLiteral("view has no model"));
            bool okRow = false;
            const int row = value.toInt(&okRow);
            if (!okRow) return err(QStringLiteral("selectRow needs an integer row index"));
            const int rows = m->rowCount();
            if (row < 0 || row >= rows)
                return err(QStringLiteral("row %1 out of range [0,%2)")
                               .arg(row).arg(rows));
            const QModelIndex first = m->index(row, 0);
            const int lastCol = m->columnCount() > 0 ? m->columnCount() - 1 : 0;
            const QModelIndex last = m->index(row, lastCol);
            // Set both the current index and a full-row selection so handlers
            // that read currentRow()/currentItem() AND those that read
            // selectedItems()/selectionModel() all see the choice.
            if (QItemSelectionModel* sm = view->selectionModel())
                sm->select(QItemSelection(first, last),
                           QItemSelectionModel::ClearAndSelect
                               | QItemSelectionModel::Rows);
            view->setCurrentIndex(first);
            view->scrollTo(first);
            selectedRow = row;
            selectedRowText = m->data(first, Qt::DisplayRole).toString();
            done = true;
        }
    } else if (action == QLatin1String("showPopup")
               || action == QLatin1String("hidePopup")) {
        // Hold a combo's drop-down open under bridge control so a follow-up
        // grab_widget can land on it. clickAt opens the popup but it is gone
        // before the next call arrives, and the never-shown sibling
        // QComboBoxPrivateContainers all tie at hidden rank, so a grab by
        // class picks an arbitrary sliver. Deferred to a clean main-loop turn
        // for the same reason as showMenu: showing a native popup window from
        // inside the socket-read callback re-enters the platform event loop.
        // The container is named so grab_widget has an unambiguous target —
        // objectName is stage 1 of resolution, ahead of class matching. (#5080)
        if (auto* cb = qobject_cast<QComboBox*>(w)) {
            const bool show = (action == QLatin1String("showPopup"));
            // QComboBox::showPopup() is a no-op on an empty combo: nothing
            // would open, no Hide would ever fire, and a name set anyway
            // would stick to a hidden container for good. Refuse up front so
            // the caller gets an error instead of ok/deferred + a stale grab.
            if (show && cb->count() == 0)
                return err(QStringLiteral("combo '") + target
                           + QStringLiteral("' has no items: showPopup would be a no-op"));
            QPointer<QComboBox> cbg = cb;
            QPointer<QWidget> win = cb->window();
            QTimer::singleShot(0, qApp, [cbg, win, show]() {
                if (!cbg) return;
                if (!show) {
                    // The name is dropped by ComboPopupNameReset on the
                    // container's Hide (installed when the popup was named),
                    // so no explicit clear here — and deliberately no
                    // cbg->view() either: view() lazily CREATES the container
                    // for a combo whose popup never existed. (#5080)
                    cbg->hidePopup();
                    return;
                }
                if (win && win->isVisible()) {   // give the popup a realized anchor
                    win->raise();
                    win->activateWindow();
                }
                cbg->showPopup();
                if (QWidget* v = cbg->view()) {
                    // Name it only if it actually opened: the name must be
                    // true of an OPEN list and nothing else (#5080).
                    if (QWidget* c = v->window(); c && c->isVisible()) {
                        // Exactly one holder: a second showPopup while
                        // another combo's list is still up would otherwise
                        // leave two widgets answering to the name, and
                        // resolution would return whichever it finds first.
                        for (QWidget* old : QApplication::allWidgets())
                            if (old != c && old->objectName()
                                                == QLatin1String("aetherComboPopup"))
                                old->setObjectName(QString());
                        c->setObjectName(QStringLiteral("aetherComboPopup"));
                        // The popup also closes on its own (item pick, Esc,
                        // click-away, focus loss). Clear the name on that hide
                        // too, so the name is only ever true of an OPEN list.
                        // One-shot: the filter removes itself after firing.
                        c->installEventFilter(new ComboPopupNameReset(c));
                    }
                }
            });
            done = true;
            deferred = true;
        }
    } else {
        return err(QStringLiteral("unknown action: ") + action);
    }

    if (!done)
        return err(QStringLiteral("action '") + action + QStringLiteral("' not applicable to ")
                   + shortClassName(w));
    if (transmitControl && !deferred) {
        markTxBridgeInitiated();
    }

    qCInfo(lcAutomation).noquote()
        << "invoke" << action << "on" << target << "(" << shortClassName(w) << ")";

    QJsonObject r{
        {QStringLiteral("ok"), true},
        {QStringLiteral("target"), target},
        {QStringLiteral("class"), shortClassName(w)},
        {QStringLiteral("action"), action},
    };
    if (deferred) {
        // click/toggle run on the next main-loop turn (they may open a popup or
        // dialog), so any post-state must be re-read (get / dumpTree) rather than
        // trusted from this synchronous reply.
        r[QStringLiteral("deferred")] = true;
    } else if (selectedRow >= 0) {
        // selectRow: echo the chosen row + its first-column text so the driver
        // can confirm the right entry is selected before firing a row action.
        r[QStringLiteral("selectedRow")] = selectedRow;
        if (!selectedRowText.isEmpty())
            r[QStringLiteral("selectedRowText")] = selectedRowText;
    } else {
        const QString nv = widgetValue(w);   // round-trip confirmation
        if (!nv.isNull())
            r[QStringLiteral("newValue")] = nv;
    }
    return r;
}

void AutomationServer::setClockModel(AetherClockModel* model)
{
    m_clockModel = model;
}

void AutomationServer::setRadioModel(RadioModel* model)
{
    const QPointer<AutomationServer> self(this);
    const QPointer<RadioModel> target(model);
    const bool changed = m_radioModel != model;
    if (changed) {
        const quint64 revision = ++m_stationScheduleRevision;
        disconnect(m_stationConnection);
        restoreStation();
        if (!self || m_stationScheduleRevision != revision) { return; }
        forceUnkey("automation radio model changed");
        if (!self || m_stationScheduleRevision != revision) {
            return;
        }
    }
    if (m_meterWindowActive) {
        sampleMeterWindow();
        m_meterWindowActive = false;
        m_meterWindowTimer->stop();
        disconnect(m_meterWindowSamples);
    }
    if (m_radioModel != target || !m_memoryAutomation) {
        delete m_memoryAutomation.data();
        if (target) { m_memoryAutomation = new MemoryAutomation(*target, target); }
    }
    m_radioModel = target;
    if (changed && m_server && target) {
        m_stationConnection = connect(target, &RadioModel::connectionStateChanged, this,
                                      &AutomationServer::onStationConnectionState);
        onStationConnectionState(target->isConnected());
    }
}

QJsonObject AutomationServer::doMeterWindow(const QString& action, const QString& value)
{
    if (action == QLatin1String("start")) {
        if (!m_radioModel || !m_radioModel->isConnected()) {
            return err(QStringLiteral("meterwindow requires a connected radio"));
        }
        if (m_meterWindowActive) {
            return err(QStringLiteral("meterwindow already active; stop it before restarting"));
        }
        bool valid = true;
        const int durationMs = value.isEmpty() ? 5000 : value.toInt(&valid);
        if (!valid || durationMs < 1 || durationMs > 60000) {
            return err(QStringLiteral("meterwindow duration must be 1..60000 ms"));
        }
        m_meterWindow.start(QDateTime::currentMSecsSinceEpoch(), durationMs);
        m_meterWindowStarted = true;
        m_meterWindowActive = true;
        if (!m_meterWindowTimer) {
            m_meterWindowTimer = new QTimer(this);
            m_meterWindowTimer->setInterval(20);
            connect(m_meterWindowTimer, &QTimer::timeout, this, &AutomationServer::sampleMeterWindow);
        }
        m_meterWindowSamples = connect(&m_radioModel->meterModel(), &MeterModel::meterUpdated,
            this, [this](int index, float value) {
                if (!m_meterWindowActive || !m_radioModel) {
                    return;
                }
                const qint64 now = QDateTime::currentMSecsSinceEpoch();
                const MeterModel& model = m_radioModel->meterModel();
                if (const MeterDef* def = model.meterDef(index)) {
                    m_meterWindow.observe(*def, model.valueUpdatedAtMs(index), value, now);
                }
                if (m_meterWindow.expired(now)) {
                    sampleMeterWindow();
                }
            });
        sampleMeterWindow();
        if (m_meterWindowActive) {
            m_meterWindowTimer->start();
        }
    } else if (action == QLatin1String("status") || action == QLatin1String("stop")) {
        if (!m_meterWindowStarted) {
            return err(QStringLiteral("no meter observation window has been started"));
        }
        sampleMeterWindow();
        if (action == QLatin1String("stop")) {
            m_meterWindowActive = false;
            m_meterWindowTimer->stop();
            disconnect(m_meterWindowSamples);
        }
    } else {
        return err(QStringLiteral("meterwindow requires start, status, or stop"));
    }
    QJsonObject result = m_meterWindow.snapshot();
    result.insert(QStringLiteral("ok"), true);
    result.insert(QStringLiteral("active"), m_meterWindowActive);
    return result;
}

void AutomationServer::sampleMeterWindow()
{
    if (!m_meterWindowActive) {
        return;
    }
    if (!m_radioModel) {
        m_meterWindowActive = false;
        m_meterWindowTimer->stop();
        disconnect(m_meterWindowSamples);
        return;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const MeterModel& model = m_radioModel->meterModel();
    for (int index : model.definedIndices()) {
        if (const MeterDef* def = model.meterDef(index)) {
            m_meterWindow.observe(*def, model.valueUpdatedAtMs(index), model.value(index), now);
        }
    }
    if (m_meterWindow.expired(now) || !m_radioModel->isConnected()) {
        m_meterWindowActive = false;
        m_meterWindowTimer->stop();
        disconnect(m_meterWindowSamples);
    }
}

void AutomationServer::setAudioEngine(AudioEngine* audio)
{
    m_audioEngine = audio;
}

void AutomationServer::setQsoRecorder(QsoRecorder* recorder)
{
    m_qsoRecorder = recorder;
}

namespace {
// AetherClock model snapshot for "get clock" (PRD-A: bridge exposure).
QJsonObject clockSnapshot(const AetherClockModel* m)
{
    return QJsonObject{
        {QStringLiteral("state"), m->state()},
        {QStringLiteral("stateName"), m->stateName()},
        {QStringLiteral("station"), m->station()},
        {QStringLiteral("stationName"), m->stationName()},
        {QStringLiteral("decodedUtc"),
         m->decodedUtc().isValid()
             ? m->decodedUtc().toUTC().toString(Qt::ISODateWithMs)
             : QString{}},
        {QStringLiteral("offsetMs"), m->offsetMs()},
        {QStringLiteral("lockQuality"), m->lockQuality()},
        {QStringLiteral("sliceId"), m->sliceId()},
        {QStringLiteral("gpsTimeAvailable"), m->gpsTimeAvailable()},
        // WS-7 acquisition telemetry (additive — existing consumers see the
        // original keys unchanged). delayEstMs is NaN when the decoder has no
        // estimate; QJsonValue maps NaN to null.
        {QStringLiteral("toneSnrDb"), m->toneSnrDb()},
        {QStringLiteral("pwmContrast"), m->pwmContrast()},
        {QStringLiteral("toneDetected"), m->toneDetected()},
        {QStringLiteral("phaseLocked"), m->phaseLocked()},
        {QStringLiteral("delayEstMs"), m->delayEstMs()},
        {QStringLiteral("anchored"), m->anchored()},
        {QStringLiteral("badFrameStreak"), m->badFrameStreak()},
        {QStringLiteral("classifiedPct"), m->classifiedPct()},
        {QStringLiteral("framesInWindow"), m->framesInWindow()},
        {QStringLiteral("windowSize"), m->windowSize()},
        {QStringLiteral("voteQuality"), m->voteQuality()},
        {QStringLiteral("refusalReason"), m->refusalReason()},
        {QStringLiteral("refusalName"), m->refusalName()},
    };
}
} // namespace

QJsonObject AutomationServer::doGet(const QString& model, const QString& selector,
                                    const QString& property) const
{
    if (model == QLatin1String("audio")) {
        AudioEngine* audio = m_audioEngine;
        if (!audio) {
            return err(QStringLiteral("no audio engine available"));
        }
        bool snapshotOk = false;
        QJsonObject data = audioSnapshotOnObjectThread(audio, &snapshotOk);
        if (!snapshotOk) {
            return err(QStringLiteral("audio engine snapshot unavailable"));
        }
        if (!property.isEmpty()) {
            if (!data.contains(property)) {
                return err(QStringLiteral("unknown property '") + property
                           + QStringLiteral("' for audio"));
            }
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("model"), model},
                               {QStringLiteral("property"), property},
                               {QStringLiteral("value"), data.value(property)}};
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("model"), model},
                           {QStringLiteral("audio"), data}};
    }
    if (model == QLatin1String("dsp")) {
        AudioEngine* audio = m_audioEngine;
        if (!audio)
            return err(QStringLiteral("no audio engine available"));
        bool snapshotOk = false;
        QJsonObject data = dspSnapshotOnObjectThread(audio, &snapshotOk);
        if (!snapshotOk)
            return err(QStringLiteral("dsp snapshot unavailable"));
        // Merge client-side DSP tuning state. NR2 owns one versioned settings
        // object; the remaining DSPs still use their established keys.
        AppSettings& s = AppSettings::instance();
        const Nr2SettingsModel::Config nr2 =
            Nr2SettingsModel::instance().config();
        QJsonObject tuning = data.value(QStringLiteral("tuning")).toObject();
        tuning[QStringLiteral("nr2")] = QJsonObject{
            {QStringLiteral("gainMax"), nr2.gainMax},
            {QStringLiteral("gainFloor"), nr2.gainFloor},
            {QStringLiteral("gainSmooth"), nr2.gainSmooth},
            {QStringLiteral("qspp"), nr2.qspp},
            {QStringLiteral("gainMethod"), nr2.gainMethod},
            {QStringLiteral("npeMethod"), nr2.npeMethod},
            {QStringLiteral("aeFilter"), nr2.aeFilter},
        };
        tuning[QStringLiteral("nr4")] = QJsonObject{
            {QStringLiteral("reductionDb"),  s.value("NR4ReductionAmount", "100").toFloat()},
            {QStringLiteral("smoothing"),    s.value("NR4SmoothingFactor", "0").toFloat()},
            {QStringLiteral("whitening"),    s.value("NR4WhiteningFactor", "0").toFloat()},
            {QStringLiteral("maskingDepth"), s.value("NR4MaskingDepth", "50").toFloat()},
            {QStringLiteral("suppression"),  s.value("NR4SuppressionStrength", "50").toFloat()},
            {QStringLiteral("noiseMethod"),  s.value("NR4NoiseEstimationMethod", "0").toInt()},
            {QStringLiteral("adaptiveNoise"),
                s.value("NR4AdaptiveNoise", "True").toString() == QLatin1String("True")},
        };
        QJsonObject dfnr = tuning.value(QStringLiteral("dfnr")).toObject();
        dfnr[QStringLiteral("postFilterBeta")] =
            s.value("DfnrPostFilterBeta", "0.0").toFloat();
        tuning[QStringLiteral("dfnr")] = dfnr;
        data[QStringLiteral("tuning")] = tuning;
        // The BACKEND's DSP configuration, as opposed to the client-side chain in `data`,
        // to catch controls that never reach the DSP. Each entry names its `chain` (a
        // backend may run several, e.g. HL2: WDSP RX, WDSP TXA TX) and its
        // `level`: `channel-config`, `dsp-config`, or `not-configured`. Must be merged
        // BEFORE the property branch below, or `property=backend` (the only form
        // assert_state/wait_for use) can't see it. (#5401)
        if (m_radioModel) {
            if (IRadioBackend* backend = m_radioModel->backend()) {
                const QVariantList chains = backend->dspChains();
                if (!chains.isEmpty()) {
                    data[QStringLiteral("backend")] = QJsonObject{
                        {QStringLiteral("family"),
                         m_radioModel->family()},
                        {QStringLiteral("chains"),
                         QJsonArray::fromVariantList(chains)}};
                }
            }
        }
        if (!property.isEmpty()) {
            if (!data.contains(property)) {
                return err(QStringLiteral("unknown property '") + property
                           + QStringLiteral("' for dsp"));
            }
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("model"), model},
                               {QStringLiteral("property"), property},
                               {QStringLiteral("value"), data.value(property)}};
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("model"), model},
                           {QStringLiteral("dsp"), data}};
    }
    if (model == QLatin1String("hostnb")) {
        // The host-side noise blanker read from the BACKEND, not SliceModel: `get slice`
        // nb reflects the operator's click, so it can't prove the intent reached a WDSP
        // blanker that has no wire traffic.
        RadioModel* radio = m_radioModel;
        if (!radio)
            return err(QStringLiteral("no radio model available"));
        if (!radio->backendCapabilities().hasHostNoiseBlanker) {
            // Refused rather than answered empty, for the reason doFreqCal
            // refuses on a self-calibrating radio: an empty success is a test
            // that passes against a radio where the question is meaningless.
            return err(QStringLiteral(
                "hostnb: this radio does not run a host-side noise blanker "
                "(its blanker, if any, is the radio's own — see get slice nb)"));
        }
        IRadioBackend* backend = radio->backend();
        if (!backend)
            return err(QStringLiteral("no backend attached"));
        // Same synchronous-extension contract doCiv documents: the backend answers
        // inside invokeExtension, so a direct connection lands before the call
        // returns, and anything that does not answer is reported as unsupported
        // rather than as an empty success.
        bool answered = false;
        bool failed = false;
        QVariant payload;
        QString failure;
        const quint64 rid = ++m_extensionRequestId;
        auto okConn = connect(backend, &IRadioBackend::extensionResult, this,
                              [&](quint64 id, const QVariant& v) {
            if (id != rid) return;
            answered = true;
            payload = v;
        }, Qt::DirectConnection);
        auto errConn = connect(backend, &IRadioBackend::extensionError, this,
                               [&](quint64 id, const QString& msg) {
            if (id != rid) return;
            answered = true;
            failed = true;
            failure = msg;
        }, Qt::DirectConnection);
        backend->invokeExtension(radio->backendCapabilities().family, QStringLiteral("nb.get"),
                                 rid, QVariant());
        disconnect(okConn);
        disconnect(errConn);
        if (!answered)
            return err(QStringLiteral("this backend does not implement nb.get"));
        if (failed)
            return err(failure);
        const QJsonObject data =
            QJsonValue::fromVariant(payload).toObject();
        if (!property.isEmpty()) {
            if (!data.contains(property))
                return err(QStringLiteral("unknown property '") + property
                           + QStringLiteral("' for hostnb"));
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("model"), model},
                               {QStringLiteral("property"), property},
                               {QStringLiteral("value"), data.value(property)}};
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("model"), model},
                           {QStringLiteral("hostnb"), data}};
    }
    if (model == QLatin1String("clients")) {
        // #3977: the multi-session forensics snapshot — who is connected to
        // the radio, which sessions have written OUR pans' dBm range, and
        // which stale predecessors we have evicted. `get pans` shows the
        // symptom (minDbm drifting); this shows the culprit.
        RadioModel* radio = m_radioModel;
        if (!radio) {
            return err(QStringLiteral("no radio model available"));
        }
        QJsonArray clients;
        const auto& infoMap = radio->clientInfoMap();
        for (auto it = infoMap.cbegin(); it != infoMap.cend(); ++it) {
            clients.append(QJsonObject{
                {QStringLiteral("handle"),
                 QStringLiteral("0x") + QString::number(it.key(), 16)},
                {QStringLiteral("clientId"), it.value().clientId},
                {QStringLiteral("station"), it.value().station},
                {QStringLiteral("program"), it.value().program},
                {QStringLiteral("source"), it.value().source},
                {QStringLiteral("isUs"), it.key() == radio->ourClientHandle()},
            });
        }
        QJsonArray foreign;
        const auto& writes = radio->foreignPanWrites();
        for (auto it = writes.cbegin(); it != writes.cend(); ++it) {
            foreign.append(QJsonObject{
                {QStringLiteral("handle"),
                 QStringLiteral("0x") + QString::number(it.key(), 16)},
                {QStringLiteral("dbmWrites"), it.value().count},
                {QStringLiteral("lastPanId"), it.value().panId},
                {QStringLiteral("lastMs"), it.value().lastMs},
                {QStringLiteral("evicted"),
                 radio->evictedPredecessorHandles().contains(it.key())},
            });
        }
        QJsonArray evicted;
        for (quint32 h : radio->evictedPredecessorHandles()) {
            evicted.append(QStringLiteral("0x") + QString::number(h, 16));
        }
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("model"), model},
            // evictedHandles lists radio-CONFIRMED disconnects only; eviction
            // itself is opt-in (StaleSessionDefense.EvictionEnabled) — when
            // false, strikes are tallied and logged but nothing is disconnected.
            {QStringLiteral("evictionEnabled"), radio->staleSessionEvictionEnabled()},
            {QStringLiteral("ourHandle"),
             QStringLiteral("0x")
                 + QString::number(radio->ourClientHandle(), 16)},
            {QStringLiteral("station"),
             [&] {  // radio-authoritative, falling back to the local intent
                 const QString reported =
                     infoMap.value(radio->ourClientHandle()).station;
                 return reported.isEmpty() ? radio->ourStationName() : reported;
             }()},
            {QStringLiteral("guiClientId"),
             AppSettings::instance().effectiveGuiClientId()},
            {QStringLiteral("guiClientIdTransient"),
             AppSettings::instance().guiClientIdentityIsTransient()},
            {QStringLiteral("clients"), clients},
            {QStringLiteral("foreignPanWrites"), foreign},
            {QStringLiteral("evictedHandles"), evicted}};
    }
    if (model == QLatin1String("dax")) {
        // Centralized DAX RX channel-ownership snapshot (#3305): who holds
        // which channel, the radio-side stream id, and whether a create is in
        // flight — plus each slice's dax assignment. This is the direct
        // assertion surface for DAX/TCI lifecycle tests (storm regression,
        // co-hold survival, grace-window removal) that previously required
        // log-grepping.
        if (!m_radioModel)
            return err(QStringLiteral("no radio model available"));
        auto* ps = m_radioModel->daxReceive();
        if (!ps) { return err(QStringLiteral("no DAX receive source available")); }
        QJsonArray channels;
        for (const auto& c : ps->daxChannelSnapshot()) {
            channels.append(QJsonObject{
                {QStringLiteral("channel"),       c.channel},
                {QStringLiteral("streamId"),      QStringLiteral("0x")
                     + QString::number(c.streamId, 16)},
                {QStringLiteral("createPending"), c.createPending},
                {QStringLiteral("holders"),       QJsonArray::fromStringList(c.holders)},
            });
        }
        QJsonArray iqChannels;
        const auto& iq = m_radioModel->daxIqModel();
        for (int channel = 1; channel <= DaxIqModel::NUM_CHANNELS; ++channel) {
            const auto& stream = iq.stream(channel);
            if (!stream.exists && !iq.createPending(channel)) { continue; }
            iqChannels.append(QJsonObject{
                {QStringLiteral("channel"), channel},
                {QStringLiteral("streamId"), QStringLiteral("0x") + QString::number(stream.streamId, 16)},
                {QStringLiteral("sampleRate"), stream.sampleRate},
                {QStringLiteral("panId"), stream.panId},
                {QStringLiteral("active"), stream.active},
                {QStringLiteral("createPending"), iq.createPending(channel)},
            });
        }
        QJsonArray sliceDax;
        for (const SliceModel* s : m_radioModel->slices()) {
            if (!s) continue;
            sliceDax.append(QJsonObject{
                {QStringLiteral("sliceId"),    s->sliceId()},
                {QStringLiteral("daxChannel"), s->daxChannel()},
            });
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("model"), model},
                           {QStringLiteral("channels"), channels},
                           {QStringLiteral("iqChannels"), iqChannels},
                           {QStringLiteral("pcmBlocks"), static_cast<qint64>(ps->pcmBlocks())},
                           {QStringLiteral("iqBlocks"), static_cast<qint64>(ps->iqBlocks())},
                           {QStringLiteral("deliveryDrops"), static_cast<qint64>(ps->deliveryDrops())},
                           {QStringLiteral("slices"), sliceDax}};
    }
    if (model == QLatin1String("waveforms")) {
        QJsonArray installed;
        QJsonObject wfp;
        QJsonArray reports;
        if (m_radioModel) {
            const FlexWaveformModel& wf = m_radioModel->flexWaveformModel();
            for (const FlexWaveformEntry& entry : wf.waveforms()) {
                // Environment values may be secrets: the bridge reports keys only.
                QJsonArray envKeys;
                for (const QString& key : entry.environment.keys()) {
                    envKeys.append(key);
                }
                installed.append(QJsonObject{
                    {QStringLiteral("name"), entry.name},
                    {QStringLiteral("version"), entry.version},
                    {QStringLiteral("isContainer"), entry.isContainer},
                    {QStringLiteral("displayName"), entry.displayName()},
                    {QStringLiteral("environmentKeys"), envKeys},
                });
            }
            wfp = QJsonObject{
                {QStringLiteral("seen"), wf.wfpStatusSeen()},
                {QStringLiteral("powered"), wf.wfpPowered()},
                {QStringLiteral("ready"), wf.wfpReady()},
                {QStringLiteral("ipAddress"), wf.wfpIpAddress()},
            };
            for (const QMap<QString, QString>& report : wf.statusReports()) {
                QJsonObject obj;
                for (auto it = report.cbegin(); it != report.cend(); ++it) {
                    obj[it.key()] = it.value();
                }
                reports.append(obj);
            }
        }

        const DigitalVoiceWaveformProcess& process = DigitalVoiceWaveformProcess::instance();
        const QString radioCallsign = m_radioModel ? m_radioModel->callsign() : QString{};
        const QString configurationError =
            DigitalVoiceWaveformSettings::validationError(radioCallsign);
        const QString executable = DigitalVoiceWaveformProcess::resolveExecutablePath(
            DigitalVoiceWaveformSettings::executablePath());
        const DigitalVoiceWaveformMetrics& metrics = process.metrics();
        const qint64 metricsAgeMs = metrics.valid
            ? std::max<qint64>(0, QDateTime::currentMSecsSinceEpoch()
                                     - metrics.timestampMs)
            : 0;
        const qint64 txMetricsAgeMs = metrics.txValid
            ? std::max<qint64>(0, QDateTime::currentMSecsSinceEpoch()
                                     - metrics.txTimestampMs)
            : 0;

        QJsonArray modes;
        const DigitalVoiceModeRegistry& registry = DigitalVoiceModeRegistry::instance();
        for (const DigitalVoiceModeDescriptor& mode
             : DigitalVoiceModeRegistry::supportedModes()) {
            QJsonObject modeSettings;
            if (mode.id == DigitalVoiceModeId::DStar) {
                modeSettings = QJsonObject{
                    {QStringLiteral("myCall"),
                     DigitalVoiceWaveformSettings::effectiveMyCall(radioCallsign)},
                    {QStringLiteral("myCallSuffix"),
                     DigitalVoiceWaveformSettings::myCallSuffix()},
                    {QStringLiteral("urCall"), DigitalVoiceWaveformSettings::urCall()},
                    {QStringLiteral("rpt1"), DigitalVoiceWaveformSettings::rpt1()},
                    {QStringLiteral("rpt2"), DigitalVoiceWaveformSettings::rpt2()},
                    {QStringLiteral("message"), DigitalVoiceWaveformSettings::message()}
                };
            }
            modes.append(QJsonObject{
                {QStringLiteral("id"), mode.settingsId},
                {QStringLiteral("displayName"), mode.displayName},
                {QStringLiteral("radioMode"), mode.radioMode},
                {QStringLiteral("underlyingMode"), mode.underlyingMode},
                {QStringLiteral("waveformName"), mode.waveformName},
                {QStringLiteral("implemented"), true},
                {QStringLiteral("active"), registry.isModeActive(mode.id)},
                {QStringLiteral("settings"), modeSettings}
            });
        }

        QJsonArray rawModeLists;
        int maximumDstrOccurrences = 0;
        if (m_radioModel) {
            const QMap<int, QString> rawLists = m_radioModel->rawSliceModeLists();
            for (auto it = rawLists.cbegin(); it != rawLists.cend(); ++it) {
                int dstrOccurrences = 0;
                QJsonArray rawModes;
                for (const QString& rawMode : it.value().split(
                         QLatin1Char(','), Qt::SkipEmptyParts)) {
                    const QString normalized = rawMode.trimmed();
                    rawModes.append(normalized);
                    if (normalized.compare(QStringLiteral("DSTR"),
                                           Qt::CaseInsensitive) == 0) {
                        ++dstrOccurrences;
                    }
                }
                maximumDstrOccurrences = std::max(
                    maximumDstrOccurrences, dstrOccurrences);
                rawModeLists.append(QJsonObject{
                    {QStringLiteral("sliceId"), it.key()},
                    {QStringLiteral("raw"), it.value()},
                    {QStringLiteral("modes"), rawModes},
                    {QStringLiteral("dstrOccurrences"), dstrOccurrences}
                });
            }
        }

        QJsonObject dstarSnapshot;
        if (m_radioModel) {
            const DStarModel& dstar = m_radioModel->dstarModel();
            const DStarConfiguration config = dstar.configuration(radioCallsign);
            const DStarRouteRequest route =
                DStarModel::routeRequestForConfiguration(config);
            auto originName = [](DStarRouteOrigin origin) {
                return origin == DStarRouteOrigin::Direct
                    ? QStringLiteral("direct") : QStringLiteral("repeater");
            };
            auto destinationName = [](DStarRouteDestination destination) {
                switch (destination) {
                case DStarRouteDestination::LocalCq:
                    return QStringLiteral("localCq");
                case DStarRouteDestination::Station:
                    return QStringLiteral("station");
                case DStarRouteDestination::RepeaterArea:
                    return QStringLiteral("repeaterArea");
                case DStarRouteDestination::Custom:
                    return QStringLiteral("custom");
                }
                return QStringLiteral("custom");
            };
            auto verificationName = [](DStarSerialDevice::Verification verification) {
                switch (verification) {
                case DStarSerialDevice::Verification::Candidate:
                    return QStringLiteral("candidate");
                case DStarSerialDevice::Verification::Probing:
                    return QStringLiteral("probing");
                case DStarSerialDevice::Verification::Verified:
                    return QStringLiteral("verified");
                case DStarSerialDevice::Verification::Unavailable:
                    return QStringLiteral("unavailable");
                }
                return QStringLiteral("candidate");
            };
            QJsonArray serialDevices;
            for (const DStarSerialDevice& device : dstar.serialDevices()) {
                serialDevices.append(QJsonObject{
                    {QStringLiteral("path"), device.path},
                    {QStringLiteral("label"), device.label},
                    {QStringLiteral("score"), device.score},
                    {QStringLiteral("highConfidence"), device.highConfidence},
                    {QStringLiteral("present"), device.present},
                    {QStringLiteral("verification"),
                     verificationName(device.verification)},
                    {QStringLiteral("detail"), device.detail}
                });
            }
            QJsonArray traffic;
            const QList<DStarTrafficEntry>& entries = dstar.traffic();
            const qsizetype first = std::max<qsizetype>(0, entries.size() - 100);
            for (qsizetype i = first; i < entries.size(); ++i) {
                const DStarTrafficEntry& entry = entries.at(i);
                QString direction;
                switch (entry.direction) {
                case DStarTrafficDirection::Receive:
                    direction = QStringLiteral("rx");
                    break;
                case DStarTrafficDirection::Transmit:
                    direction = QStringLiteral("tx");
                    break;
                case DStarTrafficDirection::System:
                    direction = QStringLiteral("system");
                    break;
                }
                traffic.append(QJsonObject{
                    {QStringLiteral("id"), static_cast<double>(entry.id)},
                    {QStringLiteral("direction"), direction},
                    {QStringLiteral("timestampUtc"),
                     entry.timestampUtc.toString(Qt::ISODateWithMs)},
                    {QStringLiteral("sliceId"), entry.sliceId},
                    {QStringLiteral("myCall"), entry.myCall},
                    {QStringLiteral("myCallSuffix"), entry.myCallSuffix},
                    {QStringLiteral("urCall"), entry.urCall},
                    {QStringLiteral("rpt1"), entry.rpt1},
                    {QStringLiteral("rpt2"), entry.rpt2},
                    {QStringLiteral("message"), entry.message},
                    {QStringLiteral("complete"), entry.complete}
                });
            }
            dstarSnapshot = QJsonObject{
                {QStringLiteral("route"), QJsonObject{
                    {QStringLiteral("origin"), originName(route.origin)},
                    {QStringLiteral("destination"),
                     destinationName(route.destination)},
                    {QStringLiteral("accessRepeaterCallsign"),
                     route.accessRepeaterCallsign},
                    {QStringLiteral("accessRepeaterModule"),
                     QString(route.accessRepeaterModule)},
                    {QStringLiteral("destinationCallsign"),
                     route.destinationCallsign},
                    {QStringLiteral("destinationRepeaterModule"),
                     QString(route.destinationRepeaterModule)},
                    {QStringLiteral("urCall"), config.urCall},
                    {QStringLiteral("rpt1"), config.rpt1},
                    {QStringLiteral("rpt2"), config.rpt2}
                }},
                {QStringLiteral("message"), config.message},
                {QStringLiteral("serialDevices"), serialDevices},
                {QStringLiteral("traffic"), traffic},
                {QStringLiteral("trafficCount"), entries.size()}
            };
        }

        const QJsonObject localDigitalVoice{
            {QStringLiteral("available"), QFileInfo(executable).isExecutable()},
            {QStringLiteral("state"), DigitalVoiceWaveformProcess::stateName(process.state())},
            {QStringLiteral("active"), process.isActive()},
            {QStringLiteral("activeMode"), registry.isModeActive(DigitalVoiceModeId::DStar)
                 ? DigitalVoiceModeRegistry::descriptor(DigitalVoiceModeId::DStar).displayName
                 : QString{}},
            {QStringLiteral("activeSliceId"),
             registry.activeSliceId(DigitalVoiceModeId::DStar)},
            {QStringLiteral("status"), process.statusText()},
            {QStringLiteral("lastError"), process.lastError()},
            {QStringLiteral("registrationName"), process.registrationName()},
            {QStringLiteral("registrationVerified"), process.registrationVerified()},
            {QStringLiteral("health"), DigitalVoiceWaveformProcess::healthName(
                 process.health())},
            {QStringLiteral("healthDetail"), process.healthDetail()},
            {QStringLiteral("metricsValid"), metrics.valid},
            {QStringLiteral("txMetricsValid"), metrics.txValid},
            {QStringLiteral("metricsMode"), metrics.mode},
            {QStringLiteral("metricsAgeMs"), metricsAgeMs},
            {QStringLiteral("txMetricsAgeMs"), txMetricsAgeMs},
            {QStringLiteral("rxRateHz"), metrics.rxSampleRateHz},
            {QStringLiteral("vitaGaps"), static_cast<double>(
                 metrics.vitaSequenceGapsTotal)},
            {QStringLiteral("vitaGapsLatest"), static_cast<int>(
                 metrics.vitaSequenceGaps)},
            {QStringLiteral("inferredSourceBlocks"), static_cast<double>(
                 metrics.sourceBlockDeficitsTotal)},
            {QStringLiteral("inferredSourceBlocksLatest"), static_cast<int>(
                 metrics.sourceBlockDeficits)},
            {QStringLiteral("turnaroundMeanUs"), metrics.turnaroundMeanUs},
            {QStringLiteral("turnaroundMaxUs"), static_cast<double>(
                 metrics.turnaroundMaxUs)},
            {QStringLiteral("queueMax"), static_cast<int>(metrics.queueMax)},
            {QStringLiteral("txRateHz"), metrics.txSampleRateHz},
            {QStringLiteral("txVitaGaps"), static_cast<double>(
                 metrics.txVitaSequenceGapsTotal)},
            {QStringLiteral("txVitaGapsLatest"), static_cast<int>(
                 metrics.txVitaSequenceGaps)},
            {QStringLiteral("txNullFrames"), static_cast<double>(
                 metrics.txNullFramesTotal)},
            {QStringLiteral("txNullFramesLatest"), static_cast<int>(
                 metrics.txNullFrames)},
            {QStringLiteral("txPcmClips"), static_cast<double>(
                 metrics.txPcmClipsTotal)},
            {QStringLiteral("txPcmInvalid"), static_cast<double>(
                 metrics.txPcmInvalidTotal)},
            {QStringLiteral("txSendFailures"), static_cast<double>(
                 metrics.txSendFailuresTotal)},
            {QStringLiteral("txQueueMax"), static_cast<int>(metrics.txQueueMax)},
            {QStringLiteral("txTailSamples"), static_cast<int>(
                 metrics.txTailSamples)},
            {QStringLiteral("txTailUs"), static_cast<double>(metrics.txTailUs)},
            {QStringLiteral("txPreRollFrames"), static_cast<int>(
                 metrics.txPreRollFrames)},
            {QStringLiteral("txPreRollDelayMs"), static_cast<int>(
                 metrics.txPreRollDelayMs)},
            {QStringLiteral("txAmbeQueueMax"), static_cast<int>(
                 metrics.txAmbeQueueMax)},
            {QStringLiteral("txAmbeUnderflows"), static_cast<double>(
                 metrics.txAmbeUnderflowsTotal)},
            {QStringLiteral("txAmbeUnderflowsLatest"), static_cast<int>(
                 metrics.txAmbeUnderflows)},
            {QStringLiteral("txAmbeOverflows"), static_cast<double>(
                 metrics.txAmbeOverflowsTotal)},
            {QStringLiteral("txAmbeOverflowsLatest"), static_cast<int>(
                 metrics.txAmbeOverflows)},
            {QStringLiteral("txAmbeSequenceErrors"), static_cast<double>(
                 metrics.txAmbeSequenceErrorsTotal)},
            {QStringLiteral("txAmbeSequenceErrorsLatest"), static_cast<int>(
                 metrics.txAmbeSequenceErrors)},
            {QStringLiteral("txVocoderSubmitFailures"), static_cast<double>(
                 metrics.txVocoderSubmitFailuresTotal)},
            {QStringLiteral("txVocoderSubmitFailuresLatest"), static_cast<int>(
                 metrics.txVocoderSubmitFailures)},
            {QStringLiteral("txVocoderPendingMax"), static_cast<int>(
                 metrics.txVocoderPendingMax)},
            {QStringLiteral("txDrainFrames"), static_cast<int>(
                 metrics.txDrainFrames)},
            {QStringLiteral("txDrainTimeouts"), static_cast<double>(
                 metrics.txDrainTimeoutsTotal)},
            {QStringLiteral("txDrainTimeoutsLatest"), static_cast<int>(
                 metrics.txDrainTimeouts)},
            {QStringLiteral("txDrainDiscardedFrames"), static_cast<double>(
                 metrics.txDrainDiscardedFramesTotal)},
            {QStringLiteral("txDrainDiscardedFramesLatest"), static_cast<int>(
                 metrics.txDrainDiscardedFrames)},
            {QStringLiteral("metricsGeneration"), static_cast<double>(
                 metrics.generation)},
            {QStringLiteral("metricsSequence"), static_cast<double>(
                 metrics.reportSequence)},
            {QStringLiteral("autoStart"), DigitalVoiceWaveformSettings::autoStart()},
            {QStringLiteral("backend"), DigitalVoiceWaveformSettings::backendLabel(
                 DigitalVoiceWaveformSettings::backend())},
            {QStringLiteral("serialPort"), DigitalVoiceWaveformSettings::serialPort()},
            {QStringLiteral("executable"), executable},
            {QStringLiteral("configurationValid"), configurationError.isEmpty()},
            {QStringLiteral("configurationError"), configurationError},
            {QStringLiteral("modes"), modes},
            {QStringLiteral("dstar"), dstarSnapshot}
        };

        QJsonObject data{
            {QStringLiteral("installed"), installed},
            {QStringLiteral("wfp"), wfp},
            {QStringLiteral("statusReports"), reports},
            {QStringLiteral("localDigitalVoice"), localDigitalVoice},
            {QStringLiteral("rawModeLists"), rawModeLists},
            {QStringLiteral("maximumDstrOccurrencesPerSlice"),
             maximumDstrOccurrences},
            {QStringLiteral("lastCommand"), m_lastWaveformCommand}
        };
        const QString requestedProperty = property.isEmpty() ? selector : property;
        if (!requestedProperty.isEmpty()) {
            if (!data.contains(requestedProperty)) {
                return err(QStringLiteral("unknown property '") + requestedProperty
                           + QStringLiteral("' for waveforms"));
            }
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("model"), model},
                               {QStringLiteral("property"), requestedProperty},
                               {QStringLiteral("value"), data.value(requestedProperty)}};
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("model"), model},
                           {QStringLiteral("waveforms"), data}};
    }
    if (model == QLatin1String("repaintstats")) {
        const bool reset = selector == QLatin1String("reset") || property == QLatin1String("reset");
        QJsonArray windows;
        for (QWidget* window : QApplication::topLevelWidgets()) {
            for (QObject* scheduler : window->findChildren<QObject*>(
                     QStringLiteral("windowRepaintScheduler"), Qt::FindDirectChildrenOnly)) {
                QVariantMap snap;
                if (QMetaObject::invokeMethod(scheduler, "statsSnapshot", Qt::DirectConnection,
                        Q_RETURN_ARG(QVariantMap, snap), Q_ARG(bool, reset))) {
                    snap[QStringLiteral("windowTitle")] = window->windowTitle();
                    windows.append(QJsonObject::fromVariantMap(snap));
                }
            }
        }
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("windows"), windows}};
    }
    if (model == QLatin1String("eqstats")) {
        // Per Client-EQ paint/cache counters. This keeps the bridge
        // GUI-header-free: widgets are located by class name and expose the
        // snapshot through Q_INVOKABLE. `reset` returns then clears an interval.
        const bool reset = selector == QLatin1String("reset")
            || property == QLatin1String("reset");
        const QString effectiveSelector = selector == QLatin1String("reset")
            ? QString() : selector;
        QJsonArray curves;
        QSet<QWidget*> seen;
        for (QWidget* w : findClientEqCurveWidgets()) {
            if (seen.contains(w)) {
                continue;
            }
            seen.insert(w);
            if (!effectiveSelector.isEmpty() && w->objectName() != effectiveSelector) {
                continue;
            }
            QVariantMap snap;
            if (!QMetaObject::invokeMethod(w, "eqstatsSnapshot", Qt::DirectConnection,
                                           Q_RETURN_ARG(QVariantMap, snap),
                                           Q_ARG(bool, reset))) {
                continue;
            }
            curves.append(QJsonObject::fromVariantMap(snap));
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("model"), model},
                           {QStringLiteral("curves"), curves}};
    }
    if (model == QLatin1String("renderstats")) {
        // One profiling snapshot for all panadapter, waterfall, 3DSS, shared
        // scheduler, and WAVE-scope work. This deliberately reuses the widget
        // snapshots instead of exposing GUI headers through the core bridge.
        // `get renderstats reset` returns the interval and atomically starts a
        // fresh one across every participating widget.
        const bool reset = selector == QLatin1String("reset")
            || property == QLatin1String("reset");
        QJsonArray pans;
        QJsonArray scopes;
        QVariantMap schedulerStats;
        bool haveSchedulerStats = false;
        QSet<QWidget*> seen;

        double fftFramesPerSec = 0.0;
        double gpuFramesPerSec = 0.0;
        double fftIngestMsPerSec = 0.0;
        double gpuFrameMsPerSec = 0.0;
        double softwarePaintMsPerSec = 0.0;
        double nativeWaterfallUpdatesPerSec = 0.0;
        double nativeWaterfallUpdateMsPerSec = 0.0;
        double kiwiWaterfallUpdatesPerSec = 0.0;
        double kiwiWaterfallUpdateMsPerSec = 0.0;
        double hiddenWaterfallUpdatesPerSec = 0.0;
        double dssLiveRowsPerSec = 0.0;
        double dssLiveMsPerSec = 0.0;
        double dssHistoryRowsPerSec = 0.0;
        double dssHistoryMsPerSec = 0.0;
        double hiddenDssLiveRowsPerSec = 0.0;
        double hiddenDssHistoryRowsPerSec = 0.0;
        double waterfallAllocatedBytes = 0.0;
        double dssAllocatedBytes = 0.0;
        int visiblePanCount = 0;

        for (QWidget* w : findWidgetsByClass(QStringLiteral("SpectrumWidget"))) {
            if (seen.contains(w)) {
                continue;
            }
            seen.insert(w);
            QVariantMap snap;
            if (!QMetaObject::invokeMethod(w, "panstatsSnapshot",
                                           Qt::DirectConnection,
                                           Q_RETURN_ARG(QVariantMap, snap),
                                           Q_ARG(bool, reset))) {
                continue;
            }
            pans.append(QJsonObject::fromVariantMap(snap));
            if (snap.value(QStringLiteral("visible")).toBool()) {
                ++visiblePanCount;
            }
            auto number = [&snap](const char* key) {
                return snap.value(QString::fromLatin1(key)).toDouble();
            };
            fftFramesPerSec += number("fftFramesPerSec");
            gpuFramesPerSec += number("gpuFramesPerSec");
            fftIngestMsPerSec += number("ingestMsPerSec");
            gpuFrameMsPerSec += number("gpuFrameMsPerSec");
            softwarePaintMsPerSec += number("paintMsPerSec");
            nativeWaterfallUpdatesPerSec += number("nativeWaterfallUpdatesPerSec");
            nativeWaterfallUpdateMsPerSec += number("nativeWaterfallUpdateMsPerSec");
            kiwiWaterfallUpdatesPerSec += number("kiwiWaterfallUpdatesPerSec");
            kiwiWaterfallUpdateMsPerSec += number("kiwiWaterfallUpdateMsPerSec");
            hiddenWaterfallUpdatesPerSec +=
                number("nativeWaterfallHiddenUpdatesPerSec")
                + number("kiwiWaterfallHiddenUpdatesPerSec");
            dssLiveRowsPerSec += number("dssLiveRowsPerSec");
            dssLiveMsPerSec += number("dssLiveMsPerSec");
            dssHistoryRowsPerSec += number("dssHistoryRowsPerSec");
            dssHistoryMsPerSec += number("dssHistoryMsPerSec");
            hiddenDssLiveRowsPerSec += number("dssHiddenLiveRowsPerSec");
            hiddenDssHistoryRowsPerSec += number("dssHiddenHistoryRowsPerSec");
            waterfallAllocatedBytes += number("waterfallAllocatedBytes");
            dssAllocatedBytes += number("dssAllocatedBytes");

            if (!haveSchedulerStats) {
                QVariantMap scheduler;
                if (QMetaObject::invokeMethod(w, "renderSchedulerStatsSnapshot",
                                              Qt::DirectConnection,
                                              Q_RETURN_ARG(QVariantMap, scheduler),
                                              Q_ARG(bool, reset))) {
                    schedulerStats = scheduler;
                    haveSchedulerStats =
                        scheduler.value(QStringLiteral("enabled")).toBool();
                }
            }
        }

        seen.clear();
        double wavePaintMsPerSec = 0.0;
        double wavePaintsPerSec = 0.0;
        double waveAppendsPerSec = 0.0;
        for (QWidget* w : findWidgetsByClass(QStringLiteral("WaveformWidget"))) {
            if (seen.contains(w)) {
                continue;
            }
            seen.insert(w);
            QVariantMap snap;
            if (!QMetaObject::invokeMethod(w, "wavestatsSnapshot",
                                           Qt::DirectConnection,
                                           Q_RETURN_ARG(QVariantMap, snap),
                                           Q_ARG(bool, reset))) {
                continue;
            }
            scopes.append(QJsonObject::fromVariantMap(snap));
            wavePaintMsPerSec += snap.value(QStringLiteral("paintMsPerSec")).toDouble();
            wavePaintsPerSec += snap.value(QStringLiteral("paintsPerSec")).toDouble();
            waveAppendsPerSec += snap.value(QStringLiteral("appendsPerSec")).toDouble();
        }

        seen.clear();
        double eqPaintMsPerSec = 0.0;
        double eqPaintsPerSec = 0.0;
        QJsonArray eqCurves;
        for (QWidget* w : findClientEqCurveWidgets()) {
            if (seen.contains(w)) {
                continue;
            }
            seen.insert(w);
            QVariantMap snap;
            if (!QMetaObject::invokeMethod(w, "eqstatsSnapshot",
                                           Qt::DirectConnection,
                                           Q_RETURN_ARG(QVariantMap, snap),
                                           Q_ARG(bool, reset))) {
                continue;
            }
            eqCurves.append(QJsonObject::fromVariantMap(snap));
            eqPaintMsPerSec += snap.value(QStringLiteral("paintMsPerSec")).toDouble();
            eqPaintsPerSec += snap.value(QStringLiteral("paintsPerSec")).toDouble();
        }

        const double measuredMainThreadMsPerSec =
            fftIngestMsPerSec + nativeWaterfallUpdateMsPerSec
            + kiwiWaterfallUpdateMsPerSec + gpuFrameMsPerSec
            + softwarePaintMsPerSec + wavePaintMsPerSec + eqPaintMsPerSec;
        QJsonObject totals{
            {QStringLiteral("panCount"), pans.size()},
            {QStringLiteral("visiblePanCount"), visiblePanCount},
            {QStringLiteral("waveScopeCount"), scopes.size()},
            {QStringLiteral("fftFramesPerSec"), fftFramesPerSec},
            {QStringLiteral("gpuFramesPerSec"), gpuFramesPerSec},
            {QStringLiteral("fftIngestMsPerSec"), fftIngestMsPerSec},
            {QStringLiteral("gpuFrameMsPerSec"), gpuFrameMsPerSec},
            {QStringLiteral("softwarePaintMsPerSec"), softwarePaintMsPerSec},
            {QStringLiteral("nativeWaterfallUpdatesPerSec"), nativeWaterfallUpdatesPerSec},
            {QStringLiteral("nativeWaterfallUpdateMsPerSec"), nativeWaterfallUpdateMsPerSec},
            {QStringLiteral("kiwiWaterfallUpdatesPerSec"), kiwiWaterfallUpdatesPerSec},
            {QStringLiteral("kiwiWaterfallUpdateMsPerSec"), kiwiWaterfallUpdateMsPerSec},
            {QStringLiteral("hiddenWaterfallUpdatesPerSec"), hiddenWaterfallUpdatesPerSec},
            {QStringLiteral("dssLiveRowsPerSec"), dssLiveRowsPerSec},
            {QStringLiteral("dssLiveMsPerSec"), dssLiveMsPerSec},
            {QStringLiteral("dssHistoryRowsPerSec"), dssHistoryRowsPerSec},
            {QStringLiteral("dssHistoryMsPerSec"), dssHistoryMsPerSec},
            {QStringLiteral("hiddenDssLiveRowsPerSec"), hiddenDssLiveRowsPerSec},
            {QStringLiteral("hiddenDssHistoryRowsPerSec"), hiddenDssHistoryRowsPerSec},
            {QStringLiteral("wavePaintsPerSec"), wavePaintsPerSec},
            {QStringLiteral("wavePaintMsPerSec"), wavePaintMsPerSec},
            {QStringLiteral("waveAppendsPerSec"), waveAppendsPerSec},
            {QStringLiteral("eqCurveCount"), eqCurves.size()},
            {QStringLiteral("eqPaintsPerSec"), eqPaintsPerSec},
            {QStringLiteral("eqPaintMsPerSec"), eqPaintMsPerSec},
            {QStringLiteral("measuredMainThreadMsPerSec"), measuredMainThreadMsPerSec},
            {QStringLiteral("waterfallAllocatedBytes"), waterfallAllocatedBytes},
            {QStringLiteral("dssAllocatedBytes"), dssAllocatedBytes},
        };
        QJsonObject out{{QStringLiteral("ok"), true},
                        {QStringLiteral("model"), model},
                        {QStringLiteral("pans"), pans},
                        {QStringLiteral("scopes"), scopes},
                        {QStringLiteral("eqCurves"), eqCurves},
                        {QStringLiteral("totals"), totals}};
        if (haveSchedulerStats) {
            out[QStringLiteral("renderScheduler")] =
                QJsonObject::fromVariantMap(schedulerStats);
        }
        return out;
    }
    if (model == QLatin1String("panstats")) {
        // Per-panadapter frame-cost counters from every SpectrumWidget, for
        // before/after rendering-cost proofs without a profiler attach.
        // selector filters by pan index or objectName; property "reset"
        // zeroes the counters after the read so successive reads measure
        // disjoint intervals. GUI-header-free: snapshotted via meta-call.
        if (!property.isEmpty() && property != QLatin1String("reset")) {
            return err(QStringLiteral("unknown property '") + property
                       + QStringLiteral("' for panstats (only 'reset')"));
        }
        if (selector == QLatin1String("reset") && !property.isEmpty()) {
            return err(QStringLiteral("panstats reset must be a selector or a "
                                      "property, not both"));
        }
        const bool reset = property == QLatin1String("reset")
            || selector == QLatin1String("reset");
        const QString effectiveSelector = selector == QLatin1String("reset")
            ? QString() : selector;
        bool selectorIsIndex = false;
        const int wantIndex = effectiveSelector.toInt(&selectorIsIndex);
        QJsonArray pans;
        QVariantMap renderSchedulerStats;
        bool haveRenderSchedulerStats = false;
        // A floated container is reachable from two top-level roots, so the
        // class walk can yield the same widget twice — dedupe by pointer.
        QSet<QWidget*> seen;
        const QList<QWidget*> widgets =
            findWidgetsByClass(QStringLiteral("SpectrumWidget"));
        for (QWidget* w : widgets) {
            if (seen.contains(w))
                continue;
            seen.insert(w);
            if (!effectiveSelector.isEmpty() && !selectorIsIndex
                && w->objectName() != effectiveSelector)
                continue;
            // Read without resetting first: index filtering needs the
            // snapshot's own panIndex (panIndex() is a plain accessor, not a
            // Q_PROPERTY), and a filtered-out pan must keep its counters.
            QVariantMap snap;
            if (!QMetaObject::invokeMethod(w, "panstatsSnapshot",
                                           Qt::DirectConnection,
                                           Q_RETURN_ARG(QVariantMap, snap),
                                           Q_ARG(bool, false)))
                continue;
            if (!effectiveSelector.isEmpty() && selectorIsIndex
                && snap.value(QStringLiteral("panIndex")).toInt() != wantIndex)
                continue;
            if (!haveRenderSchedulerStats) {
                QVariantMap schedulerSnap;
                if (QMetaObject::invokeMethod(w, "renderSchedulerStatsSnapshot",
                                              Qt::DirectConnection,
                                              Q_RETURN_ARG(QVariantMap, schedulerSnap),
                                              Q_ARG(bool, reset && effectiveSelector.isEmpty()))) {
                    renderSchedulerStats = schedulerSnap;
                    haveRenderSchedulerStats =
                        schedulerSnap.value(QStringLiteral("enabled")).toBool();
                }
            }
            if (reset) {
                QVariantMap discard;
                QMetaObject::invokeMethod(w, "panstatsSnapshot",
                                          Qt::DirectConnection,
                                          Q_RETURN_ARG(QVariantMap, discard),
                                          Q_ARG(bool, true));
            }
            pans.append(QJsonObject::fromVariantMap(snap));
        }
        if (!effectiveSelector.isEmpty() && pans.isEmpty()) {
            return err(QStringLiteral("no panadapter for selector '")
                       + effectiveSelector + QLatin1Char('\''));
        }
        QJsonObject out{{QStringLiteral("ok"), true},
                        {QStringLiteral("model"), model},
                        {QStringLiteral("pans"), pans}};
        if (haveRenderSchedulerStats) {   // only when a scheduler is actually present
            out[QStringLiteral("renderScheduler")] =
                QJsonObject::fromVariantMap(renderSchedulerStats);
        }
        return out;
    }
    if (model == QLatin1String("display")) {
        // Per-panadapter Display-panel settings, so a preference change can be
        // asserted field-by-field instead of eyeballed. "Clone to all Pans"
        // proves itself by reading this twice and diffing the pans.
        // GUI-header-free: snapshotted via meta-call, same as panstats.
        bool selectorIsIndex = false;
        const int wantIndex = selector.toInt(&selectorIsIndex);
        // Collect first, emit second: an unknown property must be rejected
        // once, up front, rather than after entries for the earlier pans have
        // already been built — that is how the other models read.
        QVector<QVariantMap> snaps;
        // A floated container is reachable from two top-level roots, so the
        // class walk can yield the same widget twice — dedupe by pointer.
        QSet<QWidget*> seen;
        const QList<QWidget*> widgets =
            findWidgetsByClass(QStringLiteral("SpectrumWidget"));
        for (QWidget* w : widgets) {
            if (seen.contains(w)) {
                continue;
            }
            seen.insert(w);
            if (!selector.isEmpty() && !selectorIsIndex
                && w->objectName() != selector) {
                continue;
            }
            QVariantMap snap;
            if (!QMetaObject::invokeMethod(
                    w, "automationDisplaySettingsSnapshot", Qt::DirectConnection,
                    Q_RETURN_ARG(QVariantMap, snap))) {
                continue;
            }
            if (!selector.isEmpty() && selectorIsIndex
                && snap.value(QStringLiteral("panIndex")).toInt() != wantIndex) {
                continue;
            }
            snap.insert(QStringLiteral("panId"), panIdForSpectrumWidget(w));
            snaps.append(snap);
        }
        // Every pan carries the same field set, so the first is enough to
        // validate against. With no pan matched there is nothing to check the
        // name against, so an empty `pans` is the honest answer.
        if (!property.isEmpty() && !snaps.isEmpty()
            && !snaps.first().contains(property)) {
            return err(QStringLiteral("unknown property '") + property
                       + QStringLiteral("' for display"));
        }
        QJsonArray pans;
        for (const QVariantMap& snap : snaps) {
            if (property.isEmpty()) {
                pans.append(QJsonObject::fromVariantMap(snap));
                continue;
            }
            pans.append(QJsonObject{
                {QStringLiteral("panIndex"),
                 snap.value(QStringLiteral("panIndex")).toInt()},
                {QStringLiteral("objectName"),
                 snap.value(QStringLiteral("objectName")).toString()},
                {property, QJsonValue::fromVariant(snap.value(property))}});
        }
        QJsonObject out{{QStringLiteral("ok"), true},
                        {QStringLiteral("model"), model},
                        {QStringLiteral("pans"), pans}};
        if (!property.isEmpty()) {
            out[QStringLiteral("property")] = property;
        }
        return out;
    }
    if (model == QLatin1String("tracedebug")) {
        // Per-panadapter trace/floor state from SpectrumWidget. This keeps the
        // bridge GUI-header-free while exposing enough state to compare Flex
        // and Kiwi 2D/3D display sources deterministically.
        bool selectorIsIndex = false;
        const int wantIndex = selector.toInt(&selectorIsIndex);
        // `bins`: one pan's trace bins themselves (#5806), so a client can
        // measure rather than read four statistics. One pan only, to bound
        // the reply.
        const bool wantBins = property == QLatin1String("bins");
        if (wantBins && selector.isEmpty()) {
            return err(QStringLiteral("tracedebug bins needs one pan: a pan index or objectName"));
        }
        QJsonArray pans;
        QSet<QWidget*> seen;
        const QList<QWidget*> widgets =
            findWidgetsByClass(QStringLiteral("SpectrumWidget"));
        for (QWidget* w : widgets) {
            if (seen.contains(w)) {
                continue;
            }
            seen.insert(w);
            if (!selector.isEmpty() && !selectorIsIndex
                && w->objectName() != selector) {
                continue;
            }

            QVariantMap snap;
            if (!QMetaObject::invokeMethod(w, wantBins ? "traceBinsSnapshot" : "traceDebugSnapshot",
                                           Qt::DirectConnection,
                                           Q_RETURN_ARG(QVariantMap, snap))) {
                continue;
            }
            if (!selector.isEmpty() && selectorIsIndex
                && snap.value(QStringLiteral("panIndex")).toInt() != wantIndex) {
                continue;
            }
            if (wantBins) {
                // The widget refuses while the frame's geometry is not settled.
                const QString refusal = snap.value(QStringLiteral("refusal")).toString();
                if (!refusal.isEmpty()) {
                    return err(QStringLiteral("tracedebug bins: ") + refusal);
                }
                return QJsonObject{{QStringLiteral("ok"), true},
                                   {QStringLiteral("model"), model},
                                   {QStringLiteral("property"), property},
                                   {QStringLiteral("pan"), QJsonObject::fromVariantMap(snap)}};
            }
            pans.append(QJsonObject::fromVariantMap(snap));
        }
        if (wantBins) {
            return err(QStringLiteral("tracedebug bins: no pan matches '") + selector
                       + QStringLiteral("'"));
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("model"), model},
                           {QStringLiteral("pans"), pans}};
    }
    if (model == QLatin1String("rhi")) {
        // Per-panadapter QRhiWidget surface geometry, color-buffer sizing mode,
        // and native-widget topology from every SpectrumWidget. selector filters
        // by pan index or objectName. GUI-header-free: found by class name,
        // snapshotted via meta-call. Reports gpu:false per pan on non-GPU builds.
        bool selectorIsIndex = false;
        const int wantIndex = selector.toInt(&selectorIsIndex);
        QJsonArray pans;
        const QList<QWidget*> widgets =
            findWidgetsByClass(QStringLiteral("SpectrumWidget"));
        for (QWidget* w : widgets) {
            if (!selector.isEmpty() && !selectorIsIndex
                && w->objectName() != selector) {
                continue;
            }
            QVariantMap snap;
            if (!QMetaObject::invokeMethod(w, "automationRhiSnapshot",
                                           Qt::DirectConnection,
                                           Q_RETURN_ARG(QVariantMap, snap))) {
                continue;
            }
            if (!selector.isEmpty() && selectorIsIndex
                && snap.value(QStringLiteral("panIndex")).toInt() != wantIndex) {
                continue;
            }
            pans.append(QJsonObject::fromVariantMap(snap));
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("model"), model},
                           {QStringLiteral("pans"), pans}};
    }
    if (model == QLatin1String("wavestats")) {
        // Per-scope paint/append counters from every WaveformWidget
        // instance (sidebar WAVE applet + Aetherial strip panels), for
        // before/after rendering-cost proofs without a profiler attach.
        // selector filters by objectName ("waveAppletScope" /
        // "stripWaveformScope"); property "reset" zeroes the counters
        // after the read so successive reads measure disjoint intervals.
        // GUI-header-free: found by class name, snapshotted via meta-call.
        const bool reset = property == QLatin1String("reset");
        QJsonArray scopes;
        // A floated container is reachable from two top-level roots, so the
        // class walk can yield the same widget twice — dedupe by pointer.
        QSet<QWidget*> seen;
        const QList<QWidget*> widgets =
            findWidgetsByClass(QStringLiteral("WaveformWidget"));
        for (QWidget* w : widgets) {
            if (seen.contains(w))
                continue;
            seen.insert(w);
            if (!selector.isEmpty() && w->objectName() != selector)
                continue;
            QVariantMap snap;
            if (!QMetaObject::invokeMethod(w, "wavestatsSnapshot",
                                           Qt::DirectConnection,
                                           Q_RETURN_ARG(QVariantMap, snap),
                                           Q_ARG(bool, reset)))
                continue;
            scopes.append(QJsonObject::fromVariantMap(snap));
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("model"), model},
                           {QStringLiteral("scopes"), scopes}};
    }
    if (model == QLatin1String("sync")
        || model == QLatin1String("receiveSync")) {
        if (!m_receiveSyncSnapshotHandler) {
            return err(QStringLiteral("receive sync snapshot unavailable"));
        }
        QJsonObject data = m_receiveSyncSnapshotHandler();
        data[QStringLiteral("ok")] = true;
        data[QStringLiteral("model")] = model;
        return data;
    }
    if (model == QLatin1String("kiwi")
        || model == QLatin1String("kiwisdr")) {
        if (!m_kiwiSdrSnapshotHandler) {
            return err(QStringLiteral("KiwiSDR snapshot unavailable"));
        }
        QJsonObject data = m_kiwiSdrSnapshotHandler();
        if (!property.isEmpty()) {
            if (!data.contains(property)) {
                return err(QStringLiteral("unknown property '") + property
                           + QStringLiteral("' for kiwi"));
            }
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("model"), model},
                               {QStringLiteral("property"), property},
                               {QStringLiteral("value"), data.value(property)}};
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("model"), model},
                           {QStringLiteral("kiwi"), data}};
    }
    if (model == QLatin1String("txtimer")) {
        // Status-bar transmit-timer state (visible/running/holding/fading/
        // elapsedMs/text/opacity). Read off the TitleBar on the GUI thread.
        if (!m_txTimerSnapshotHandler)
            return err(QStringLiteral("tx timer snapshot unavailable"));
        QJsonObject data = m_txTimerSnapshotHandler();
        if (!property.isEmpty()) {
            if (!data.contains(property))
                return err(QStringLiteral("unknown property '") + property
                           + QStringLiteral("' for txtimer"));
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("model"), model},
                               {QStringLiteral("property"), property},
                               {QStringLiteral("value"), data.value(property)}};
        }
        data[QStringLiteral("ok")] = true;
        data[QStringLiteral("model")] = model;
        return data;
    }
    if (model == QLatin1String("serial")) {
        // Serial PTT/CW port: observed open state and last open failure
        // (#6972). Served before the radio guard: the port works with no
        // radio connected, and a failed open is provable without one.
        if (!m_serialSnapshotHandler)
            return err(QStringLiteral("serial snapshot unavailable"));
        QJsonObject data = m_serialSnapshotHandler();
        if (!property.isEmpty()) {
            if (!data.contains(property))
                return err(QStringLiteral("unknown property '") + property
                           + QStringLiteral("' for serial"));
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("model"), model},
                               {QStringLiteral("property"), property},
                               {QStringLiteral("value"), data.value(property)}};
        }
        data[QStringLiteral("ok")] = true;
        data[QStringLiteral("model")] = model;
        return data;
    }

    if (model == QLatin1String("titlebar")) {
        // Unified title bar — geometry, brand, radio tabs, audio cluster,
        // window-chrome variant. Served before the radio guard because the bar
        // exists (and must be assertable) with no radio connected at all.
        if (!m_titleBarSnapshotHandler)
            return err(QStringLiteral("title bar snapshot unavailable"));
        QJsonObject data = m_titleBarSnapshotHandler();
        if (!property.isEmpty()) {
            if (!data.contains(property))
                return err(QStringLiteral("unknown property '") + property
                           + QStringLiteral("' for titlebar"));
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("model"), model},
                               {QStringLiteral("property"), property},
                               {QStringLiteral("value"), data.value(property)}};
        }
        data[QStringLiteral("ok")] = true;
        data[QStringLiteral("model")] = model;
        return data;
    }

    if (model == QLatin1String("clock")) {
        // AetherClock time-signal decode state — model exists independently
        // of a radio connection, so it is served before the radio guard.
        AetherClockModel* clock = m_clockModel;
        if (!clock)
            return err(QStringLiteral("no clock model available"));
        QJsonObject data = clockSnapshot(clock);
        if (!property.isEmpty()) {
            if (!data.contains(property))
                return err(QStringLiteral("unknown property '") + property
                           + QStringLiteral("' for clock"));
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("model"), model},
                               {QStringLiteral("property"), property},
                               {QStringLiteral("value"), data.value(property)}};
        }
        data[QStringLiteral("ok")] = true;
        data[QStringLiteral("model")] = model;
        return data;
    }

    RadioModel* radio = m_radioModel;
    if (!radio)
        return err(QStringLiteral("no radio model available"));

    // Build the payload object for the requested model, then optionally narrow
    // to a single property.
    QJsonObject data;

    if (model == QLatin1String("radio")) {
        data = radioSnapshot(radio);
    } else if (model == QLatin1String("gps")) {
        data = gpsSnapshot(radio);
    } else if (model == QLatin1String("daxtx")) {
        if (!selector.isEmpty()) {
            return err(QStringLiteral("get daxtx takes no selector; stream identity is fixed to this client"));
        }
        data = radio->daxTxOwnershipSnapshot();
    } else if (model == QLatin1String("ntp")) {
        // Checked before anything is sent: an invalid read must not start the wait.
        // automation_probe.py sends the one optional word as the selector.
        if (!selector.isEmpty()) {
            if (!property.isEmpty()) {
                return err(QStringLiteral("get ntp accepts only one optional property"));
            }
            return doGet(model, {}, selector);
        }
        if (!property.isEmpty() && property != QLatin1String("available")
            && property != QLatin1String("maxSources") && property != QLatin1String("listState")
            && property != QLatin1String("sources")) {
            return err(QStringLiteral("no property '") + property + QStringLiteral("' on ntp"));
        }
        // The radio's own NTP time sources as it last reported them (#6953). The
        // first read asks the radio for them and answers without waiting (#8174).
        // Never in Observe only mode, and not again after a failure: a polling
        // script must see "failed", and each request refuses transmit and holds
        // off the ping disconnect while it waits.
        if (!m_readOnly && radio->ntpListState() == RadioModel::NtpListState::NotRequested) {
            radio->requestNtpSourceList();
        }
        const QString listState = [radio] {
            switch (radio->ntpListState()) {
            case RadioModel::NtpListState::NotRequested: return QStringLiteral("notRequested");
            case RadioModel::NtpListState::Waiting: return QStringLiteral("waiting");
            case RadioModel::NtpListState::Ready: return QStringLiteral("ready");
            case RadioModel::NtpListState::Failed: return QStringLiteral("failed");
            }
            return QString();
        }();
        const std::optional<RadioCapabilities::NtpSourceControl> control =
            radio->backendCapabilities().ntpSourceControl;
        QJsonArray sources;
        for (const NtpSourceState& n : radio->ntpSources()) {
            sources.append(QJsonObject{
                {QStringLiteral("id"), n.id},
                {QStringLiteral("address"), n.address},
                {QStringLiteral("directive"), n.directive},
                {QStringLiteral("description"), n.description},
                {QStringLiteral("enabled"), n.enabled},
                {QStringLiteral("selected"), n.selected},
                {QStringLiteral("inUse"), n.inUse()},
                {QStringLiteral("prefer"), n.prefer},
                {QStringLiteral("state"), n.state},
                {QStringLiteral("stratum"), n.stratum},
                {QStringLiteral("reach"), n.reach},
                {QStringLiteral("updating"), radio->ntpSourceReplaceActive(n.id)},
            });
        }
        data = QJsonObject{{QStringLiteral("available"), control.has_value()},
                           {QStringLiteral("maxSources"), control ? control->maxSources : 0},
                           {QStringLiteral("listState"), listState},
                           {QStringLiteral("sources"), sources}};
    } else if (model == QLatin1String("transmit")) {
        data = transmitSnapshot(&radio->transmitModel(),
                                radio->backendCapabilities().hasDownwardExpander,
                                radio->backendCapabilities().hasTxFilterControls);
    } else if (model == QLatin1String("cwx")) {
        data = cwxSnapshot(&radio->cwxModel(), radio->cwxActive());
    } else if (model == QLatin1String("equalizer") || model == QLatin1String("eq")) {
        data = equalizerSnapshot(&radio->equalizerModel());
    } else if (model == QLatin1String("meters")) {
        data = metersSnapshot(&radio->meterModel(), radio->model());
    } else if (model == QLatin1String("slices")) {
        QJsonArray arr;
        for (const SliceModel* s : radio->slices())
            arr.append(sliceSnapshot(s, sliceLinkPeerOf(s), radio->radioFilterControl(s->sliceId())));
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("slices"), arr}};
    } else if (model == QLatin1String("pans")) {
        QJsonArray arr;
        for (const PanadapterModel* p : radio->panadapters()) {
            arr.append(panSnapshot(p, radio));
        }
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("pans"), arr}};
    } else if (model == QLatin1String("flags")
               || model == QLatin1String("vfoFlags")) {
        if (!property.isEmpty()) {
            return err(QStringLiteral("get flags does not support property narrowing"));
        }
        const QString trimmedSelector = selector.trimmed();
        bool filterBySliceId = false;
        int wantedSliceId = -1;
        if (!trimmedSelector.isEmpty()
            && trimmedSelector != QLatin1String("all")) {
            bool okId = false;
            wantedSliceId = trimmedSelector.toInt(&okId);
            if (!okId) {
                return err(QStringLiteral("flags selector must be a slice id or 'all'"));
            }
            filterBySliceId = true;
        }
        auto selectorMatches = [filterBySliceId, wantedSliceId](int sliceId) {
            return !filterBySliceId || sliceId == wantedSliceId;
        };

        QJsonArray flags;
        QSet<int> seenSliceIds;
        const QList<QWidget*> widgets =
            findWidgetsByClass(QStringLiteral("VfoWidget"));
        for (QWidget* vfo : widgets) {
            if (!vfo) {
                continue;
            }
            const QVariant sid = vfo->property("sliceId");
            if (!sid.isValid()) {
                continue;
            }
            const int sliceId = sid.toInt();
            if (!selectorMatches(sliceId)) {
                continue;
            }
            seenSliceIds.insert(sliceId);
            flags.append(vfoFlagSnapshot(vfo, radio));
        }

        QJsonArray missing;
        for (const SliceModel* s : radio->slices()) {
            if (!s || !selectorMatches(s->sliceId())
                || seenSliceIds.contains(s->sliceId())) {
                continue;
            }
            missing.append(QJsonObject{
                {QStringLiteral("sliceId"), s->sliceId()},
                {QStringLiteral("letter"), s->letter()},
                {QStringLiteral("expectedPanId"), s->panId()},
            });
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("model"), model},
                           {QStringLiteral("flags"), flags},
                           {QStringLiteral("missingSlices"), missing}};
    } else if (model == QLatin1String("slice")) {
        const SliceModel* s = nullptr;
        const QList<SliceModel*> slices = radio->slices();
        if (selector.isEmpty() || selector == QLatin1String("active")) {
            for (SliceModel* c : slices) if (c->isActive()) { s = c; break; }
            if (!s && !slices.isEmpty()) s = slices.first();
        } else if (selector == QLatin1String("tx")) {
            for (SliceModel* c : slices) if (c->isTxSlice()) { s = c; break; }
        } else {
            bool okId = false; const int id = selector.toInt(&okId);
            if (okId) s = radio->slice(id);
        }
        if (!s)
            return err(QStringLiteral("no slice for selector '") + selector + QStringLiteral("'"));
        data = sliceSnapshot(s, sliceLinkPeerOf(s), radio->radioFilterControl(s->sliceId()));
    } else if (model == QLatin1String("pan")) {
        const PanadapterModel* p = nullptr;
        if (selector.isEmpty() || selector == QLatin1String("active"))
            p = radio->activePanadapter();
        else
            p = radio->panadapter(selector);   // by panId, e.g. "0x40000000"
        if (!p)
            return err(QStringLiteral("no panadapter for selector '") + selector + QStringLiteral("'"));
        data = panSnapshot(p, radio);
    } else {
        return err(QStringLiteral("unknown model: ") + model
                   + QStringLiteral(" (use ")
                   + getModelNamesJoined(QStringLiteral("|"))
                   + QLatin1Char(')'));
    }

    // `get daxtx` also carries the DAX TX chain verdict, the block the Slice
    // Troubleshooting report has as tx_chain (#4640). It sits beside `daxtx`, never inside it:
    // `daxtx` stays exactly daxTxOwnershipSnapshot(), as `daxTx status` returns.
    const bool daxTxModel = model == QLatin1String("daxtx");
    QJsonObject txChain;
    if (daxTxModel) {
        AudioEngine* audio = m_audioEngine;
        QJsonObject chainState = radio->daxTxChainState();
        if (audio) {
            chainState[QStringLiteral("radio_dax_route")] = audio->daxTxUseRadioRoute();
        }
        txChain = DaxTxChain::build(chainState, audio ? audio->daxTxFeedDiagnostics() : QJsonObject{});
    }

    if (!property.isEmpty()) {
        if (daxTxModel && property == QLatin1String("txChain")) {
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("model"), model},
                {QStringLiteral("property"), property},
                {QStringLiteral("value"), txChain},
            };
        }
        if (!data.contains(property))
            return err(QStringLiteral("no property '") + property + QStringLiteral("' on ") + model);
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("model"), model},
            {QStringLiteral("property"), property},
            {QStringLiteral("value"), data.value(property)},
        };
    }

    QJsonObject reply{
        {QStringLiteral("ok"), true},
        {QStringLiteral("model"), model},
        {model, data},   // keyed by model name: "radio" / "slice" / "pan"
    };
    if (daxTxModel) {
        reply[QStringLiteral("txChain")] = txChain;
    }
    return reply;
}

QJsonObject AutomationServer::doDaxTx(const QString& action)
{
    const QString normalizedAction = action.trimmed().toLower();
    if (normalizedAction != QLatin1String("take")
        && normalizedAction != QLatin1String("release")
        && normalizedAction != QLatin1String("status")) {
        return err(QStringLiteral("daxTx requires an action (take|release|status)"));
    }
    const QPointer<RadioModel> radio = m_radioModel;
    if (!radio) {
        return err(QStringLiteral("no radio model available"));
    }

    bool admitted = true;
    QString refusal;
    if (normalizedAction != QLatin1String("status")) {
        const bool take = normalizedAction == QLatin1String("take");
        refusal = radio->daxTxOwnershipUnavailableReason(take);
        admitted = radio->requestDaxTxOwnership(take);
        if (!radio || m_radioModel != radio) {
            return err(QStringLiteral("radio model changed during the DAX TX ownership request"));
        }
    }
    const QJsonObject snapshot = radio->daxTxOwnershipSnapshot();
    QJsonObject reply{
        {QStringLiteral("ok"), admitted},
        {QStringLiteral("action"), normalizedAction},
        {QStringLiteral("pending"), snapshot.value(QStringLiteral("pending")).toBool()},
        {QStringLiteral("daxtx"), snapshot},
    };
    if (!admitted) {
        if (refusal.isEmpty()) {
            refusal = snapshot.value(QStringLiteral("error")).toString();
        }
        reply[QStringLiteral("error")] = refusal.isEmpty()
            ? QStringLiteral("DAX TX ownership request was refused") : refusal;
    }
    return reply;
}

QJsonObject AutomationServer::doWaveform(const QString& action,
                                         const QString& value)
{
    const QString normalizedAction = action.trimmed().toLower();
    DigitalVoiceWaveformProcess& process = DigitalVoiceWaveformProcess::instance();

    if (normalizedAction == QLatin1String("start")) {
        if (!m_radioModel || !m_radioModel->isConnected()) {
            return err(QStringLiteral("no connected radio available"));
        }
        const QString requestedMode = value.trimmed();
        if (!requestedMode.isEmpty()
                && requestedMode.compare(QStringLiteral("dstar"),
                                         Qt::CaseInsensitive) != 0
                && requestedMode.compare(QStringLiteral("d-star"),
                                         Qt::CaseInsensitive) != 0) {
            return err(QStringLiteral("unsupported digital-voice mode '" )
                       + requestedMode + QStringLiteral("'"));
        }
        QString reason;
        const bool accepted = m_radioModel->startDigitalVoice(&reason);
        return QJsonObject{
            {QStringLiteral("ok"), accepted},
            {QStringLiteral("state"), DigitalVoiceWaveformProcess::stateName(process.state())},
            {QStringLiteral("status"), process.statusText()},
            {QStringLiteral("registration"), process.registrationName()},
            {QStringLiteral("error"), reason}
        };
    }

    if (normalizedAction == QLatin1String("stop")) {
        if (!m_radioModel) {
            return err(QStringLiteral("no connected radio available"));
        }
        if (process.isActive() && !m_radioModel->dstarModel().serviceActive()) {
            return err(QStringLiteral("digital voice belongs to another radio session"));
        }
        m_radioModel->stopDigitalVoice();
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("state"), DigitalVoiceWaveformProcess::stateName(process.state())}
        };
    }

    if (normalizedAction == QLatin1String("resync")) {
        if (!m_radioModel || !m_radioModel->isConnected()) {
            return err(QStringLiteral("no connected radio available"));
        }
        if (m_radioModel->requestSliceInventoryRefresh() == ReceiveDispatch::Unsupported) {
            return err(QStringLiteral("slice inventory refresh is not supported on this radio"));
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("pending"), true}};
    }

    if (normalizedAction == QLatin1String("unregister")) {
        if (!m_radioModel || !m_radioModel->isConnected()) {
            return err(QStringLiteral("no connected radio available"));
        }
        // `client unregister` is a Flex multiFLEX verb — same drop class as
        // resync above (M0, #5263).
        if (!m_radioModel->hasCommandPlane()) {
            return err(QStringLiteral("not supported on this radio (no Flex command plane)"));
        }
        const QString name = value.trimmed();
        static const QRegularExpression safeName(
            QStringLiteral(R"(^[A-Za-z0-9_.-]{1,64}$)"));
        if (!safeName.match(name).hasMatch()) {
            return err(QStringLiteral("unregister requires a safe waveform name"));
        }
        if (process.isActive()
                && name.compare(process.registrationName(), Qt::CaseInsensitive) == 0) {
            return err(QStringLiteral("stop the active digital-voice service first"));
        }

        m_lastWaveformCommand = QJsonObject{
            {QStringLiteral("action"), QStringLiteral("unregister")},
            {QStringLiteral("name"), name},
            {QStringLiteral("pending"), true},
            {QStringLiteral("timestampMs"), QDateTime::currentMSecsSinceEpoch()}
        };
        QPointer<AutomationServer> self(this);
        const QPointer<RadioModel> originalRadio(m_radioModel);
        const RadioControlSession refreshSession = m_radioModel->controlSession();
        m_radioModel->requestWaveform({WaveformAction::Unregister, name}, this,
            [self, name, originalRadio, refreshSession](const RadioControlReply& reply) {
                if (!self || !originalRadio || self->m_radioModel != originalRadio
                    || !originalRadio->controlSessionCurrent(refreshSession)) {
                    return;
                }
                self->m_lastWaveformCommand = QJsonObject{
                    {QStringLiteral("action"), QStringLiteral("unregister")},
                    {QStringLiteral("name"), name},
                    {QStringLiteral("pending"), false},
                    {QStringLiteral("code"), reply.code},
                    {QStringLiteral("body"), reply.message},
                    {QStringLiteral("timestampMs"), QDateTime::currentMSecsSinceEpoch()}
                };
                if (reply.kind == RadioControlReply::Kind::Accepted && self->m_radioModel
                        && self->m_radioModel->isConnected()) {
                    self->m_radioModel->requestSliceInventoryRefresh(refreshSession);
                }
            });
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("pending"), true},
                           {QStringLiteral("name"), name}};
    }

    return err(QStringLiteral("unknown waveform action '" )
               + action + QStringLiteral("'"));
}

// A landed connect retires the last deferred failure, so it isn't reported on
// every later `connect wait`. (#4918)
void AutomationServer::clearLastConnectError()
{
    m_lastConnectError.clear();
    m_lastConnectErrorMs = -1;
}

// Record a connect/disconnect failure that happened after the verb replied
// {ok:true, deferred:true} (#4912): keep it for the next `connect wait` and answer
// any wait already in flight now.
void AutomationServer::noteConnectFailure(const QString& what,
                                          const QString& error,
                                          bool answerPendingWaits)
{
    const QString detail = error.trimmed();
    m_lastConnectError = detail.isEmpty() ? what + QStringLiteral(" failed")
                                          : what + QStringLiteral(": ") + detail;
    m_lastConnectErrorMs = QDateTime::currentMSecsSinceEpoch();
    qCWarning(lcAutomation).noquote()
        << what << "failed after scheduling:" << error;

    // Only a failed CONNECT answers an outstanding `connect wait` (#4918 review).
    // A failed disconnect is recorded the same way — it is still a deferred
    // failure a caller should be able to see — but completing the wait with it
    // would hand a legitimately-in-flight connect somebody else's error text.
    if (!answerPendingWaits) {
        return;
    }

    // finishConnectWait() erases from m_connectWaits, so iterate a copy.
    const std::vector<std::shared_ptr<ConnectWait>> pending = m_connectWaits;
    for (const std::shared_ptr<ConnectWait>& wait : pending) {
        if (!wait || wait->complete) {
            continue;
        }
        wait->error = m_lastConnectError;
        finishConnectWait(wait, false);
    }
}

QJsonObject AutomationServer::doConnect(const QString& action,
                                        const QString& arg,
                                        QLocalSocket* sock)
{
    const QString a = action.trimmed().toLower();

    if (a == QLatin1String("wait")) {
        bool ok = false;
        const int requestedTimeoutMs = arg.trimmed().isEmpty()
            ? 30000
            : arg.trimmed().toInt(&ok);
        if (!ok && !arg.trimmed().isEmpty()) {
            return err(QStringLiteral("connect wait requires a timeout in milliseconds"));
        }
        return doConnectWait(requestedTimeoutMs, sock);
    }
    if (a == QLatin1String("show") || a == QLatin1String("hide")) {
        return doConnectDialog(a);
    }
    if (a == QLatin1String("dialog")) {
        const QString dialogAction = arg.trimmed().toLower();
        if (dialogAction == QLatin1String("show") || dialogAction == QLatin1String("hide")) {
            return doConnectDialog(dialogAction);
        }
        return err(QStringLiteral("connect dialog requires show|hide"));
    }

    IConnectionAutomation* conn = connection();
    if (!conn) {
        return err(QStringLiteral("connection panel unavailable"));
    }

    if (a == QLatin1String("list")) {
        const QList<RadioInfo> radios = conn->automationLocalRadios();
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("count"), radios.size()},
            {QStringLiteral("radios"), connectionRadioListToJson(radios)},
        };
    }

    if (a == QLatin1String("profiles")) {
        QJsonObject profiles = conn->automationConnectionProfiles();
        if (m_readOnly) {
            // Observe-only clients see the workspace shape, not account identities.
            profiles = SettingsSanitizer::maskPersonalFields(profiles).toObject();
        }
        return QJsonObject{{"ok", true}, {"profiles", profiles}};
    }
    if (a == QLatin1String("profile")) {
        const QStringList parts = arg.simplified().split(' ');
        if (parts.size() != 2 || (parts[0] != QLatin1String("stations") && parts[0] != QLatin1String("operators"))) {
            return err(QStringLiteral("connect profile requires stations|operators <id>"));
        }
        QString error;
        if (!conn->automationSelectConnectionProfile(parts[0], parts[1], &error)) { return err(error); }
        return QJsonObject{{"ok", true}};
    }

    if (m_radioModel && m_radioModel->isConnected()) {
        return err(QStringLiteral("already connected to a radio"));
    }

    // Everything below schedules a fresh attempt, and `lastError` is meant to
    // describe THIS one — so retire the previous failure here as well as on a
    // successful connect. A caller that wants the older failure has already had
    // it reported once.
    clearLastConnectError();

    if (a == QLatin1String("local")) {
        const QList<RadioInfo> radios = conn->automationLocalRadios();
        if (radios.isEmpty()) {
            return err(QStringLiteral("no local radios have been discovered"));
        }

        const QString selector = arg.trimmed();
        const QString selectorLower = selector.toLower();
        if (selector.isEmpty() || selectorLower == QLatin1String("first")) {
            const RadioInfo selected = radios.first();
            const QString selectedSerial = selected.serial.trimmed();
            if (selectedSerial.isEmpty()) {
                return err(QStringLiteral("first discovered local radio has no serial"));
            }

            QPointer<QObject> guard(conn->asQObject());
            QPointer<AutomationServer> self(this);
            QTimer::singleShot(0, QCoreApplication::instance(), [guard, self, conn, selectedSerial] {
                if (!guard) {
                    return;
                }
                QString error;
                if (!conn->automationConnectLocalSerial(selectedSerial, &error) && self) {
                    self->noteConnectFailure(QStringLiteral("connect local first"), error);
                }
            });
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("connect"), QStringLiteral("local")},
                {QStringLiteral("selector"), QStringLiteral("first")},
                {QStringLiteral("serial"), selectedSerial},
                {QStringLiteral("requested"), true},
                {QStringLiteral("deferred"), true},
                {QStringLiteral("radio"), connectionRadioToJson(selected)},
            };
        }

        static const QString kSerialPrefix = QStringLiteral("serial ");
        if (selectorLower.startsWith(kSerialPrefix)) {
            const QString serial = selector.mid(kSerialPrefix.size()).trimmed();
            for (const RadioInfo& radio : radios) {
                if (radio.serial.compare(serial, Qt::CaseInsensitive) != 0) {
                    continue;
                }

                QPointer<QObject> guard(conn->asQObject());
                QPointer<AutomationServer> self(this);
                QTimer::singleShot(0, QCoreApplication::instance(), [guard, self, conn, serial] {
                    if (!guard) {
                        return;
                    }
                    QString error;
                    if (!conn->automationConnectLocalSerial(serial, &error) && self) {
                        self->noteConnectFailure(QStringLiteral("connect local serial"),
                                                 error);
                    }
                });
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("connect"), QStringLiteral("local")},
                    {QStringLiteral("selector"), QStringLiteral("serial")},
                    {QStringLiteral("serial"), serial},
                    {QStringLiteral("requested"), true},
                    {QStringLiteral("deferred"), true},
                    {QStringLiteral("radio"), connectionRadioToJson(radio)},
                };
            }

            return err(QStringLiteral("no discovered local radio has serial '%1'").arg(serial));
        }

        return err(QStringLiteral("connect local requires first or serial <serial>"));
    }

    if (a == QLatin1String("ip")) {
        // connect ip <host-or-ip> [radio type]
        // Without a family, discovery decides: an advertised address is probed with that
        // entry's family (#4912); an unadvertised one (e.g. off-subnet) falls back to the
        // connect dialog's radio-type selector. The reply's `familySource` says which
        // decided.
        static const QRegularExpression ipTokenSep(QStringLiteral("\\s+"));
        const QStringList ipTokens = arg.trimmed().split(ipTokenSep,
                                                         Qt::SkipEmptyParts);
        if (ipTokens.isEmpty()) {
            return err(QStringLiteral("connect ip requires a host or IP address"));
        }
        const QString target = ipTokens.first();
        QString family;
        if (ipTokens.size() > 1) {
            family = ipTokens.at(1).toLower();
            const QStringList families = conn->automationConnectFamilies();
            if (!families.contains(family)) {
                return err(QStringLiteral("connect ip radio type must be one of %1, got '%2'")
                               .arg(families.join(QStringLiteral(", ")), ipTokens.at(1)));
            }
        }
        if (ipTokens.size() > 2) {
            return err(QStringLiteral("connect ip takes at most <host-or-ip> [radio type]"));
        }

        // Match on the textual address the list itself publishes, so a caller
        // can round-trip `connect list` → `connect ip` without reformatting.
        QString discoveredFamily;
        for (const RadioInfo& radio : conn->automationLocalRadios()) {
            if (radio.address.toString().compare(target, Qt::CaseInsensitive) != 0) {
                continue;
            }
            discoveredFamily = radio.family.isEmpty() ? QStringLiteral("flex")
                                                      : radio.family.toLower();
            break;
        }

        QString familySource;
        if (!family.isEmpty()) {
            // An explicit family argument wins even over discovery (stale entries, recycled
            // DHCP leases); the disagreement is returned as `discoveryFamily` data for a
            // strict caller to compare. (#4918)
            if (!discoveredFamily.isEmpty() && discoveredFamily != family) {
                qCWarning(lcAutomation).noquote()
                    << "connect ip" << target << "requested family" << family
                    << "but discovery reports" << discoveredFamily
                    << "— honouring the argument";
            }
            familySource = QStringLiteral("argument");
        } else if (!discoveredFamily.isEmpty()) {
            family = discoveredFamily;
            familySource = QStringLiteral("discovery");
        } else {
            familySource = QStringLiteral("dialog");
        }

        QPointer<QObject> guard(conn->asQObject());
        QPointer<AutomationServer> self(this);
        QTimer::singleShot(0, QCoreApplication::instance(), [guard, self, conn, target, family] {
            if (!guard) {
                return;
            }
            QString error;
            if (!conn->automationConnectByIp(target, family, &error) && self) {
                self->noteConnectFailure(QStringLiteral("connect ip ") + target, error);
            }
        });
        QJsonObject reply{
            {QStringLiteral("ok"), true},
            {QStringLiteral("connect"), QStringLiteral("ip")},
            {QStringLiteral("target"), target},
            {QStringLiteral("family"), family.isEmpty() ? QStringLiteral("dialog") : family},
            {QStringLiteral("familySource"), familySource},
            {QStringLiteral("requested"), true},
            {QStringLiteral("deferred"), true},
        };
        // What discovery believed, whenever it had an opinion — so a caller that
        // passed an explicit family can tell whether it overrode anything.
        if (!discoveredFamily.isEmpty()) {
            reply[QStringLiteral("discoveryFamily")] = discoveredFamily;
        }
        return reply;
    }

    return err(QStringLiteral("unknown connect action: ") + action
               + QStringLiteral(" (use list|profiles|profile|show|hide|local|ip|wait)"));
}

QJsonObject AutomationServer::doConnectDialog(const QString& action)
{
    const bool show = action == QLatin1String("show");
    const bool hide = action == QLatin1String("hide");
    if (!show && !hide) {
        return err(QStringLiteral("connect dialog requires show|hide"));
    }

    QObject* host = m_connectionDialogHost;
    IConnectionAutomation* conn = connection();
    if (!host && !conn) {
        return err(QStringLiteral("connection dialog unavailable"));
    }

    const bool wasVisible = conn && conn->automationDialogVisible();
    QPointer<QObject> guardedHost = host;
    QPointer<QObject> guard(conn ? conn->asQObject() : nullptr);
    QTimer::singleShot(0, QCoreApplication::instance(), [guardedHost, guard, conn, show] {
        if (guardedHost) {
            const char* method = show ? "showConnectionDialog" : "hideConnectionDialog";
            if (QMetaObject::invokeMethod(guardedHost, method, Qt::DirectConnection)) {
                return;
            }
            qCWarning(lcAutomation).noquote()
                << "connection dialog host missing invokable" << method
                << "- falling back to direct panel visibility";
        }

        if (!guard) {
            return;
        }
        conn->automationSetDialogVisible(show);
    });

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("connect"), action},
        {QStringLiteral("requested"), true},
        {QStringLiteral("deferred"), true},
        {QStringLiteral("wasVisible"), wasVisible},
    };
}

QJsonObject AutomationServer::doDisconnect()
{
    IConnectionAutomation* conn = connection();
    if (!conn) {
        return err(QStringLiteral("connection panel unavailable"));
    }
    if (!m_radioModel || !m_radioModel->isConnected()) {
        return err(QStringLiteral("not connected to a radio"));
    }

    QPointer<QObject> guard(conn->asQObject());
    QPointer<AutomationServer> self(this);
    QTimer::singleShot(0, QCoreApplication::instance(), [guard, self, conn] {
        if (!guard) {
            return;
        }
        QString error;
        if (!conn->automationDisconnect(&error) && self) {
            self->noteConnectFailure(QStringLiteral("disconnect"), error,
                                     /*answerPendingWaits=*/false);
        }
    });

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("disconnect"), true},
        {QStringLiteral("requested"), true},
        {QStringLiteral("deferred"), true},
    };
}

QJsonObject AutomationServer::doRecord(const QString& action, const QString& value)
{
    // record start|stop|status|path|dir — drives the Client-Side QSO recorder so
    // a live test can capture a WAV and verify SSB + CW/CWX TX are recorded.
    // Not a transmit action, so no ALLOW_TX gate. Runs on the GUI thread (same
    // as the manual record button), matching the recorder's threading.
    if (!m_qsoRecorder)
        return err(QStringLiteral("qso recorder unavailable"));

    const QString a = action.trimmed().toLower();

    if (a == QLatin1String("dir")) {
        if (value.trimmed().isEmpty())
            return err(QStringLiteral("record dir requires a path"));
        m_qsoRecorder->setRecordingDir(value.trimmed());
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("record"), QStringLiteral("dir")},
                           {QStringLiteral("dir"), m_qsoRecorder->recordingDir()}};
    }
    if (a == QLatin1String("start")) {
        // The start can be refused (#4629): Client-Side mode with PC Audio off has no RX
        // stream, and Radio-Side mode records on the radio; name the cause from the
        // policy. MainWindow also shows a non-blocking notice (showRecorderNotice), so
        // this reply is not held. wasRecording is captured first: with a recording in
        // flight startRecording() is a no-op and the reply describes the live recording.
        const bool wasRecording = m_qsoRecorder->isRecording();
        const RecordStartDecision decision = m_qsoRecorder->evaluateStart();
        m_qsoRecorder->startRecording();
        QJsonObject reply{
            {QStringLiteral("ok"), m_qsoRecorder->isRecording()},
            {QStringLiteral("record"), QStringLiteral("start")},
            {QStringLiteral("recording"), m_qsoRecorder->isRecording()},
            {QStringLiteral("path"), m_qsoRecorder->recordingFilePath()},
        };
        // Only when this call actually failed to start something. A refusal
        // stamped onto an already-running recording produced
        // `ok:true, recording:true, path:"", reason:...` — a success carrying a
        // failure reason, with a valid path blanked out from under the caller.
        if (!wasRecording && decision != RecordStartDecision::Allow) {
            if (decision == RecordStartDecision::BlockedPcAudioDisabled) {
                reply.insert(QStringLiteral("reason"),
                             QStringLiteral("pc-audio-disabled"));
                reply.insert(QStringLiteral("detail"),
                             QStringLiteral("Client-Side recording requires PC Audio; "
                                            "no RX audio stream exists."));
            } else {
                // Deliberately a REFUSAL, not a redirect to SliceModel. This verb
                // is documented as driving the client-side recorder and returning
                // the path of a local WAV; quietly starting a recording on the
                // RADIO instead would be a hardware state change from a call that
                // promised a local file, and a harness asking for that file would
                // get a success it cannot use. Naming the mismatch lets the caller
                // fix its own setup.
                reply.insert(QStringLiteral("reason"),
                             QStringLiteral("recording-mode-is-radio"));
                reply.insert(QStringLiteral("detail"),
                             QStringLiteral("RecordingMode is Radio, so the radio "
                                            "records and no local file is written. "
                                            "Set RecordingMode=Client to drive the "
                                            "client-side recorder."));
            }
            // recordingFilePath() falls back to the LAST finalized recording
            // when no file is open, so a refused start would otherwise hand back
            // a path to an unrelated earlier WAV — observed live while verifying
            // this fix. Nothing was created, so report nothing.
            reply.insert(QStringLiteral("path"), QString());
        }
        return reply;
    }
    if (a == QLatin1String("stop")) {
        const int durationSecs = m_qsoRecorder->stopRecording();
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("record"), QStringLiteral("stop")},
            {QStringLiteral("recording"), m_qsoRecorder->isRecording()},
            {QStringLiteral("durationSecs"), durationSecs},
            {QStringLiteral("path"), m_qsoRecorder->recordingFilePath()},
        };
    }
    if (a.isEmpty() || a == QLatin1String("status")) {
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("recording"), m_qsoRecorder->isRecording()},
            {QStringLiteral("durationSecs"), m_qsoRecorder->recordingDurationSecs()},
            {QStringLiteral("path"), m_qsoRecorder->recordingFilePath()},
        };
    }
    if (a == QLatin1String("path")) {
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("path"), m_qsoRecorder->recordingFilePath()},
        };
    }
    return err(QStringLiteral("record: unknown action '%1' (start|stop|status|path|dir)")
                   .arg(action));
}

QJsonObject AutomationServer::doTestTone(const QString& action, const QString& value)
{
    if (!m_audioEngine || !m_audioEngine->clientTxTestTone())
        return err(QStringLiteral("test tone unavailable"));
    auto* tone = m_audioEngine->clientTxTestTone();
    const QString a = action.trimmed().toLower();

    if (a == QLatin1String("off")) {
        tone->setEnabled(false);
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("testtone"), QStringLiteral("off")}};
    }
    if (a == QLatin1String("on")) {
        const QStringList parts = value.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        bool okF = false, okL = false;
        const float hz = parts.value(0).toFloat(&okF);
        const float db = parts.value(1).toFloat(&okL);
        if (okF) tone->setFrequencyHz(hz);
        if (okL) tone->setLevelDb(db);
        tone->setEnabled(true);
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("testtone"), QStringLiteral("on")},
                           {QStringLiteral("freqHz"), okF ? hz : 0.0},
                           {QStringLiteral("levelDb"), okL ? db : 0.0}};
    }
    return err(QStringLiteral("testtone: unknown action '%1' (on [freqHz] [levelDb] | off)")
                   .arg(action));
}

QJsonObject AutomationServer::doConnectWait(int timeoutMs, QLocalSocket* sock)
{
    if (!m_radioModel) {
        return err(QStringLiteral("no radio model available"));
    }
    if (m_radioModel->isConnected()) {
        clearLastConnectError();   // connected is connected — nothing is outstanding
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("connected"), true},
            {QStringLiteral("elapsedMs"), 0},
            {QStringLiteral("radio"), radioSnapshot(m_radioModel)},
        };
    }
    if (!sock) {
        return err(QStringLiteral("connect wait requires a live automation client"));
    }

    const int boundedTimeoutMs = std::clamp(timeoutMs, 1, 300000);
    auto wait = std::make_shared<ConnectWait>();
    wait->socket = sock;
    wait->timeoutMs = boundedTimeoutMs;
    wait->elapsed.start();
    wait->timer = new QTimer(this);
    wait->timer->setSingleShot(true);

    wait->connection = connect(m_radioModel, &RadioModel::connectionStateChanged,
                               this, [this, wait](bool connected) {
        if (connected) {
            finishConnectWait(wait, false);
        }
    });
    // A connect that FAILS emits connectionError and never emits
    // connectionStateChanged, so without this edge the wait had no way to hear
    // about it and sat out the full timeout before reporting the generic
    // "timed out" — the wrong diagnosis for a connect that already died (#4912).
    wait->errorConnection = connect(m_radioModel, &RadioModel::connectionError,
                                    this, [this, wait](const QString& msg) {
        wait->error = msg.trimmed().isEmpty()
            ? QStringLiteral("radio connection failed")
            : msg.trimmed();
        finishConnectWait(wait, false);
    });
    connect(wait->timer, &QTimer::timeout, this, [this, wait] {
        finishConnectWait(wait, true);
    });

    m_connectWaits.push_back(wait);
    wait->timer->start(boundedTimeoutMs);
    return deferredResponse();
}

void AutomationServer::finishConnectWait(const std::shared_ptr<ConnectWait>& wait,
                                         bool timedOut)
{
    if (!wait || wait->complete) {
        return;
    }

    wait->complete = true;
    if (wait->timer) {
        wait->timer->stop();
        wait->timer->deleteLater();
        wait->timer = nullptr;
    }
    QObject::disconnect(wait->connection);
    QObject::disconnect(wait->errorConnection);

    const auto newEnd = std::remove(m_connectWaits.begin(), m_connectWaits.end(), wait);
    m_connectWaits.erase(newEnd, m_connectWaits.end());

    QLocalSocket* socket = wait->socket;
    if (!socket || m_buffers.find(socket) == m_buffers.end()
        || socket->state() == QLocalSocket::UnconnectedState) {
        qCDebug(lcAutomation)
            << "dropping connect wait response because client disconnected";
        return;
    }

    const bool connected = m_radioModel && m_radioModel->isConnected();
    if (connected) {
        clearLastConnectError();
    }
    QJsonObject response{
        {QStringLiteral("ok"), connected},
        {QStringLiteral("connected"), connected},
        {QStringLiteral("elapsedMs"), static_cast<int>(wait->elapsed.elapsed())},
        {QStringLiteral("timeoutMs"), wait->timeoutMs},
    };
    if (connected) {
        response[QStringLiteral("radio")] = radioSnapshot(m_radioModel);
    } else {
        // `phase` says whether waiting again is useful (#4912): "connecting" means an
        // attempt is in flight (Hl2Backend::connectRadio() can park a request behind the
        // DSP open and succeed after a wait expires); "idle" means nothing is pending.
        const bool inFlight = m_radioModel && m_radioModel->isConnectAttemptInFlight();
        response[QStringLiteral("phase")] = inFlight ? QStringLiteral("connecting")
                                                     : QStringLiteral("idle");
        if (timedOut) {
            response[QStringLiteral("timeout")] = true;
            response[QStringLiteral("error")] =
                QStringLiteral("timed out waiting for radio connection");
        } else if (!wait->error.isEmpty()) {
            response[QStringLiteral("error")] = wait->error;
        } else {
            response[QStringLiteral("error")] =
                QStringLiteral("radio connection did not complete");
        }
        // The last deferred connect failure, whenever it happened. A verb that
        // replied {ok:true, deferred:true} and then failed is otherwise
        // unobservable from the client side; the age is what lets a caller tell
        // this attempt's failure from a stale one.
        if (!m_lastConnectError.isEmpty()) {
            response[QStringLiteral("lastError")] = m_lastConnectError;
            if (m_lastConnectErrorMs >= 0) {
                response[QStringLiteral("lastErrorAgeMs")] = static_cast<int>(
                    QDateTime::currentMSecsSinceEpoch() - m_lastConnectErrorMs);
            }
        }
    }

    writeJsonResponse(socket, response);
}

// Backend health snapshot: the backend's own view of the radio, deliberately not
// assembled from the models (which report what the operator asked for), so the
// two can be compared. Read-only and TX-safe.
namespace {
// One wording per reason, so the "off" and "aim" paths cannot drift -- and the
// reason comes FROM THE MODEL rather than being re-derived here.
//
// It used to be re-derived, by testing `connected` first. The model refuses on
// the declaration first and on the connection second, so a connected session of
// a family with no offline instrument was told to disconnect and retry -- the
// one retry that can never work, which is precisely the confusion two reasons
// exist to prevent (#5642 review). Taking the model's own verdict makes the two
// unable to disagree.
QString offlineHealthRefusal(RadioModel::OfflineAimResult why, const QString& family)
{
    if (why == RadioModel::OfflineAimResult::SessionConnected)
        return QStringLiteral(
            "telemetry: this session is connected, and there is ONE poller — "
            "aiming it would repoint the instrument the live session is "
            "reading, so its health would merge another radio's rows as its "
            "own. A connected session is already aimed at its own radio; "
            "disconnect first, or just read `health`");
    return QStringLiteral("telemetry: '%1' declares no offline health source, "
                          "so there is nothing to aim")
        .arg(family.isEmpty() ? QStringLiteral("this radio's family") : family);
}
}  // namespace

QJsonObject AutomationServer::doTelemetry(const QString& action, const QString& value)
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));
    if (action != QStringLiteral("target"))
        return err(QStringLiteral("telemetry requires an action (target)"));
    if (value.isEmpty())
        return err(QStringLiteral("telemetry target requires an IP, or 'off'"));

    // Aims an offline health source at a radio we are NOT connected to (typically
    // held by another client) without connecting: connectRadio() would write into
    // the holder's session, and broadcast discovery can't reach a radio behind a
    // gateway. Only read-only probes are sent. Gated by declaration: RadioModel
    // refuses when the target family declared no offline source, and that refusal is
    // reported, so a `sim` session can't put real datagrams on the wire.
    if (value.compare(QStringLiteral("off"), Qt::CaseInsensitive) == 0) {
        // "off" names no radio, so there is no address to resolve a family
        // from: it stops whatever this model currently holds, which is what the
        // caller means. offlineHealthFamily() is empty when nothing is held,
        // and the model then treats it as the no-op it is.
        const QString held = m_radioModel->offlineHealthFamily();
        const auto why =
            m_radioModel->setOfflineHealthTarget(held, QHostAddress());
        if (why != RadioModel::OfflineAimResult::Ok)
            return err(offlineHealthRefusal(why, held));
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("telemetry"), QStringLiteral("target")},
                           {QStringLiteral("target"), QJsonValue::Null}};
    }

    const QHostAddress addr(value);
    if (addr.isNull())
        return err(QStringLiteral("telemetry target: '%1' is not an IP address").arg(value));
    // Target validation (design note §2.1a: nothing may receive the 1 Hz, 60-byte
    // probe that nobody named; each `health` read renews the 5 s demand window).
    // Refused: multicast, broadcast, unspecified, and IPv6 (the poller binds AnyIPv4,
    // so IPv6 could never be sent). Off-subnet unicast is allowed (a radio behind a
    // gateway is the use case). Reply filters are sender address, isHermesLite2() and
    // a latch on the first answering MAC, so a mistyped address hosting an HPSDR
    // device has its readings believed; the latch only stops the responder changing.
    if (addr.protocol() == QAbstractSocket::IPv6Protocol) {
        return err(QStringLiteral(
                       "telemetry target: '%1' is IPv6, and this poller binds "
                       "an IPv4 socket — it would report unanswered polls for "
                       "datagrams that never left")
                       .arg(value));
    }
    // A directed broadcast (e.g. 192.168.50.255) is neither QHostAddress::Broadcast
    // nor multicast, and applyCadence() sets SO_BROADCAST, so check local interface
    // broadcasts explicitly. A remote segment's broadcast can't be identified without
    // its prefix.
    bool directedBroadcast = false;
    for (const QNetworkInterface& iface : QNetworkInterface::allInterfaces()) {
        const auto entries = iface.addressEntries();
        if (std::any_of(entries.cbegin(), entries.cend(),
                        [&addr](const QNetworkAddressEntry& e) {
                            return !e.broadcast().isNull() && e.broadcast() == addr;
                        })) {
            directedBroadcast = true;
            break;
        }
    }
    if (addr == QHostAddress::Broadcast || addr.isMulticast() || directedBroadcast
        || addr == QHostAddress::AnyIPv4 || addr == QHostAddress::Any
        || addr == QHostAddress::AnyIPv6) {
        return err(QStringLiteral(
                       "telemetry target: '%1' is a broadcast, multicast or "
                       "unspecified address — this sends one datagram a second "
                       "and must name a single radio")
                       .arg(value));
    }

    // The family comes from discovery for the target address, not this session's
    // m_family (set only by connectToRadio(), so default on a fresh app). An
    // undiscovered address is refused rather than probed with the session's family,
    // which would leak across families. (#5642)
    QString family;
    if (IConnectionAutomation* conn = connection()) {
        const QList<RadioInfo> radios = conn->automationLocalRadios();
        const auto it = std::find_if(radios.cbegin(), radios.cend(),
                                     [&addr](const RadioInfo& r) {
                                         return r.address == addr;
                                     });
        if (it != radios.cend())
            family = it->family;
    }
    // A radio this session is CONNECTED to is known even when discovery has
    // aged out, and refusing it there would be a worse answer than the model's
    // own "you are connected" refusal below.
    if (family.isEmpty() && m_radioModel->isConnected())
        family = m_radioModel->family();
    if (family.isEmpty()) {
        return err(QStringLiteral(
                       "telemetry target: no discovered radio at '%1' — this "
                       "aims a family's own instrument, so the radio has to be "
                       "one `connect list` can see")
                       .arg(value));
    }

    const auto why = m_radioModel->setOfflineHealthTarget(family, addr);
    if (why != RadioModel::OfflineAimResult::Ok)
        return err(offlineHealthRefusal(why, family));
    return QJsonObject{{QStringLiteral("ok"), true},
                       {QStringLiteral("telemetry"), QStringLiteral("target")},
                       {QStringLiteral("target"), addr.toString()},
                       {QStringLiteral("family"), family},
                       // Say plainly that nothing was connected, because the
                       // caller's next question is always "did that grab the
                       // radio?" and the answer must not require reading source.
                       {QStringLiteral("connected"), m_radioModel->isConnected()},
                       {QStringLiteral("readOnly"), true}};
}

QJsonObject AutomationServer::doHealth()
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));

    // Two sources, merged only when both are in play: the backend blanks its rows
    // while the link isn't delivering, while an offline source keeps answering.
    // Gated by hasOfflineHealth() (false until the selected family's source exists) so
    // a connected Flex/Icom snapshot never gains another family's rows. The backend
    // wins on key collision (in-band, our cadence). The merge rule is family-neutral
    // (backends/HealthSnapshotMerge.h); include no family header here.
    const IRadioBackend::HealthSnapshot snap =
        m_radioModel->hasOfflineHealth()
            ? mergeHealthSnapshots(
                  m_radioModel->offlineHealthRows(),          // base: offline
                  m_radioModel->backendHealthSnapshot())      // winner: in-band
            : m_radioModel->backendHealthSnapshot();
    if (snap.isEmpty()) {
        // Still a real state: no backend AND nothing offline to say. Name it
        // rather than returning an empty object the caller has to guess about.
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("connected"), m_radioModel->isConnected()},
                           {QStringLiteral("rows"), QJsonArray{}}};
    }

    QJsonArray rows;
    for (const QString& key : snap.order) {
        QJsonObject row;
        row[QStringLiteral("key")] = key;
        if (const auto label = snap.labels.constFind(key); label != snap.labels.constEnd())
            row[QStringLiteral("label")] = *label;
        if (const auto sect = snap.sections.constFind(key); sect != snap.sections.constEnd())
            row[QStringLiteral("section")] = *sect;
        // A key absent from `values` means "the radio never reported this",
        // which the dialog renders as "not reported". Preserve that as JSON
        // null rather than coercing to 0 or "" — the difference between "the
        // FIFO is empty" and "we were never told" is the whole value of the row.
        const auto v = snap.values.constFind(key);
        row[QStringLiteral("value")] = v != snap.values.constEnd()
            ? QJsonValue::fromVariant(*v)
            : QJsonValue(QJsonValue::Null);
        rows.append(row);
    }

    return QJsonObject{{QStringLiteral("ok"), true},
                       {QStringLiteral("connected"), m_radioModel->isConnected()},
                       {QStringLiteral("rows"), rows}};
}

// ── TX test-signal control (#3646) ──────────────────────────────────────────
// `txtest twotone` starts the radio's two-tone test (a modulated signal that
// exercises ALC / PEP / linearity meters a steady carrier can't). `txtest off`
// stops it. Keying is gated by AETHER_AUTOMATION_ALLOW_TX, and the TX watchdog
// still backstops it. NOTE: two-tone does not pass through the mic/speech
// processor, so it does not exercise the compression meter — that needs a real
// mic-audio source (DAX TX), which is a separate, larger effort.
QJsonObject AutomationServer::doTxTest(const QString& action)
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));
    auto& tx = m_radioModel->transmitModel();

    if (action == QLatin1String("off") || action == QLatin1String("stop")) {
        const bool stopped = stopCapturedInput(TxController::Activity::Tune);
        releaseEdgeHandsBackPolicing();
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("txtest"), QStringLiteral("off")},
                           {QStringLiteral("stopped"), stopped}};
    }
    if (action == QLatin1String("twotone")) {
        // CAPABILITY, NOT FAMILY (Constitution II/III). The question is whether
        // the backend behind this verb has a two-tone generator, and only Flex
        // does: `transmit set tune_mode=two_tone` is read by FlexBackend alone.
        // Every other backend drives the same button into a single carrier —
        // Icom's setTune(), the HL2's test tone at zero offset — so a family
        // check written for Icom would have left HL2 certifying two-tone RF it
        // never produced. Refuse before the TX gate: this is about what the
        // evidence would claim, so it is wrong to key even when TX is allowed.
        if (!m_radioModel->backendCapabilities().twoToneGenerator) {
            return err(QStringLiteral("two-tone generation is not implemented on this radio; "
                                      "use ordinary TUNE for a single tone"));
        }
        if (!m_txAllowed)
            return err(QStringLiteral("blocked: txtest keys the transmitter — "
                                      "set AETHER_AUTOMATION_ALLOW_TX=1 to allow"));
        if (!tx.tuneAvailable()) {
            return err(QStringLiteral("tune carrier is unavailable in the current radio mode"));
        }
        const std::shared_ptr<TxController> controller = txController();
        if (!controller || !controller->capture(TxController::Activity::Tune).start(true)) {
            return err(QStringLiteral("two-tone transmit request was refused"));
        }
        qCInfo(lcAutomation) << "txtest two-tone started (ALLOW_TX)";
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("txtest"), QStringLiteral("twotone")}};
    }
    return err(QStringLiteral("unknown txtest action: ") + action + QStringLiteral(" (twotone|off)"));
}

// ── Manual notch filters (#4780) ────────────────────────────────────────────
// A Flex TNF, or the WDSP null that stands in for one on a radio with no DSP of
// its own. Everything goes through TnfModel's operator setters so the intent
// reaches IRadioBackend rather than stopping at the model, and `list` reports
// the radio's declared capabilities beside the notches: an empty list on a
// radio that cannot notch is otherwise indistinguishable from a notch that was
// placed and silently dropped.
QJsonObject AutomationServer::doNotch(const QString& action, const QString& arg)
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));
    auto& tnf = m_radioModel->tnfModel();

    const auto snapshot = [&tnf]() {
        QJsonArray notches;
        for (const auto& entry : tnf.tnfs()) {
            notches.append(QJsonObject{
                {QStringLiteral("id"), entry.id},
                {QStringLiteral("freqMhz"), entry.freqMhz},
                {QStringLiteral("widthHz"), entry.widthHz},
                {QStringLiteral("depth"), entry.depthDb},
                {QStringLiteral("permanent"), entry.permanent},
            });
        }
        return notches;
    };

    if (action == QLatin1String("list")) {
        const RadioCapabilities caps = m_radioModel->backendCapabilities();
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("notch"), QStringLiteral("list")},
            {QStringLiteral("enabled"), tnf.globalEnabled()},
            // Reported alongside the notches so a test can tell "the radio
            // cannot notch" apart from "the notch was dropped" — the two look
            // identical from an empty list.
            {QStringLiteral("maxNotchFilters"), caps.maxNotchFilters},
            {QStringLiteral("minWidthHz"), caps.notchMinWidthHz},
            {QStringLiteral("hasDepth"), caps.notchHasDepth},
            {QStringLiteral("notches"), snapshot()},
        };
    }

    if (action == QLatin1String("add")) {
        const QStringList parts = arg.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (parts.isEmpty())
            return err(QStringLiteral("notch add requires a frequency in MHz"));
        bool ok = false;
        const double freqMhz = parts.at(0).toDouble(&ok);
        if (!ok || freqMhz <= 0.0)
            return err(QStringLiteral("notch add: bad frequency: ") + parts.at(0));
        // The width argument is accepted but the model owns the create width
        // (TnfModel::createTnf), and a Flex assigns its own regardless. Echoed
        // back as `requestedWidthHz` so a caller reads it as a request that was
        // not honoured rather than assuming the notch is that wide — `notches`
        // in the same reply carries the width it actually got. Still validated:
        // silently swallowing a typo would be the worse half of both readings.
        double requestedWidthHz = 0.0;
        if (parts.size() > 1) {
            bool widthOk = false;
            requestedWidthHz = parts.at(1).toDouble(&widthOk);
            if (!widthOk || requestedWidthHz <= 0.0)
                return err(QStringLiteral("notch add: bad width: ") + parts.at(1));
        }
        tnf.createTnf(freqMhz);
        QJsonObject reply{{QStringLiteral("ok"), true},
                          {QStringLiteral("notch"), QStringLiteral("add")},
                          {QStringLiteral("freqMhz"), freqMhz},
                          {QStringLiteral("notches"), snapshot()}};
        if (requestedWidthHz > 0.0)
            reply.insert(QStringLiteral("requestedWidthHz"), requestedWidthHz);
        return reply;
    }

    if (action == QLatin1String("set")) {
        const QStringList parts = arg.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (parts.isEmpty())
            return err(QStringLiteral("notch set requires an id"));
        bool ok = false;
        const int id = parts.at(0).toInt(&ok);
        if (!ok)
            return err(QStringLiteral("notch set: bad id: ") + parts.at(0));
        if (tnf.tnf(id) == nullptr)
            return err(QStringLiteral("notch set: no notch with id ") + parts.at(0));
        bool touched = false;
        for (int i = 1; i < parts.size(); ++i) {
            const QString& token = parts.at(i);
            const int eq = token.indexOf(QLatin1Char('='));
            if (eq <= 0)
                return err(QStringLiteral("notch set: expected key=value, got ") + token);
            const QString key = token.left(eq);
            const QString value = token.mid(eq + 1);
            bool valueOk = false;
            if (key == QLatin1String("freq")) {
                const double mhz = value.toDouble(&valueOk);
                if (!valueOk)
                    return err(QStringLiteral("notch set: bad freq: ") + value);
                tnf.setTnfFreq(id, mhz);
                touched = true;
            } else if (key == QLatin1String("width")) {
                const int hz = value.toInt(&valueOk);
                if (!valueOk)
                    return err(QStringLiteral("notch set: bad width: ") + value);
                tnf.setTnfWidth(id, hz);
                touched = true;
            } else if (key == QLatin1String("depth")) {
                const int depth = value.toInt(&valueOk);
                if (!valueOk)
                    return err(QStringLiteral("notch set: bad depth: ") + value);
                tnf.setTnfDepth(id, depth);
                touched = true;
            } else {
                return err(QStringLiteral("notch set: unknown key: ") + key
                           + QStringLiteral(" (freq|width|depth)"));
            }
        }
        if (!touched)
            return err(QStringLiteral("notch set requires at least one of "
                                      "freq=<mhz> width=<hz> depth=<1-3>"));
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("notch"), QStringLiteral("set")},
                           {QStringLiteral("id"), id},
                           {QStringLiteral("notches"), snapshot()}};
    }

    if (action == QLatin1String("remove")) {
        bool ok = false;
        const int id = arg.trimmed().toInt(&ok);
        if (!ok)
            return err(QStringLiteral("notch remove requires an id"));
        if (tnf.tnf(id) == nullptr)
            return err(QStringLiteral("notch remove: no notch with id ") + arg.trimmed());
        tnf.requestRemoveTnf(id);
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("notch"), QStringLiteral("remove")},
                           {QStringLiteral("id"), id},
                           {QStringLiteral("notches"), snapshot()}};
    }

    if (action == QLatin1String("enable")) {
        const QString value = arg.trimmed();
        if (value.isEmpty())
            return err(QStringLiteral("notch enable requires 0 or 1"));
        const bool on = parseBool(value);
        tnf.requestGlobalTnfEnabled(on);
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("notch"), QStringLiteral("enable")},
                           {QStringLiteral("enabled"), tnf.globalEnabled()}};
    }

    return err(QStringLiteral("unknown notch action: ") + action
               + QStringLiteral(" (list|add|set|remove|enable)"));
}

// ── ATU control (#3646) ─────────────────────────────────────────────────────
// `atu bypass` takes the tuner out of circuit (no TX), so meter readings see
// the raw load instead of a recalled antenna match — essential before TX meter
// measurements. `atu start` runs a tune cycle (keys TX → gated by ALLOW_TX).
QJsonObject AutomationServer::doAtu(const QString& action)
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));

    if (action == QLatin1String("bypass")) {
        const std::shared_ptr<TxController> controller = txController(false);
        if (!controller || !controller->capture(TxController::Activity::Atu).bypassAtu()) {
            return err(QStringLiteral("ATU bypass request was refused"));
        }
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("atu"), QStringLiteral("bypass")}};
    }
    if (action == QLatin1String("start") || action == QLatin1String("tune")) {
        if (!m_txAllowed)
            return err(QStringLiteral("blocked: atu start keys the transmitter — "
                                      "set AETHER_AUTOMATION_ALLOW_TX=1 to allow"));
        const std::shared_ptr<TxController> controller = txController();
        if (!controller || !controller->capture(TxController::Activity::Atu).start()) {
            return err(QStringLiteral("ATU transmit request was refused"));
        }
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("atu"), QStringLiteral("start")}};
    }
    return err(QStringLiteral("unknown atu action: ") + action + QStringLiteral(" (bypass|start)"));
}

// Stop only this authorization lifetime's captured contributions. The desktop
// actor remains shared, but a CAT/TCI/operator contribution to that same
// operation is not ours to stop. Invalidate before any synchronous notification.
void AutomationServer::forceUnkey(const char* reason)
{
    const QPointer<AutomationServer> self(this);
    ++m_txPermissionEpoch;
    const bool changing = std::exchange(m_txAuthorizationChanging, true);
    const auto restore = qScopeGuard([self, changing] {
        if (self) {
            self->m_txAuthorizationChanging = changing;
        }
    });
    const std::shared_ptr<TxController> controller = std::exchange(m_txController, {});
    const bool hadWork = controller && controller->hasWork();
    clearTxBridgeInitiated();
    if (controller) {
        controller->invalidate();
    }
    if (hadWork) {
        qCWarning(lcAutomation).noquote() << "TX force-unkey:" << reason;
    }
}

std::shared_ptr<TxController> AutomationServer::txController(bool mayKey)
{
    if (!m_radioModel || (mayKey && !m_txAllowed) || m_readOnly || m_txAuthorizationChanging) {
        return {};
    }
    if (!m_txController || !m_txController->valid()) {
        const QPointer<AutomationServer> self(this);
        const QPointer<RadioModel> radio(m_radioModel);
        forceUnkey("automation transmit session changed");
        if (!self || !radio || radio != m_radioModel || (mayKey && !m_txAllowed)
            || m_readOnly || m_txAuthorizationChanging) {
            return {};
        }
        m_txController = std::make_shared<TxController>(radio);
        const std::weak_ptr<TxController> weak = m_txController;
        m_txController->setAdmissionObserver([self, weak] {
            const std::shared_ptr<TxController> controller = weak.lock();
            if (self && controller && controller == self->m_txController) {
                self->markTxBridgeInitiated();
            }
        });
    }
    return m_txController;
}

QJsonObject AutomationServer::invokeTxAction(QObject* object, const QString& target,
                                             const QString& action, const QString& value)
{
    const QPointer<AutomationServer> self(this);
    const QPointer<QObject> guardedObject(object);
    const std::shared_ptr<TxController> controller = txController();
    if (!self || !guardedObject) {
        return err(QStringLiteral("scoped control disappeared during preparation"));
    }
    const bool requiresTx = txActionRequiresPermission(object, action, value) || bool(controller);
    TxKeyingAction::Prepared prepared = prepareTxKeyingAction(object, controller, action, value);
    if (!self) { return err(QStringLiteral("bridge disappeared during preparation")); }
    if (!prepared) {
        return err(QStringLiteral("transmit control has no scoped action for '")
                   + action + QStringLiteral("': ") + target);
    }
    deferInvokeAction(std::move(prepared), requiresTx);
    return {{QStringLiteral("ok"), true}, {QStringLiteral("target"), target},
            {QStringLiteral("action"), action}, {QStringLiteral("deferred"), true}};
}

void AutomationServer::markTxBridgeInitiated()
{
    if (!m_radioModel || !m_txController || !m_txController->hasWork()) {
        return;
    }
    const TxCoordinator::Operation operation = m_radioModel->transmitOperation();
    if (m_txBridgeInitiated && operation.sameOperation(m_txBridgeOperation)) {
        return; // Repeating key-on never buys another watchdog interval.
    }
    m_txBridgeOperation = operation;
    m_txKeyClock.start();
    m_txBridgeInitiated = true;
}

void AutomationServer::clearTxBridgeInitiated()
{
    m_txKeyClock.invalidate();
    m_txBridgeOperation = {};
    m_txBridgeInitiated = false;
}

bool AutomationServer::txBridgeOwnsCurrentTransmit() const
{
    return m_txBridgeInitiated && m_txController && m_txController->hasWork();
}

// TX safety watchdog (#3646). The poller runs while automation TX permission is
// enabled, but it enforces only on a transmission claimed by an accepted
// TX-capable bridge action (m_txBridgeInitiated). Operator MOX/TUNE and
// WSPR/DAX/TCI transmissions are therefore outside its ownership.
// The limit is AETHER_AUTOMATION_TX_MAX_MS (default 20 s).
void AutomationServer::onTxWatchdog()
{
    if (!txBridgeOwnsCurrentTransmit()) {
        clearTxBridgeInitiated();
        return;
    }
    if (m_txKeyClock.isValid() && m_txKeyClock.elapsed() >= m_txMaxKeyMs) {
        forceUnkey("max continuous key time exceeded");
    }
}

void AutomationServer::deferInvokeAction(std::function<void()> action, bool transmitAction)
{
    const quint64 epoch = m_txPermissionEpoch;
    const QPointer<RadioModel> radio = m_radioModel;
    const QPointer<AutomationServer> self(this);
    QTimer::singleShot(0, this, [self, epoch, radio, action = std::move(action), transmitAction] {
        if (!self || (transmitAction && (!self->m_txAllowed || self->m_readOnly
            || epoch != self->m_txPermissionEpoch || radio != self->m_radioModel))) {
            return;
        }
        action();
        // The action carries its own captured Input. Admission arms policing;
        // revocation invalidates it immediately, including within nested loops.
        // Never stop whichever *new* authorization is current on return.
    });
}

QJsonObject AutomationServer::doSlice(const QString& action, const QString& arg)
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));
    RadioModel* radio = m_radioModel;

    if (action == QLatin1String("add")) {
        // Pre-check radio-wide slot capacity. Slices are a radio resource shared
        // across MultiFlex clients, so a create is refused when every slot is
        // taken — even if WE hold only one. Surface that synchronously instead
        // of issuing a command the radio will silently reject. (#3646)
        int freeSlots = 0;
        QString occupant;
        for (int id = 0; id < radio->maxSlices(); ++id) {
            if (!radio->isSlotOurs(id) && !radio->isSlotForeign(id)) freeSlots++;
            else if (radio->isSlotForeign(id) && occupant.isEmpty())
                occupant = radio->foreignSliceOwnerStation(id);
        }
        if (freeSlots == 0) {
            QString msg = QStringLiteral("refused: no free slice slot (radio at its ")
                + QString::number(radio->maxSlices()) + QStringLiteral("-slice limit");
            if (!occupant.isEmpty())
                msg += QStringLiteral("; a foreign client '") + occupant + QStringLiteral("' holds a slot");
            return err(msg + QStringLiteral(")"));
        }

        // An omitted value asks for default placement; an explicit value gets
        // the same parse/range rule as every other MHz-taking verb, so a
        // malformed one is refused rather than becoming a default-frequency
        // request — see refuseUntunableMhz().
        double freq = 0.0;
        if (!arg.isEmpty()) {
            if (const auto refusal = refuseUntunableMhz(QStringLiteral("slice add"), arg, freq))
                return *refusal;
        }
        const bool accepted = arg.isEmpty()
            ? radio->addSlice()
            : radio->addSliceOnPan(radio->panId(), freq);
        if (!accepted) {
            return err(QStringLiteral("refused: radio did not accept slice creation"));
        }
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("slice"), QStringLiteral("add")},
                           {QStringLiteral("freq"), arg.isEmpty() ? QJsonValue() : QJsonValue(freq)},
                           {QStringLiteral("requested"), true},
                           {QStringLiteral("sliceCount"), radio->slices().size()}};
    }
    if (action == QLatin1String("remove")) {
        bool okId = false;
        const int id = arg.toInt(&okId);
        if (!okId)
            return err(QStringLiteral("slice remove requires a slice id"));
        if (radio->slices().size() <= 1)
            return err(QStringLiteral("refused: cannot remove the last slice"));
        if (!radio->slice(id))
            return err(QStringLiteral("no slice with id ") + arg);
        if (!radio->removeSlice(id)) {
            return err(QStringLiteral("refused: radio did not accept slice removal"));
        }
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("slice"), QStringLiteral("remove")},
                           {QStringLiteral("id"), id}};
    }
    if (action == QLatin1String("select")) {
        bool okId = false;
        const int id = arg.toInt(&okId);
        SliceModel* s = okId ? radio->slice(id) : nullptr;
        if (!s)
            return err(QStringLiteral("slice select requires a valid slice id"));
        // Through the SliceModel setter, not raw wire text. This used to send
        // `slice set N active=1` straight at the connection, which is Flex text
        // a seam backend never sees — so on a Hermes-Lite 2 the verb reported ok
        // and selected nothing. setActive() emits the identical command for a
        // Flex AND the operator-issued signal a seam backend needs, so this is
        // strictly the same behaviour there and correct behaviour here.
        //
        // Same reasoning as `slice tx` immediately below, which already routes
        // through the model for exactly this reason.
        s->setActive(true);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("slice"), QStringLiteral("select")},
                           {QStringLiteral("id"), id},
                           {QStringLiteral("active"), s->isActive()}};
    }
    if (action == QLatin1String("tx")) {
        // Make slice <id> the TX slice — the literal external-split transition
        // (rigctld set_split_vfo 1 VFOB) bottoms out here. Set-only via the same
        // SliceModel chokepoint the CAT split path uses; the radio enforces
        // single-TX and clears the prior TX slice, so we never clear it
        // client-side (radio-authoritative). The txSlice flag flips only when
        // the radio echoes status back, so callers re-poll `get slices`. (#3646)
        bool okId = false;
        const int id = arg.toInt(&okId);
        if (!okId)
            return err(QStringLiteral("slice tx requires a slice id"));
        SliceModel* s = radio->slice(id);
        if (!s)
            return err(QStringLiteral("no slice with id ") + arg);
        if (s->isTxSlice())
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("slice"), QStringLiteral("tx")},
                               {QStringLiteral("id"), id}, {QStringLiteral("alreadyTx"), true}};
        s->setTxSlice(true);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("slice"), QStringLiteral("tx")},
                           {QStringLiteral("id"), id}, {QStringLiteral("requested"), true}};
    }
    if (action == QLatin1String("diversity")) {
        const QStringList parts = arg.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (parts.size() != 2) {
            return err(QStringLiteral("slice diversity requires '<slice-id> <on|off>'"));
        }
        bool okId = false;
        const int id = parts.at(0).toInt(&okId);
        SliceModel* slice = okId ? radio->slice(id) : nullptr;
        if (!slice) {
            return err(QStringLiteral("slice diversity requires a valid slice id"));
        }
        const QString state = parts.at(1).trimmed().toLower();
        const bool validState = state == QLatin1String("1")
            || state == QLatin1String("true") || state == QLatin1String("on")
            || state == QLatin1String("0") || state == QLatin1String("false")
            || state == QLatin1String("off");
        if (!validState) {
            return err(QStringLiteral("slice diversity state must be on or off"));
        }
        const bool enabled = parseBool(state);
        slice->setDiversity(enabled);
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("slice"), QStringLiteral("diversity")},
                           {QStringLiteral("id"), id},
                           {QStringLiteral("enabled"), enabled},
                           {QStringLiteral("requested"), true}};
    }
    if (action == QLatin1String("centerlock")) {
        const QStringList parts = arg.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (parts.size() != 2) {
            return err(QStringLiteral("slice centerlock requires '<slice-id> <on|off>'"));
        }
        bool okId = false;
        const int id = parts.at(0).toInt(&okId);
        if (!okId || !radio->slice(id)) {
            return err(QStringLiteral("slice centerlock requires a valid slice id"));
        }
        const QString state = parts.at(1).trimmed().toLower();
        const bool validState = state == QLatin1String("1")
            || state == QLatin1String("true") || state == QLatin1String("on")
            || state == QLatin1String("0") || state == QLatin1String("false")
            || state == QLatin1String("off");
        if (!validState) {
            return err(QStringLiteral("slice centerlock state must be on or off"));
        }
        if (!m_sliceCenterLockHandler) {
            return err(QStringLiteral("slice centerlock handler is unavailable"));
        }
        return m_sliceCenterLockHandler(id, parseBool(state));
    }

    if (action == QLatin1String("link")) {
        const QStringList parts = arg.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (parts.size() != 3) {
            return err(QStringLiteral(
                "slice link requires '<slice-id-a> <slice-id-b> <on|off>'"));
        }
        bool okA = false;
        bool okB = false;
        const int aId = parts.at(0).toInt(&okA);
        const int bId = parts.at(1).toInt(&okB);
        if (!okA || !okB || !radio->slice(aId) || !radio->slice(bId)) {
            return err(QStringLiteral("slice link requires two valid slice ids"));
        }
        const QString state = parts.at(2).trimmed().toLower();
        const bool validState = state == QLatin1String("1")
            || state == QLatin1String("true") || state == QLatin1String("on")
            || state == QLatin1String("0") || state == QLatin1String("false")
            || state == QLatin1String("off");
        if (!validState) {
            return err(QStringLiteral("slice link state must be on or off"));
        }
        if (!m_sliceLinkHandler) {
            return err(QStringLiteral("slice link handler is unavailable"));
        }
        return m_sliceLinkHandler(aId, bId, parseBool(state));
    }
    if (action == QLatin1String("mode")) {
        const QString requestedMode = arg.trimmed().toUpper();
        if (requestedMode.isEmpty()) {
            return err(QStringLiteral("slice mode requires a mode name (e.g. USB or DSTR)"));
        }

        SliceModel* s = nullptr;
        for (SliceModel* candidate : radio->slices()) {
            if (candidate->isActive()) {
                s = candidate;
                break;
            }
        }
        if (!s && !radio->slices().isEmpty()) {
            s = radio->slices().first();
        }
        if (!s) {
            return err(QStringLiteral("no slice available to set mode on"));
        }

        const QStringList modes = s->modeList();
        bool supported = modes.isEmpty();
        for (const QString& mode : modes) {
            if (mode.compare(requestedMode, Qt::CaseInsensitive) == 0) {
                supported = true;
                break;
            }
        }
        if (!supported) {
            return err(QStringLiteral("mode '") + requestedMode
                       + QStringLiteral("' not in mode list: ")
                       + modes.join(QLatin1Char(',')));
        }

        const bool unchanged = s->mode().compare(requestedMode, Qt::CaseInsensitive) == 0;
        if (!unchanged) {
            s->setMode(requestedMode);
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("slice"), QStringLiteral("mode")},
                           {QStringLiteral("id"), s->sliceId()},
                           {QStringLiteral("mode"), requestedMode},
                           {QStringLiteral("unchanged"), unchanged},
                           {QStringLiteral("requested"), !unchanged}};
    }
    if (action == QLatin1String("filter")) {
        // Set the RX passband explicitly: "slice filter <lowHz> <highHz>".
        //
        // Use the desktop setter and its explicit Operator filter origin,
        // including the same polarity normalization and adaptive-filter epoch
        // as the UI. The typed request reaches the backend; the returned
        // desktop value is not proof that hardware has applied it.
        const QStringList parts =
            arg.trimmed().split(QRegularExpression(QStringLiteral("[\\s,]+")),
                                Qt::SkipEmptyParts);
        if (parts.size() != 2) {
            return err(QStringLiteral(
                "slice filter requires '<lowHz> <highHz>' (e.g. '-3000 -150' for LSB, "
                "'150 3000' for USB, '-4000 4000' for a carrier-straddling AM passband)"));
        }
        bool okLow = false, okHigh = false;
        const int low = parts[0].toInt(&okLow);
        const int high = parts[1].toInt(&okHigh);
        if (!okLow || !okHigh)
            return err(QStringLiteral("slice filter edges must be integers in Hz"));
        if (low >= high)
            return err(QStringLiteral("slice filter low edge must be below the high edge"));

        SliceModel* s = nullptr;
        for (SliceModel* candidate : radio->slices()) {
            if (candidate->isActive()) { s = candidate; break; }
        }
        if (!s && !radio->slices().isEmpty())
            s = radio->slices().first();
        if (!s)
            return err(QStringLiteral("no slice available to set a filter on"));

        s->setFilterWidth(low, high);
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("slice"), QStringLiteral("filter")},
                           {QStringLiteral("id"), s->sliceId()},
                           {QStringLiteral("mode"), s->mode()},
                           {QStringLiteral("requestedLow"), low},
                           {QStringLiteral("requestedHigh"), high},
                           // Post-normalization values actually held by the model.
                           {QStringLiteral("filterLow"), s->filterLow()},
                           {QStringLiteral("filterHigh"), s->filterHigh()}};
    }
    if (action == QLatin1String("filterpreset")) {
        QString requested = arg.trimmed().toUpper();
        if (requested.startsWith(QLatin1String("FIL"))) {
            requested.remove(0, 3);
        }
        bool okPreset = false;
        const int presetId = requested.toInt(&okPreset);
        const RxFilterControl control = radio->radioFilterControl();
        const auto preset = std::find_if(
            control.presets.cbegin(), control.presets.cend(),
            [presetId](const RxFilterPreset& candidate) {
                return candidate.id == presetId;
            });
        if (!okPreset || preset == control.presets.cend()) {
            return err(QStringLiteral(
                "slice filterpreset requires a radio-advertised preset (e.g. FIL1)"));
        }

        SliceModel* s = nullptr;
        for (SliceModel* candidate : radio->slices()) {
            if (candidate->isActive()) {
                s = candidate;
                break;
            }
        }
        if (!s && !radio->slices().isEmpty()) {
            s = radio->slices().first();
        }
        if (!s) {
            return err(QStringLiteral("no slice available to select a filter preset on"));
        }

        radio->selectRadioFilterPreset(s->sliceId(), presetId);
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("slice"), QStringLiteral("filterpreset")},
                           {QStringLiteral("id"), s->sliceId()},
                           {QStringLiteral("presetId"), presetId},
                           {QStringLiteral("preset"), preset->label},
                           {QStringLiteral("requested"), true}};
    }
    if (action == QLatin1String("agc")) {
        // "slice agc <off|slow|med|fast> [threshold 0..100]" — drive the RX AGC
        // through the same operator setters the RX applet uses, so the change
        // emits field-specific receiveAgcRequested intents through the seam.
        const QStringList parts =
            arg.trimmed().split(QRegularExpression(QStringLiteral("[\\s,]+")),
                                Qt::SkipEmptyParts);
        if (parts.isEmpty())
            return err(QStringLiteral(
                "slice agc requires '<off|slow|med|fast> [threshold]'"));
        const QString mode = parts[0].toLower();
        static const QStringList kModes{QStringLiteral("off"), QStringLiteral("slow"),
                                        QStringLiteral("med"), QStringLiteral("fast")};
        if (!kModes.contains(mode))
            return err(QStringLiteral("agc mode must be one of: ")
                       + kModes.join(QLatin1Char('/')));
        int threshold = -1;
        if (parts.size() >= 2) {
            bool okT = false;
            threshold = parts[1].toInt(&okT);
            if (!okT || threshold < 0 || threshold > 100)
                return err(QStringLiteral("agc threshold must be an integer 0..100"));
        }

        SliceModel* s = nullptr;
        for (SliceModel* candidate : radio->slices()) {
            if (candidate->isActive()) { s = candidate; break; }
        }
        if (!s && !radio->slices().isEmpty())
            s = radio->slices().first();
        if (!s)
            return err(QStringLiteral("no slice available to set AGC on"));

        // Threshold first: when enabling AGC, host DSP receives the new mode
        // with the requested threshold already in its pair. These are two
        // field edits (when changed), not an atomic multi-field operation.
        if (threshold >= 0)
            s->setAgcThreshold(threshold);
        s->setAgcMode(mode);
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("slice"), QStringLiteral("agc")},
                           {QStringLiteral("id"), s->sliceId()},
                           {QStringLiteral("agcMode"), s->agcMode()},
                           {QStringLiteral("agcThreshold"), s->agcThreshold()}};
    }
    if (action == QLatin1String("dsp")) {
        // "slice dsp <nr|nb|nb2|anf|squelch> <on|off> [level 0..100] [fill 0..4]"
        //
        // Drives the same operator setters the applets use, so the change emits
        // the *CommandIssued intent and reaches the seam. Added because the
        // existing routes were untestable from a bridge: the RX applet's DSP
        // toggles carry no objectName and no accessibleName, so invoke() cannot
        // address them, and the keyboard shortcut for NR cycles through the
        // HOST-side NR2/NR4 chain and may never reach the slice at all. A
        // control that cannot be driven cannot be certified.
        const QStringList parts =
            arg.trimmed().split(QRegularExpression(QStringLiteral("[\\s,]+")),
                                Qt::SkipEmptyParts);
        if (parts.size() < 2)
            return err(QStringLiteral(
                "slice dsp requires '<nr|nb|nb2|anf|squelch> <on|off> [level] "
                "[fill]'"));
        const QString which = parts[0].toLower();
        // `nb2` is its own control name rather than a third state of `nb`,
        // because the grammar here is <control> <on|off> and bending it into
        // <control> <off|nb|nb2> would break every existing caller of `nb off`.
        // Turning nb2 ON is what selects the second blanker; turning either off
        // turns the blanker off, which is what the operator's button does too.
        static const QStringList kWhich{QStringLiteral("nr"), QStringLiteral("nb"),
                                        QStringLiteral("nb2"),
                                        QStringLiteral("anf"), QStringLiteral("squelch")};
        if (!kWhich.contains(which))
            return err(QStringLiteral("slice dsp control must be one of: ")
                       + kWhich.join(QLatin1Char('/')));

        // NB2 is a host-side stage: refuse it on a radio without one, before
        // slice resolution, rather than let the slice reach Advanced and stick
        // there (a radio's `nb=1` echo cannot downgrade a host kind). Reads the
        // capability, not RadioModel::hasHostNoiseBlanker(), whose isConnected()
        // gate is for the button; same read as `get hostnb`.
        if (which == QLatin1String("nb2")
            && !radio->backendCapabilities().hasHostNoiseBlanker)
            return err(QStringLiteral(
                "slice dsp nb2: this radio does not run a host-side noise "
                "blanker (use 'nb' for its own — see get hostnb)"));
        const QString state = parts[1].toLower();
        if (state != QLatin1String("on") && state != QLatin1String("off"))
            return err(QStringLiteral("slice dsp state must be on or off"));
        const bool on = (state == QLatin1String("on"));
        int level = -1;
        if (parts.size() >= 3) {
            bool okL = false;
            level = parts[2].toInt(&okL);
            if (!okL || level < 0 || level > 100)
                return err(QStringLiteral("slice dsp level must be an integer 0..100"));
        }
        // A FOURTH argument, and only nb2 has one: WDSP's fill mode, 0..4. Left
        // alone when absent, so a script that only switches blankers does not
        // silently reset the operator's choice of fill.
        int fill = -1;
        if (parts.size() >= 4) {
            if (which != QLatin1String("nb2"))
                return err(QStringLiteral("only 'nb2' takes a fill argument"));
            bool okF = false;
            fill = parts[3].toInt(&okF);
            if (!okF || !AetherSDR::isValidNoiseBlankerFill(fill))
                return err(QStringLiteral(
                    "slice dsp nb2 fill must be an integer 0..4 "
                    "(0 zero, 1 sample-hold, 2 mean-hold, 3 hold-sample, "
                    "4 interpolate)"));
        }

        SliceModel* s = nullptr;
        for (SliceModel* candidate : radio->slices()) {
            if (candidate->isActive()) { s = candidate; break; }
        }
        if (!s && !radio->slices().isEmpty())
            s = radio->slices().first();
        if (!s)
            return err(QStringLiteral("no slice available"));

        const auto receiveDsp = radio->backendCapabilities().receiveDspControl;
        bool available = true;
        if (which == QLatin1String("nr")) {
            available = radio->radioSideNoiseReductionAvailable(s->mode());
        } else if (which == QLatin1String("anf")) {
            available = radio->radioSideAutoNotchAvailable(s->mode());
        } else if (receiveDsp && which != QLatin1String("squelch")) {
            available = receiveDsp->supports(ReceiveDspControl::Feature::Nb, s->mode());
        }
        if (on && !available) {
            if (receiveDsp) {
                return err(QStringLiteral("refused: %1 is unavailable in receive mode %2")
                           .arg(which, s->mode()));
            }
            return err(which == QLatin1String("nr")
                ? QStringLiteral("refused: this radio has no radio-side noise reduction")
                : QStringLiteral("refused: this radio has no auto notch"));
        }
        // Set the level before enabling. Confirmed receivers merge these
        // field-specific requests into their pending recipe independently.
        if (which == QLatin1String("nr")) {
            if (level >= 0) s->setNrLevel(level);
            s->setNr(on);
        } else if (which == QLatin1String("nb") || which == QLatin1String("nb2")) {
            if (level >= 0) s->setNbLevel(level);
            if (fill >= 0)
                s->setNbFill(static_cast<AetherSDR::NoiseBlankerFill>(fill));
            const bool advanced = which == QLatin1String("nb2");
            s->setNbKind(!on ? AetherSDR::NoiseBlankerKind::Off
                             : advanced ? AetherSDR::NoiseBlankerKind::Advanced
                                        : AetherSDR::NoiseBlankerKind::Impulse);
        } else if (which == QLatin1String("anf")) {
            if (level >= 0) { s->setAnfLevel(level); }
            s->setAnf(on);
        } else {
            s->setSquelch(on, level >= 0 ? level : s->squelchLevel());
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("slice"), QStringLiteral("dsp")},
                           {QStringLiteral("id"), s->sliceId()},
                           {QStringLiteral("control"), which},
                           {QStringLiteral("on"), on},
                           {QStringLiteral("level"), level}};
    }
    if (action == QLatin1String("txant") || action == QLatin1String("rxant")) {
        // Set the transmit/receive antenna port deterministically. The GUI
        // controls are QMenu::exec() popups an invoke() can't drive without
        // blocking the event loop, so route through the same SliceModel
        // setTxAntenna/setRxAntenna chokepoints the menus use. Lets a driver
        // enforce/establish the dummy-load antenna before any TX-safety gate —
        // read back with `get slice tx txAntenna`/`rxAntenna`. (#3646)
        const bool tx = (action == QLatin1String("txant"));
        const QString ant = arg.trimmed();
        if (ant.isEmpty())
            return err(QStringLiteral("slice ") + action + QStringLiteral(" requires an antenna port (e.g. ANT2)"));
        SliceModel* s = nullptr;
        if (tx) for (SliceModel* c : radio->slices()) if (c->isTxSlice())  { s = c; break; }
        if (!s) for (SliceModel* c : radio->slices()) if (c->isActive()) { s = c; break; }
        if (!s && !radio->slices().isEmpty()) s = radio->slices().first();
        if (!s)
            return err(QStringLiteral("no slice available to set antenna on"));
        const QStringList opts = tx ? s->txAntennaList() : s->rxAntennaList();
        if (!opts.isEmpty() && !opts.contains(ant))
            return err(QStringLiteral("antenna '") + ant + QStringLiteral("' not in antenna list: ")
                       + opts.join(QLatin1Char(',')));
        if (tx) s->setTxAntenna(ant); else s->setRxAntenna(ant);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("slice"), action},
                           {QStringLiteral("id"), s->sliceId()},
                           {tx ? QStringLiteral("txAntenna") : QStringLiteral("rxAntenna"), ant},
                           {QStringLiteral("requested"), true}};
    }
    if (action == QLatin1String("rxsource") || action == QLatin1String("source")) {
        if (!m_sliceReceiveSourceHandler) {
            return err(QStringLiteral("slice rxsource is unavailable in this app instance"));
        }
        return m_sliceReceiveSourceHandler(arg);
    }
    if (action == QLatin1String("fixture")) {
        const QStringList parts = arg.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (parts.isEmpty()) {
            return err(QStringLiteral("slice fixture requires a slice id"));
        }
        if (parts.size() > 2) {
            return err(QStringLiteral("slice fixture accepts only: <slice id> [letter]"));
        }
        bool okId = false;
        const int id = parts.at(0).toInt(&okId);
        if (!okId) {
            return err(QStringLiteral("slice fixture requires a numeric slice id"));
        }
        const QString letter = parts.value(1);
        QString error;
        if (!radio->automationApplySliceFixture(id, letter, &error)) {
            return err(error);
        }

        QJsonObject response{{QStringLiteral("ok"), true},
                             {QStringLiteral("slice"), QStringLiteral("fixture")},
                             {QStringLiteral("id"), id},
                             {QStringLiteral("sliceCount"), radio->slices().size()}};
        SliceModel* s = radio->slice(id);
        if (s) {
            response[QStringLiteral("letter")] = s->letter();
        }
        return response;
    }
    if (action == QLatin1String("clearfixture")) {
        bool okId = false;
        const int id = arg.toInt(&okId);
        if (!okId) {
            return err(QStringLiteral("slice clearfixture requires a slice id"));
        }
        QString error;
        if (!radio->automationRemoveSliceFixture(id, &error)) {
            return err(error);
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("slice"), QStringLiteral("clearfixture")},
                           {QStringLiteral("id"), id},
                           {QStringLiteral("sliceCount"), radio->slices().size()}};
    }
    if (action == QLatin1String("tone")) {
        // "slice tone <off|ctcss_tx> [freq]" — a FlexRadio slice carries a single
        // TX CTCSS tone, so the mode pair is off/ctcss_tx (see MemoryCsvCompat,
        // which degrades CHIRP's richer taxonomy onto exactly these two).
        const QStringList parts =
            arg.trimmed().split(QRegularExpression(QStringLiteral("[\\s,]+")),
                                Qt::SkipEmptyParts);
        if (parts.isEmpty())
            return err(QStringLiteral(
                "slice tone requires '<off|ctcss_tx> [freq]'"));
        if (parts.size() > 2)
            return err(QStringLiteral(
                "slice tone takes '<off|ctcss_tx> [freq]' and nothing more ('")
                + parts[2] + QStringLiteral("' is unexpected)"));
        const QString mode = parts[0].toLower();
        static const QStringList kToneModes{QStringLiteral("off"),
                                            QStringLiteral("ctcss_tx")};
        if (!kToneModes.contains(mode))
            return err(QStringLiteral("tone mode must be one of: ")
                       + kToneModes.join(QLatin1Char('/')));
        QString toneValue;
        if (parts.size() >= 2) {
            bool okF = false;
            const double hz = parts[1].toDouble(&okF);
            // Against the SAME table the operator's dropdown is built from
            // (core/CtcssTones.h), not a range: a bare 0 < f <= 300 bound
            // accepted 123.4 Hz, which is not a CTCSS tone and which no
            // operator could dial in from the applet.
            if (!okF || !isCtcssFrequency(hz))
                return err(QStringLiteral(
                    "tone freq must be a standard CTCSS tone in Hz "
                    "(67.0 .. 254.1, e.g. 100.0)"));
            toneValue = QString::number(hz, 'f', 1);
        }

        SliceModel* s = nullptr;
        for (SliceModel* candidate : radio->slices()) {
            if (candidate->isActive()) { s = candidate; break; }
        }
        if (!s && !radio->slices().isEmpty())
            s = radio->slices().first();
        if (!s)
            return err(QStringLiteral("no slice available to set tone on"));

        // Value before mode: enabling ctcss_tx while the old tone is still set
        // would key the repeater on the wrong tone for one round trip.
        if (!toneValue.isEmpty())
            s->setFmToneValue(toneValue);
        s->setFmToneMode(mode);
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("slice"), QStringLiteral("tone")},
                           {QStringLiteral("id"), s->sliceId()},
                           {QStringLiteral("fmToneMode"), s->fmToneMode()},
                           {QStringLiteral("fmToneValue"), s->fmToneValue()}};
    }

    if (action == QLatin1String("offset")) {
        // "slice offset <simplex|up|down> [mhz]" — repeater duplex. The offset
        // magnitude is unsigned; the direction carries the sign.
        const QStringList parts =
            arg.trimmed().split(QRegularExpression(QStringLiteral("[\\s,]+")),
                                Qt::SkipEmptyParts);
        if (parts.isEmpty())
            return err(QStringLiteral(
                "slice offset requires '<simplex|up|down> [mhz]'"));
        if (parts.size() > 2)
            return err(QStringLiteral(
                "slice offset takes '<simplex|up|down> [mhz]' and nothing more "
                "('") + parts[2] + QStringLiteral("' is unexpected)"));
        const QString dir = parts[0].toLower();
        static const QStringList kDirs{QStringLiteral("simplex"),
                                       QStringLiteral("up"),
                                       QStringLiteral("down")};
        if (!kDirs.contains(dir))
            return err(QStringLiteral("offset direction must be one of: ")
                       + kDirs.join(QLatin1Char('/')));
        double offsetMhz = -1.0;
        if (parts.size() >= 2) {
            bool okM = false;
            offsetMhz = parts[1].toDouble(&okM);
            if (!okM || !std::isfinite(offsetMhz))
                return err(QStringLiteral("offset must be a frequency in MHz"));
            // The same bound both GUI spinboxes carry (RxApplet.cpp,
            // VfoWidget.cpp: setRange(0.0, 100.0)), so the bridge cannot
            // request duplex no operator could dial in.
            if (offsetMhz < 0.0 || offsetMhz > 100.0)
                return err(QStringLiteral(
                    "offset magnitude must be 0..100 MHz"));
        }

        SliceModel* s = nullptr;
        for (SliceModel* candidate : radio->slices()) {
            if (candidate->isActive()) { s = candidate; break; }
        }
        if (!s && !radio->slices().isEmpty())
            s = radio->slices().first();
        if (!s)
            return err(QStringLiteral("no slice available to set offset on"));

        // Magnitude before direction, so a single request never leaves the radio
        // briefly duplexing by a stale offset.
        if (offsetMhz >= 0.0)
            s->setFmRepeaterOffsetFreq(offsetMhz);
        s->setRepeaterOffsetDir(dir);
        // ...and then the field that actually moves the transmitter. Direction
        // and magnitude each send only their own key; tx_offset_freq is a
        // separate one the radio carries in its own right (FlexBackend
        // decodes it as its own value), so without this a slice records
        // "down, 5 MHz" and still transmits on the receive frequency. Last,
        // so the split is only armed once both operands are in place — and
        // unconditional, because a direction unchanged from its current value
        // still has to recompute against a magnitude that just moved.
        s->setTxOffsetFreq(SliceModel::txOffsetForDirection(
            dir, s->fmRepeaterOffsetFreq()));
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("slice"), QStringLiteral("offset")},
                           {QStringLiteral("id"), s->sliceId()},
                           {QStringLiteral("repeaterOffsetDir"), s->repeaterOffsetDir()},
                           {QStringLiteral("fmRepeaterOffsetFreq"),
                            s->fmRepeaterOffsetFreq()},
                           {QStringLiteral("txOffsetFreq"), s->txOffsetFreq()}};
    }

    return err(QStringLiteral("unknown slice action: ") + action
               + QStringLiteral(" (") + sliceActionList() + QStringLiteral(")"));
}

QJsonObject AutomationServer::doInterlock(const QString& action, const QString& arguments)
{
    if (action != QLatin1String("probe")) {
        return err(QStringLiteral("interlock requires probe source=<tokens> [vox=0|1] [owner=local|other]"));
    }
    if (arguments.size() > 192) {
        return err(QStringLiteral("interlock probe arguments too long"));
    }
    QMap<QString, QString> options;
    const QStringList fields = arguments.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    for (const QString& field : fields) {
        const qsizetype equals = field.indexOf(QLatin1Char('='));
        if (equals < 0) {
            return err(QStringLiteral("interlock probe requires key=value options"));
        }
        const QString key = field.left(equals);
        if ((key != QLatin1String("source") && key != QLatin1String("vox")
             && key != QLatin1String("owner")) || options.contains(key)) {
            return err(QStringLiteral("unknown or duplicate interlock probe option"));
        }
        options.insert(key, field.mid(equals + 1));
    }
    static const QRegularExpression sourcePattern(QStringLiteral("\\A[A-Z0-9_,]{0,128}\\z"));
    const QString source = options.value(QStringLiteral("source"));
    const QString vox = options.value(QStringLiteral("vox"), QStringLiteral("0"));
    const QString owner = options.value(QStringLiteral("owner"), QStringLiteral("local"));
    if (!options.contains(QStringLiteral("source")) || !sourcePattern.match(source).hasMatch()
        || (vox != QLatin1String("0") && vox != QLatin1String("1"))
        || (owner != QLatin1String("local") && owner != QLatin1String("other"))) {
        return err(QStringLiteral("invalid source, vox or owner for interlock probe"));
    }
    return RadioModel::automationInterlockProbe(source, vox == QLatin1String("1"),
                                               owner == QLatin1String("local"));
}

QJsonObject AutomationServer::doGps(const QString& action, const QString& format)
{
    if (!m_radioModel) {
        return err(QStringLiteral("no radio model available"));
    }
    if (m_radioModel->isConnected()) {
        return err(QStringLiteral(
            "gps fixtures are disconnected-only; disconnect from the radio first"));
    }

    GpsDelta delta;
    if (action == QLatin1String("clearfixture")) {
        delta.status = QString();
        delta.fixState = GpsFixState::Unknown;
        delta.positionValid = false;
        delta.source = QString();
        delta.date = QString();
        delta.tracked = 0;
        delta.visible = 0;
        delta.grid = QString();
        delta.altitude = QString();
        delta.lat = QString();
        delta.lon = QString();
        delta.time = QString();
        delta.speed = QString();
        delta.track = QString();
        delta.freqError = QString();
        QString error;
        if (!m_radioModel->automationApplyGpsFixture(
                delta, QString(), QStringLiteral("auto"), false, QString(),
                &error)) {
            return err(error);
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("gps"), QStringLiteral("clearfixture")}};
    }
    if (action == QLatin1String("fixfixture")) {
        const QString state = format.toUpper();
        if (state == QLatin1String("3D")) {
            delta.fixState = GpsFixState::ThreeD;
        } else if (state == QLatin1String("2D")) {
            delta.fixState = GpsFixState::TwoD;
        } else if (state == QLatin1String("TIME_ONLY")) {
            delta.fixState = GpsFixState::TimeOnly;
        } else if (state == QLatin1String("NO_FIX")) {
            delta.fixState = GpsFixState::NoFix;
        } else if (state == QLatin1String("UNKNOWN")) {
            delta.fixState = GpsFixState::Unknown;
        } else {
            return err(QStringLiteral("gps fixfixture requires 3D, 2D, TIME_ONLY, NO_FIX or UNKNOWN"));
        }
        QString error;
        if (!m_radioModel->automationApplyGpsFixture(
                delta, m_radioModel->oscState(), m_radioModel->oscSetting(),
                m_radioModel->oscLocked(), m_radioModel->gpsNtpServerAddress(), &error)) {
            return err(error);
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("gps"), QStringLiteral("fixfixture")},
                           {QStringLiteral("snapshot"), gpsSnapshot(m_radioModel)}};
    }
    if (action != QLatin1String("fixture")) {
        return err(QStringLiteral(
            "unknown gps action: ") + action
            + QStringLiteral(" (fixture|fixfixture|clearfixture)"));
    }

    const QString profile = format.trimmed().toLower();
    if (profile != QLatin1String("6000")
        && profile != QLatin1String("8000")) {
        return err(QStringLiteral("gps fixture requires 6000 or 8000"));
    }

    delta.status = QStringLiteral("Locked");
    delta.fixState = GpsFixState::Unknown;
    // The dashboard, APRS beacon and clock agreement gate on the normalized
    // validity flag, not on the "Locked" prose, so the fixture must carry it.
    delta.positionValid = true;
    delta.source = QStringLiteral("GPSDO");
    delta.time = QDateTime::currentDateTimeUtc().time()
                     .toString(QStringLiteral("HH:mm:ss'Z'"));
    delta.speed = QStringLiteral("0 kts");
    delta.track = QString();
    if (profile == QLatin1String("6000")) {
        // Live FLEX-6700 GPSDO captures use hemisphere + degrees + decimal
        // minutes. The dashboard intentionally consumes that radio text via
        // the same parseGpsCoordinate() path as production status.
        delta.tracked = 9;
        delta.visible = 12;
        // Use the public Mount Wilson Observatory for shareable visual-test
        // artifacts; the coordinate parser unit test retains the exact live
        // FLEX-6700 capture values.
        delta.grid = QStringLiteral("DM04xf");
        delta.altitude = QStringLiteral("1742 m");
        delta.lat = QStringLiteral("N 34 13.464");
        delta.lon = QStringLiteral("W 118 03.450");
        delta.freqError = QStringLiteral("18 ppb");
    } else {
        // Exercise the decimal-coordinate and course fields from the
        // FLEX-8600 wire format while keeping shareable visual-test artifacts
        // pinned to the public Mount Wilson Observatory. Parser tests retain
        // the exact clean-room firmware 4.2.18 capture values.
        delta.tracked = 8;
        delta.visible = 28;
        delta.grid = QStringLiteral("DM04xf");
        delta.altitude = QStringLiteral("1742 m");
        delta.lat = QStringLiteral("34.224400000");
        delta.lon = QStringLiteral("-118.057500000");
        delta.track = QStringLiteral("273.4");
        delta.freqError = QStringLiteral("274 ppb");
    }
    QString error;
    if (!m_radioModel->automationApplyGpsFixture(
            delta, QStringLiteral("gpsdo"), QStringLiteral("auto"), true,
            profile == QLatin1String("8000")
                ? QStringLiteral("192.0.2.80") : QString(),
            &error)) {
        return err(error);
    }

    return QJsonObject{{QStringLiteral("ok"), true},
                       {QStringLiteral("gps"), QStringLiteral("fixture")},
                       {QStringLiteral("profile"), profile},
                       {QStringLiteral("snapshot"), gpsSnapshot(m_radioModel)}};
}

// Wideband bandscope gate (HL2, endpoint 0x04): status / on / off. The only route
// to Hl2Backend's `bandscope.enable` (a diagnostic with no UI; operator shape is
// #5535). Enabled: one 2048-sample block/s, ~0.11 Mbit/s vs ~3.3 ungated. Cannot
// key: refuses to arm while keyed and only sets a receive-side bit. Readings
// land in `health` (Converter), uncalibrated and pre-DDC.
QJsonObject AutomationServer::doBandscope(const QString& action)
{
    RadioModel* radio = m_radioModel;
    if (!radio)
        return err(QStringLiteral("no radio model available"));
    // Asks whether the BACKEND declares the namespace, not whether it is an
    // HL2 by family string (#5262 M1): a future backend answering the same
    // verb should not be excluded by name.
    if (!radio->backendDeclaresExtension(QStringLiteral("hl2"))) {
        return err(QStringLiteral(
            "bandscope: this radio has no wideband bandscope — endpoint 0x04 "
            "is a Hermes-Lite 2 feature"));
    }
    IRadioBackend* backend = radio->backend();
    if (!backend)
        return err(QStringLiteral("no backend attached"));

    // Read STRAIGHT OFF the health snapshot rather than inventing a second
    // readback path: those rows are already the gate's published state, and a
    // status that could disagree with `health` would be worse than none.
    auto report = [backend](const QString& what) {
        const auto snap = backend->healthSnapshot();
        auto row = [&snap](const char* key) {
            return QJsonValue::fromVariant(
                snap.values.value(QString::fromLatin1(key)));
        };
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("bandscope"), what},
            {QStringLiteral("enabled"), row("bandscopeEnabled")},
            {QStringLiteral("ep4Packets"), row("ep4Packets")},
            {QStringLiteral("ep4Drops"), row("ep4Drops")},
            {QStringLiteral("ep4Rewinds"), row("ep4Rewinds")},
            {QStringLiteral("blocks"), row("bandscopeBlocks")},
            {QStringLiteral("timeouts"), row("bandscopeTimeouts")},
            // Absent until a block has arrived, AND absent again once the
            // newest one is older than kHeadroomMaxAgeMs — the gate can be
            // stopped mid-session, and a value that is no longer being
            // measured must not be served as a current one. The rows carry an
            // invalid variant in both cases, which lands here as a JSON null
            // rather than as a fabricated 0.00 dBFS. adcObservedAgoMs below is
            // NOT expired with them: it is what tells a caller which of the
            // two silences it is looking at.
            {QStringLiteral("adcPeakDbfs"), row("adcPeakDbfs")},
            {QStringLiteral("adcRmsDbfs"), row("adcRmsDbfs")},
            {QStringLiteral("adcDcDbfs"), row("adcDcDbfs")},
            {QStringLiteral("adcDcCodes"), row("adcDcCodes")},
            {QStringLiteral("adcCrestDb"), row("adcCrestDb")},
            {QStringLiteral("adcClippedPerBlock"), row("adcClippedPerBlock")},
            {QStringLiteral("adcObservedAgoMs"), row("adcObservedAgoMs")},
        };
    };

    const QString verb = action.isEmpty() ? QStringLiteral("status") : action.toLower();
    if (verb == QLatin1String("status"))
        return report(verb);
    if (verb != QLatin1String("on") && verb != QLatin1String("off"))
        return err(QStringLiteral("bandscope: expected status, on or off"));

    const bool on = (verb == QLatin1String("on"));
    // Same synchronous-extension contract doFreqCal and hostnb document: the
    // HL2 answers inside invokeExtension, so a direct connection lands before
    // the call returns, and a backend that does not answer is reported as
    // unsupported rather than as an empty success.
    bool answered = false;
    bool failed = false;
    QString failure;
    const quint64 rid = ++m_extensionRequestId;
    auto okConn = connect(backend, &IRadioBackend::extensionResult, this,
                          [&](quint64 id, const QVariant&) {
        if (id != rid) return;
        answered = true;
    }, Qt::DirectConnection);
    auto errConn = connect(backend, &IRadioBackend::extensionError, this,
                           [&](quint64 id, const QString& msg) {
        if (id != rid) return;
        answered = true;
        failed = true;
        failure = msg;
    }, Qt::DirectConnection);
    backend->invokeExtension(QStringLiteral("hl2"),
                             QStringLiteral("bandscope.enable"), rid, QVariant(on));
    disconnect(okConn);
    disconnect(errConn);
    if (!answered)
        return err(QStringLiteral("this backend does not implement bandscope.enable"));
    if (failed)
        return err(failure);
    // Reported from the SNAPSHOT and not from the request: the gate runs on the
    // I/O thread and publishes its real state on LinkCounters, so a row that
    // still reads off here means the enable has not landed yet — or was refused
    // because the link is down. Echoing `on` back would hide both.
    return report(verb);
}

// ── Manual frequency calibration (HL2) ───────────────────────────
// get / set <ppb> / from_vfo <reference_mhz> / reset. Only reachable on
// radios whose host owns the correction (RadioCapabilities::
// hostFrequencyCalibration).
QJsonObject AutomationServer::doFreqCal(const QString& action, const QString& value)
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));
    if (!m_radioModel->backendCapabilities().hostFrequencyCalibration) {
        // Refuse rather than store. On a radio that calibrates itself there is
        // nothing to apply this to, and a bridge test that "passed" against a
        // stored-but-inert number would be testing nothing.
        return err(QStringLiteral("freqcal: this radio calibrates its own reference"));
    }

    const RadioSettingsScope scope = m_radioModel->settingsScope();
    auto report = [&scope](const QString& what) {
        const int ppb = Hl2FreqCal::loadPpb(scope);
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("freqcal"), what},
            {QStringLiteral("ppb"), ppb},
            {QStringLiteral("ppm"), ppb / 1000.0},
            {QStringLiteral("effectiveClockHz"), Hl2FreqCal::effectiveClockHz(ppb)},
        };
    };

    const QString verb = action.isEmpty() ? QStringLiteral("get") : action.toLower();

    if (verb == QLatin1String("get"))
        return report(QStringLiteral("get"));

    // Mutating verbs need a radio identity. With an empty radioId the write
    // would land on the family-wide default row and be inherited by every other
    // radio of this family, so refuse rather than return ok:true against a
    // number that contaminated the wrong radios (AGENTS.md).
    if (verb != QLatin1String("get") && scope.radioId().isEmpty()) {
        return err(QStringLiteral("freqcal: no radio identity yet — connect the radio "
                                  "before calibrating"));
    }

    auto applyPpb = [this](int ppb) {
        m_radioModel->invokeBackendExtension(QStringLiteral("hl2"),
                                             QStringLiteral("freqcal.set"), 0,
                                             QVariant(ppb));
    };

    if (verb == QLatin1String("reset")) {
        applyPpb(0);
        return report(QStringLiteral("reset"));
    }

    if (verb == QLatin1String("set")) {
        bool ok = false;
        const int ppb = value.trimmed().toInt(&ok);
        if (!ok)
            return err(QStringLiteral("freqcal set requires an integer ppb value"));
        if (ppb != Hl2FreqCal::clampPpb(ppb)) {
            return err(QStringLiteral("freqcal set: %1 ppb is outside +/-%2 ppb")
                           .arg(ppb).arg(Hl2FreqCal::kMaxPpb));
        }
        applyPpb(ppb);
        return report(QStringLiteral("set"));
    }

    if (verb == QLatin1String("from_vfo")) {
        bool ok = false;
        const double refMhz = value.trimmed().toDouble(&ok);
        if (!ok || !(refMhz > 0.0))
            return err(QStringLiteral("freqcal from_vfo requires a reference in MHz"));
        double dialledHz = 0.0;
        for (SliceModel* s : m_radioModel->slices()) {
            if (s && s->isActive()) { dialledHz = s->frequency() * 1.0e6; break; }
        }
        if (!(dialledHz > 0.0))
            return err(QStringLiteral("freqcal from_vfo: no active slice to read"));
        const int ppb = Hl2FreqCal::ppbFromZeroBeat(refMhz * 1.0e6, dialledHz);
        // Same refusal the UI makes: a clamped result means the capture was of
        // the wrong signal, and committing it would move every band.
        if (ppb == Hl2FreqCal::kMinPpb || ppb == Hl2FreqCal::kMaxPpb) {
            return err(QStringLiteral("freqcal from_vfo: %1 MHz against a %2 MHz "
                                      "reference is more than 50 ppm — wrong signal?")
                           .arg(dialledHz / 1.0e6, 0, 'f', 6).arg(refMhz, 0, 'f', 6));
        }
        applyPpb(ppb);
        QJsonObject o = report(QStringLiteral("from_vfo"));
        o.insert(QStringLiteral("referenceMhz"), refMhz);
        o.insert(QStringLiteral("dialledMhz"), dialledHz / 1.0e6);
        return o;
    }

    return err(QStringLiteral("freqcal: unknown action '%1' (get|set|from_vfo|reset)")
                   .arg(action));
}

QJsonObject AutomationServer::doDroopCal(const QString& action, const QString& value)
{
    Q_UNUSED(value);
    const QString verb = action.isEmpty() ? QStringLiteral("status") : action.toLower();
    if (verb != QLatin1String("status") && verb != QLatin1String("start")
        && verb != QLatin1String("stop") && verb != QLatin1String("apply")
        && verb != QLatin1String("discard")) {
        return err(QStringLiteral("droopcal: unknown action '%1' (status|start|stop|apply|discard)")
                       .arg(action));
    }
    return QJsonObject::fromVariantMap(requestDroopCalibration(
        m_radioModel ? m_radioModel->backend() : nullptr, verb));
}

// ── VFO tuning (#3646) ──────────────────────────────────────────────────────
// Set a slice's frequency (MHz). The most fundamental control the VfoWidget
// couldn't expose (it's custom-painted). Honors the slice lock guard. An
// optional slice id targets a specific slice directly — without it the active
// slice is tuned (the original behavior), which forced external scripts into a
// racy select → tune → restore flap when driving a non-active slice.
QJsonObject AutomationServer::doTune(const QString& value, const QString& id)
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));
    // Parse and range-check the value — see refuseUntunableMhz().
    double mhz = 0.0;
    if (const auto refusal = refuseUntunableMhz(QStringLiteral("tune"), value, mhz))
        return *refusal;

    int sliceId = -1;  // -1 = active slice
    if (!id.isEmpty()) {
        bool okId = false;
        sliceId = id.toInt(&okId);
        if (!okId || sliceId < 0)
            return err(QStringLiteral("tune: sliceId must be a non-negative integer"));
    }

    if (m_tuneHandler) {
        return m_tuneHandler(mhz, sliceId);
    }

    SliceModel* s = nullptr;
    if (sliceId >= 0) {
        for (SliceModel* c : m_radioModel->slices())
            if (c->sliceId() == sliceId) { s = c; break; }
        if (!s)
            return err(QStringLiteral("no slice with id ") + QString::number(sliceId));
        // Mirror the GUI path's Multi-Flex gate (MainWindow::automationTune):
        // a headless caller must not drive another client's slice either.
        if (!m_radioModel->sliceMayBelongToUs(sliceId))
            return err(QStringLiteral("refused: slice ") + QString::number(sliceId)
                       + QStringLiteral(" belongs to another client"));
    } else {
        for (SliceModel* c : m_radioModel->slices())
            if (c->isActive()) { s = c; break; }
        if (!s && !m_radioModel->slices().isEmpty())
            s = m_radioModel->slices().first();
        if (!s)
            return err(QStringLiteral("no slice to tune"));
    }
    if (s->isLocked())
        return err(QStringLiteral("refused: slice ") + s->letter() + QStringLiteral(" is VFO-locked"));

    s->setFrequency(mhz);
    // The reply echoes the REQUEST: SliceModel::setFrequency() assigns the value
    // before sending `slice tune`, and the radio's value arrives later in
    // applyStatus(). Confirming would mean waiting on that status in
    // MainWindow::automationTune (the m_tuneHandler path the app takes).
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("tune"), mhz},
                       {QStringLiteral("sliceId"), s->sliceId()}, {QStringLiteral("letter"), s->letter()}};
}

// Liveness plus the producer->consumer meter join. Liveness: models hold their
// last value (a revoked session still answers `get model=pan`), so per-class ages
// say whether data is still coming. The join: a gauge that stopped moving is
// either a dead link or a broken join, and one call distinguishes them.
QJsonObject AutomationServer::doLiveness()
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));

    const auto live = m_radioModel->dataLiveness();
    const auto& meters = m_radioModel->meterModel();

    // -1 is "never, this session" and must not render as a large age. The
    // distinction is the diagnostic: never-arrived is a wiring fault, and
    // arrived-then-stopped is a link fault.
    auto ageOrNever = [](qint64 ms) -> QJsonValue {
        return ms < 0 ? QJsonValue(QJsonValue::Null) : QJsonValue(static_cast<double>(ms));
    };

    QJsonObject liveness{
        {QStringLiteral("connected"), m_radioModel->isConnected()},
        {QStringLiteral("spectrumAgeMs"), ageOrNever(live.spectrumMs)},
        {QStringLiteral("audioAgeMs"), ageOrNever(live.audioMs)},
        {QStringLiteral("meterAgeMs"), ageOrNever(live.meterMs)},
        {QStringLiteral("note"),
         QStringLiteral("null means NEVER this session — a wiring fault. A large "
                        "number means it arrived and stopped — a link fault.")},
    };

    if (IRadioBackend* backend = m_radioModel->backend()) {
        const auto ls = backend->linkStats();
        if (ls.reported) {
            liveness.insert(QStringLiteral("linkAlive"), ls.alive);
            liveness.insert(QStringLiteral("rxPackets"),
                            static_cast<double>(ls.rxPackets));
            // TX BYTES, because "is anything leaving" is half of every transmit
            // diagnosis and nothing exposed it. A keyed radio with a flat
            // txBytes counter says the audio never left this computer; one that
            // climbs while forward power stays at zero says it left and the
            // radio did not use it — two completely different investigations.
            liveness.insert(QStringLiteral("txBytes"),
                            static_cast<double>(ls.txBytes));
            liveness.insert(QStringLiteral("rxPacketsLost"),
                            static_cast<double>(ls.rxPacketsLost));
            // Delivery timing (gapMaxMs = longest gap between socket wakeups in the window).
            // -1 means not measured and renders null, never zero: a stream-only transport
            // (protocol-1) has no request/response to time, so rttMs = -1.
            auto msOrUnmeasured = [](int ms) -> QJsonValue {
                return ms < 0 ? QJsonValue(QJsonValue::Null)
                              : QJsonValue(static_cast<double>(ms));
            };
            liveness.insert(QStringLiteral("gapMaxMs"), msOrUnmeasured(ls.gapMaxMs));
            liveness.insert(QStringLiteral("gapMs"), msOrUnmeasured(ls.gapMs));
            liveness.insert(QStringLiteral("jitterMs"), msOrUnmeasured(ls.jitterMs));
            liveness.insert(QStringLiteral("rttMs"), msOrUnmeasured(ls.rttMs));
        }
    }

    // The join. One row per meter the UI can actually show, plus a tail of
    // anything the backend publishes that nothing renders.
    QJsonArray join;
    QStringList publishedNowhere, surfaceStarved, unitDisagreements;
    for (const auto& surf : kMeterSurfaces) {
        if (!surf.rendered) {
            continue;
        }
        const QString key = QString::fromLatin1(surf.key);
        const int colon = key.indexOf(QLatin1Char(':'));
        const int idx = meters.findMeter(key.left(colon), key.mid(colon + 1));
        const MeterDef* def = idx >= 0 ? meters.meterDef(idx) : nullptr;
        const qint64 age = idx >= 0 ? meters.valueAgeMs(idx) : -1;

        const QString declared = def ? def->unit : QString();
        const QString accepted = QString::fromLatin1(surf.acceptedUnits);
        // SET MEMBERSHIP, not equality — the consumer may legitimately handle
        // several units, and asking "are these the same string" reported a
        // healthy meter as broken forever. Through the shared predicate in
        // MeterSurfaces.h, because a private copy of it here is how the
        // `radiocert` table went on emitting the old answer (§1.38).
        const bool disagrees = def && !meterUnitAccepted(accepted, declared);
        if (disagrees) {
            unitDisagreements
                << QStringLiteral("%1 (backend declares %2; the consumer handles only %3)")
                       .arg(key, declared, accepted);
        }
        if (idx < 0)
            surfaceStarved << key;

        join.append(QJsonObject{
            {QStringLiteral("meter"), key},
            {QStringLiteral("definedByBackend"), idx >= 0},
            {QStringLiteral("declaredUnit"), declared},
            {QStringLiteral("consumerAccepts"), accepted},
            {QStringLiteral("unitDisagrees"), disagrees},
            {QStringLiteral("ageMs"), static_cast<double>(age)},
            {QStringLiteral("consumer"), QString::fromLatin1(surf.consumer)},
            {QStringLiteral("surfaces"), QString::fromLatin1(surf.surfaces)},
        });
    }

    // The other direction: what the backend publishes that no surface reads.
    for (int idx : meters.definedIndices()) {
        const MeterDef* def = meters.meterDef(idx);
        if (!def)
            continue;
        const QString key = def->source + QLatin1Char(':') + def->name;
        if (meterHasRenderedSurface(key)) {
            continue;
        }
        publishedNowhere << key;
    }

    QJsonObject out{{QStringLiteral("ok"), true},
                    {QStringLiteral("liveness"), liveness},
                    {QStringLiteral("meterJoin"), join}};
    if (!unitDisagreements.isEmpty()) {
        out.insert(QStringLiteral("unitDisagreements"),
                   QJsonArray::fromStringList(unitDisagreements));
    }
    if (!surfaceStarved.isEmpty()) {
        // A surface exists and no backend meter feeds it. On a radio whose
        // protocol has no such meter this is expected, not a defect — which is
        // exactly why it is reported as a list rather than as a failure.
        out.insert(QStringLiteral("surfacesWithNoProducer"),
                   QJsonArray::fromStringList(surfaceStarved));
    }
    if (!publishedNowhere.isEmpty()) {
        out.insert(QStringLiteral("publishedButRenderedNowhere"),
                   QJsonArray::fromStringList(publishedNowhere));
    }
    return out;
}

// `controls map` / `controls scrub`: the CI-V control registry the backend
// compiles against, joined with what it has seen on the wire this session, so
// the answer can't drift from the code. `map` is read-only and works without a
// radio. `scrub` re-asserts each control at its current value; PTT, tuner and
// power-off are excluded.
QJsonObject AutomationServer::doControls(const QString& action, const QString& arg)
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));
    IRadioBackend* backend = m_radioModel->backend();
    if (!backend)
        return err(QStringLiteral("no backend available"));

    const QString a = action.trimmed().toLower();
    if (a != QLatin1String("map") && a != QLatin1String("scrub")
        && a != QLatin1String("meters"))
        return err(QStringLiteral("controls requires an action (map|meters|scrub)"));

    // Not TX-gated, unlike `civ send` (a raw frame can carry 1C 00 and key). `scrub`
    // never sends raw frames: it drives named seam verbs, excludes ptt/tuner/power
    // (controlScrub's kNeverScrub), and re-sends each control's CURRENT value, so
    // TX-plane rows re-assert without keying. `map` and `meters` are read-only.
    // A backend that doesn't answer leaves `answered` false: reported unsupported.
    bool answered = false;
    bool failed = false;
    QVariant payload;
    QString failure;
    const quint64 rid = ++m_extensionRequestId;
    auto okConn = connect(backend, &IRadioBackend::extensionResult, this,
                          [&](quint64 id, const QVariant& v) {
        if (id != rid) return;
        answered = true;
        payload = v;
    }, Qt::DirectConnection);
    auto errConn = connect(backend, &IRadioBackend::extensionError, this,
                           [&](quint64 id, const QString& msg) {
        if (id != rid) return;
        answered = true;
        failed = true;
        failure = msg;
    }, Qt::DirectConnection);

    backend->invokeExtension(QStringLiteral("icom"),
                             a == QLatin1String("map")    ? QStringLiteral("controls.map")
                             : a == QLatin1String("meters") ? QStringLiteral("controls.meters")
                                                            : QStringLiteral("controls.scrub"),
                             rid, arg.trimmed());
    disconnect(okConn);
    disconnect(errConn);

    if (!answered) {
        return err(QStringLiteral(
            "this backend has no control registry — `controls` is Icom-only today"));
    }
    if (failed)
        return err(failure);

    QJsonObject out{{QStringLiteral("ok"), true}, {QStringLiteral("controls"), a}};
    out.insert(QStringLiteral("result"), QJsonValue::fromVariant(payload));
    return out;
}

// Raw CI-V send and the frame trace (FB accepted, FA rejected, or silence: the
// IC-705 silently ignores a malformed span command). SEND IS TX-GATED: arbitrary
// bytes reach the radio's command decoder, including keying and tuning commands.
QJsonObject AutomationServer::doCiv(const QString& action, const QString& arg)
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));
    IRadioBackend* backend = m_radioModel->backend();
    if (!backend)
        return err(QStringLiteral("no backend available"));

    const QString a = action.trimmed().toLower();
    if (a == QLatin1String("wake")) {
        if (m_readOnly) { return err(QStringLiteral("Wake is unavailable in read-only mode")); }
        const QStringList fields = arg.simplified().split(QLatin1Char(' '));
        bool modelOk = false;
        bool addressOk = false;
        const int model = fields.value(0).toInt(&modelOk, 16);
        const int address = fields.value(1).toInt(&addressOk, 16);
        if (fields.size() != 2 || !modelOk || !addressOk) {
            return err(QStringLiteral("civ wake requires model ID and radio address in hex"));
        }
        QString error;
        if (!m_radioModel->wakeIcomRadio(model, address, &error)) { return err(error); }
        return QJsonObject{{QStringLiteral("ok"), true},
            {QStringLiteral("status"), QStringLiteral("wake requested; identity not yet verified")}};
    }
    if (a.isEmpty() || (a != QLatin1String("send") && a != QLatin1String("trace")
                        && a != QLatin1String("dualwatch")
                        && a != QLatin1String("scopesource")
                        && a != QLatin1String("scopepreset")
                        && a != QLatin1String("scopeslot")
                        && a != QLatin1String("session")
                        && a != QLatin1String("profile")
                        && a != QLatin1String("incident")
                        && a != QLatin1String("scheduler"))) {
        return err(QStringLiteral(
            "civ requires an action (send|trace|profile|dualwatch|scopesource|scopepreset|scopeslot|session|scheduler|incident)"));
    }
    if (a == QLatin1String("send") && !m_txAllowed) {
        return err(QStringLiteral(
            "civ send is TX-gated: raw CI-V can key the transmitter and retune the "
            "radio. Relaunch with AETHER_AUTOMATION_ALLOW_TX=1"));
    }

    // The Icom backend answers these diagnostic verbs synchronously inside
    // invokeExtension, so a direct connection lands before the call returns.
    // Anything that does not answer leaves `answered` false and is reported as
    // unsupported rather than as success — a fire-and-forget reply here would
    // make an unrecognised namespace look like a working inject.
    bool answered = false;
    bool failed = false;
    QVariant payload;
    QString failure;
    const quint64 rid = ++m_extensionRequestId;
    auto okConn = connect(backend, &IRadioBackend::extensionResult, this,
                          [&](quint64 id, const QVariant& v) {
        if (id != rid) return;
        answered = true;
        payload = v;
    }, Qt::DirectConnection);
    auto errConn = connect(backend, &IRadioBackend::extensionError, this,
                           [&](quint64 id, const QString& msg) {
        if (id != rid) return;
        answered = true;
        failed = true;
        failure = msg;
    }, Qt::DirectConnection);

    const QString verb = a == QLatin1String("send") ? QStringLiteral("civ.send")
                       : a == QLatin1String("dualwatch") ? QStringLiteral("receiver.dualwatch")
                       : a == QLatin1String("scopesource") ? QStringLiteral("scope.source")
                       : a == QLatin1String("scopepreset") ? QStringLiteral("scope.preset")
                       : a == QLatin1String("scopeslot") ? QStringLiteral("scope.slot")
                       : a == QLatin1String("profile") ? QStringLiteral("profile.show")
                       : a == QLatin1String("trace") ? QStringLiteral("civ.trace")
                       : a == QLatin1String("incident") ? QStringLiteral("civ.incident")
                       : a == QLatin1String("scheduler")
                           ? QStringLiteral("civ.scheduler.status")
                                                     : QStringLiteral("civ.session");
    backend->invokeExtension(QStringLiteral("icom"), verb, rid, arg.trimmed());
    disconnect(okConn);
    disconnect(errConn);

    if (!answered) {
        return err(QStringLiteral(
            "this backend does not implement CI-V diagnostics (it is an Icom-only verb)"));
    }
    if (failed) {
        return err(failure);
    }

    QJsonObject out{{QStringLiteral("ok"), true}, {QStringLiteral("civ"), a}};
    out.insert(QStringLiteral("result"),
               QJsonValue::fromVariant(payload));
    if (a == QLatin1String("send")) {
        out.insert(QStringLiteral("note"),
                   QStringLiteral("read the radio's answer with `civ trace` — FB is "
                                  "accepted, FA rejected, and NO reply at all means "
                                  "the radio ignored the frame"));
    }
    return out;
}

// Demo fault injection (RFC #4288): routes to the backend's
// invokeExtension("sim", ...); only SimBackend handles it, elsewhere a harmless
// error. Fire-and-forget (requestId 0): the effect is observed through the normal
// get/log surface, so tests assert the app's fail-closed behaviour.
QJsonObject AutomationServer::doSimFault(const QString& fault, const QString& arg)
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));
    IRadioBackend* backend = m_radioModel->backend();
    if (!backend)
        return err(QStringLiteral("no backend available"));
    const QString f = fault.trimmed().toLower();
    if (f.isEmpty())
        return err(QStringLiteral("sim requires a fault: "
                                  "swr|dropslice|stallscope|disconnect|malformed|clear"));
    // Validate against the known fault set HERE so a typo is a synchronous error,
    // not a silent fire-and-forget no-op (the dispatch below uses requestId 0).
    static const QStringList kFaults = {
        QStringLiteral("swr"), QStringLiteral("dropslice"),
        QStringLiteral("stallscope"), QStringLiteral("disconnect"),
        QStringLiteral("malformed"), QStringLiteral("clear")};
    if (!kFaults.contains(f))
        return err(QStringLiteral("sim: unknown fault '%1' — valid: %2")
                       .arg(f, kFaults.join(QLatin1Char('|'))));

    // The arg (if any) rides as a QVariant; swr uses it as the ratio, others ignore.
    QVariant value;
    if (!arg.trimmed().isEmpty()) {
        bool okD = false;
        const double d = arg.trimmed().toDouble(&okD);
        value = okD ? QVariant(d) : QVariant(arg.trimmed());
    }
    backend->invokeExtension(QStringLiteral("sim"), f, /*requestId=*/0, value);
    return QJsonObject{{QStringLiteral("ok"), true},
                       {QStringLiteral("sim"), f},
                       {QStringLiteral("note"),
                        QStringLiteral("dispatched to backend; only SimBackend acts on it")}};
}

QJsonObject AutomationServer::doTargetTune(const QString& value)
{
    // Validated BEFORE the handler dispatch, so the guard applies on the path
    // the shipping app takes: MainWindow_Session.cpp installs the targettune
    // handler unconditionally at session setup (right beside setTuneHandler),
    // so a guard below the dispatch would be dead code in the shipping app.
    double mhz = 0.0;
    if (const auto refusal = refuseUntunableMhz(QStringLiteral("targettune"), value, mhz))
        return *refusal;
    if (!m_targetTuneHandler) {
        return err(QStringLiteral("target tune handler is unavailable"));
    }
    return m_targetTuneHandler(mhz);
}

QJsonObject AutomationServer::doMemory(const QString& action, const QString& arg)
{
    if (action.trimmed().compare(QStringLiteral("activate"), Qt::CaseInsensitive) != 0) {
        return err(QStringLiteral("unknown memory action: ") + action
                   + QStringLiteral(" (activate)"));
    }
    if (!m_memoryActivateHandler) {
        return err(QStringLiteral("memory activation handler is unavailable"));
    }

    const QStringList fields = arg.split(QRegularExpression(QStringLiteral("\\s+")),
                                         Qt::SkipEmptyParts);
    if (fields.isEmpty() || fields.size() > 2) {
        return err(QStringLiteral("memory activate requires <index> [panId]"));
    }
    bool okIndex = false;
    const int memoryIndex = fields.first().toInt(&okIndex);
    if (!okIndex || memoryIndex < 0) {
        return err(QStringLiteral("memory index must be a non-negative integer"));
    }
    const QString preferredPanId = fields.size() == 2 ? fields.at(1) : QString();
    return m_memoryActivateHandler(memoryIndex, preferredPanId);
}

// ── Semantic transmitter keying (#3646 fidelity — item 3) ───────────────────
// `radiocert <tune|rx|tx|meters|all> [freqMhz]` — the radio bring-up diagnostic.
// Runs synchronously, spinning the event loop for tens of seconds (minutes for
// `all`), and the tx/meters phases key the transmitter repeatedly.
QJsonObject AutomationServer::doRadioCert(const QString& phaseArg, const QString& freqArg)
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));
    // A persistence run must outlive this process. Keep this entry point a
    // non-mutating, single-event-loop snapshot: never enter run() or its TX /
    // frequency restoration epilogue, and never force a settings save here.
    if (phaseArg.trimmed().compare(QLatin1String("persist"), Qt::CaseInsensitive) == 0) {
        if (!freqArg.trimmed().isEmpty()) {
            return err(QStringLiteral("radiocert persist takes no arguments; use tools/radiocert_persist.py"));
        }
        const RadioCapabilities caps = m_radioModel->backendCapabilities();
        // ASK THE BACKEND, DO NOT SNIFF THE FAMILY -- the same rule this change
        // applied to tools/tx_meter_test.py's unkey gate. doCiv() already
        // reports an unimplemented verb rather than answering, so a backend
        // with no CI-V diagnostics yields {} without a hardcoded family string,
        // and a future CI-V backend under another family name still gets its
        // diagnostics into the certification snapshot (#5516 review).
        const QJsonObject civDiagnostics = doCiv(QStringLiteral("scheduler"), {});
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("phase"), QStringLiteral("persist")},
            {QStringLiteral("schemaVersion"), 1},
            {QStringLiteral("timestampMs"), QDateTime::currentMSecsSinceEpoch()},
            {QStringLiteral("evidenceLevel"), QStringLiteral("client-model-and-presentation")},
            {QStringLiteral("limitation"), QStringLiteral(
                "Model values can be optimistic. This snapshot is not independent wire readback, "
                "a disk commit assertion, or proof of RF behavior.")},
            {QStringLiteral("identity"), doWhoami()},
            {QStringLiteral("settingsDirectory"), SettingsPaths::configDir()},
            {QStringLiteral("family"), m_radioModel->family()},
            {QStringLiteral("clientSettingsDomains"), static_cast<int>(caps.clientSettingsDomains)},
            {QStringLiteral("backendDiagnostics"),
             civDiagnostics.value(QStringLiteral("ok")).toBool() ? civDiagnostics
                                                                 : QJsonObject{}},
            {QStringLiteral("radio"), radioSnapshot(m_radioModel)},
            {QStringLiteral("slices"), doGet(QStringLiteral("slices"), {}, {}).value(QStringLiteral("slices"))},
            {QStringLiteral("pans"), doGet(QStringLiteral("pans"), {}, {}).value(QStringLiteral("pans"))},
            {QStringLiteral("display"), doGet(QStringLiteral("display"), {}, {})},
            {QStringLiteral("clients"), doGet(QStringLiteral("clients"), {}, {})},
            {QStringLiteral("flags"), doGet(QStringLiteral("flags"), {}, {})},
            {QStringLiteral("transmit"), transmitSnapshot(&m_radioModel->transmitModel(),
                caps.hasDownwardExpander, caps.hasTxFilterControls)},
            {QStringLiteral("equalizer"), equalizerSnapshot(&m_radioModel->equalizerModel())},
            {QStringLiteral("audio"), doGet(QStringLiteral("audio"), {}, {})},
            {QStringLiteral("dsp"), doGet(QStringLiteral("dsp"), {}, {})},
        };
    }
    // Input first: a malformed request is refused for what it says, before
    // any check of what this process has to run it with.
    RadioCertification::Options opts;
    const QString phase = phaseArg.trimmed().toLower();
    if (phase == QLatin1String("tune"))        opts.phase = RadioCertification::Phase::Tune;
    else if (phase == QLatin1String("rx"))     opts.phase = RadioCertification::Phase::Rx;
    else if (phase == QLatin1String("tx"))     opts.phase = RadioCertification::Phase::Tx;
    else if (phase == QLatin1String("meters")) opts.phase = RadioCertification::Phase::Meters;
    else if (phase == QLatin1String("all"))    opts.phase = RadioCertification::Phase::All;
    else
        // FAIL CLOSED. An unrecognised phase used to leave opts.phase at its
        // default of All — the longest run, and the one that keys. So a bare
        // `radiocert`, or a typo like `radiocert reciever`, silently started a
        // multi-minute transmit sequence nobody asked for.
        return err(QStringLiteral(
            "radiocert: unknown phase '%1' — expected tune|rx|tx|meters|all|persist. "
            "Refusing to default to 'all', which keys the transmitter")
            .arg(phaseArg.trimmed()));

    // TX and all require authorization. Meters can still report its receive
    // checks and inventory when the runner skips the keyed stages.
    const bool keys = opts.phase == RadioCertification::Phase::Tx
                   || opts.phase == RadioCertification::Phase::All;
    if (keys && !m_txAllowed)
        return err(QStringLiteral(
            "blocked: this phase keys the transmitter — enable TX automation "
            "(or set AETHER_AUTOMATION_ALLOW_TX=1), or run 'radiocert tune' / 'radiocert rx'"));

    // [freqMhz] [sql=<MHz>] [tone=<dBFS>]: the keyed stages' dial, the steady
    // carrier stage-squelch-scale measures the radio's gate on, and the level
    // of the tone the rf and meter-scale stages key with. The two dial targets
    // take tune's validation: QString::toDouble() accepts nan and inf.
    static const QRegularExpression certArgSep(QStringLiteral("\\s+"));
    for (const QString& token : freqArg.trimmed().split(certArgSep, Qt::SkipEmptyParts)) {
        double mhz = 0.0;
        if (token.startsWith(QLatin1String("tone="), Qt::CaseInsensitive)) {
            // A level, not a power: the RF ceiling below still clamps drive, and
            // the default stays -20 dBFS. Refused outside the range rather than
            // clamped, so a typo cannot key a louder tone than was asked for.
            bool ok = false;
            const double dbfs = token.mid(5).toDouble(&ok);
            if (!ok || !std::isfinite(dbfs)
                || dbfs < RadioCertification::kMinRfStimulusDbfs
                || dbfs > RadioCertification::kMaxRfStimulusDbfs)
                return err(QStringLiteral(
                    "radiocert tone=: '%1' is not a level in dBFS between %2 and %3")
                    .arg(token.mid(5))
                    .arg(RadioCertification::kMinRfStimulusDbfs)
                    .arg(RadioCertification::kMaxRfStimulusDbfs));
            opts.rfStimulusDbfs = dbfs;
            continue;
        }
        if (token.startsWith(QLatin1String("sql="), Qt::CaseInsensitive)) {
            if (auto refusal = refuseUntunableMhz(QStringLiteral("radiocert sql="),
                                                  token.mid(4), mhz))
                return *refusal;
            opts.squelchCarrierMhz = mhz;
            continue;
        }
        if (auto refusal = refuseUntunableMhz(QStringLiteral("radiocert [freqMhz]"),
                                              token, mhz))
            return *refusal;
        opts.frequencyMhz = mhz;
    }

    // Auto SQL is RX-applet intent, held in no model. Read the operator's own
    // SQL button — it says AUTO (an untranslated literal) while Auto runs. The
    // applet follows the active slice; the stages use slice 0, which is the
    // same receiver on every single-slice radio. Unknown when there is no button.
    opts.autoSquelchEngaged = []() -> std::optional<bool> {
        auto* button = qobject_cast<QAbstractButton*>(
            resolveWidget(QStringLiteral("RxApplet/Squelch mode")));
        if (!button)
            return std::nullopt;
        return button->text() == QLatin1String("AUTO");
    };

    if (!m_audioEngine)
        return err(QStringLiteral("no audio engine available"));

    // ONE AT A TIME. run() spins nested event loops for the whole diagnostic, so
    // any bridge command arriving meanwhile — including a second radiocert — is
    // dispatched INSIDE the run and mutates the same models mid-measurement.
    if (m_certRunning)
        return err(QStringLiteral("radiocert is already running"));

    // Hand the bridge's power ceiling to the run. The widget-setpoint clamp does
    // not cover this verb — radiocert keys through its own path — so without this
    // every keyed stage transmitted at the operator's full RF power, which is
    // exactly what AETHER_AUTOMATION_TX_MAX_POWER exists to prevent.
    opts.maxRfPowerPercent = m_txMaxPower;

    m_certRunning = true;
    const auto clearRunning = qScopeGuard([this] {
        m_certRunning = false;
        releaseEdgeHandsBackPolicing();
    });

    // Each diagnostic key gets its own original operation and monotonic
    // interval, not a deadline measured from the beginning of the whole run.
    // Sampled pre-key identity prevents an already keyed operator being claimed
    // if they start transmitting between this run's nested event-loop waits.
    RadioCertification cert(m_radioModel, m_audioEngine, txController());
    cert.setKeyObserver([this](bool on, const TxCoordinator::Operation&, bool) {
        if (!on) {
            releaseEdgeHandsBackPolicing();
        }
    });
    return cert.run(opts);
}

// `key ptt on|off` and `key mox` drive RadioModel::setTransmit — the exact
// calls the space-bar PTT event filter (MainWindow_Shortcuts.cpp) and the
// mox_toggle QShortcut make, which `invoke` cannot reach (one is an app-level
// QKeyEvent filter, the other a global QShortcut — neither is a named widget).
// We route to the model rather than synthesizing a QKeyEvent so it is
// deterministic and focus-independent. KEYING is gated by the same
// AETHER_AUTOMATION_ALLOW_TX rail as txtest/atu and arms the force-unkey
// watchdog; UNKEY is always allowed (it only reduces TX risk).

QJsonObject AutomationServer::doTransmit(const QString& action, const QString& arg)
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));
    auto& tx = m_radioModel->transmitModel();
    const QString a = action.trimmed().toLower();

    if (a == QLatin1String("rfpower") || a == QLatin1String("tunepower")) {
        // Drive, not keying: TX permission gates keying only, and the power
        // ceiling (AETHER_AUTOMATION_TX_MAX_POWER) bounds drive (#5851).
        const QString v = arg.trimmed();
        if (v.isEmpty())
            return err(QStringLiteral("transmit ") + a
                       + QStringLiteral(" requires a percentage 0..100"));
        bool okP = false;
        const int pct = v.toInt(&okP);
        if (!okP || pct < 0 || pct > 100)
            return err(QStringLiteral("transmit ") + a
                       + QStringLiteral(" must be an integer 0..100"));

        // The power-ceiling rail is WIDGET-scoped: it lives in invoke()'s
        // setValue path and keys off the markTxSetpoint() marker, so a verb
        // that reaches the model directly does not inherit it. `radiocert`
        // already had to pass m_txMaxPower down its own path for the same
        // reason. Clamp explicitly — otherwise AETHER_AUTOMATION_TX_MAX_POWER
        // silently stops bounding the one surface most likely to be driving a
        // transverter or an amplifier.
        int applied = pct;
        if (m_txMaxPower >= 0 && applied > m_txMaxPower) {
            qCWarning(lcAutomation).noquote()
                << "power ceiling: clamped transmit" << a << pct << "->" << m_txMaxPower;
            applied = m_txMaxPower;
        }

        if (a == QLatin1String("rfpower"))
            tx.setRfPower(applied);
        else
            tx.setTunePower(applied);

        qCInfo(lcAutomation).noquote()
            << "transmit" << a << applied << "(drive; no TX permission needed)";
        QJsonObject reply{{QStringLiteral("ok"), true},
                          {QStringLiteral("transmit"), a},
                          {QStringLiteral("rfPower"), tx.rfPower()},
                          {QStringLiteral("tunePower"), tx.tunePower()}};
        if (applied != pct) {
            // Say so rather than silently honouring a different number than the
            // caller asked for.
            reply.insert(QStringLiteral("requested"), pct);
            reply.insert(QStringLiteral("clampedTo"), applied);
        }
        return reply;
    }

    return err(QStringLiteral("transmit requires an action (rfpower|tunepower)"));
}

QJsonObject AutomationServer::doKey(const QString& name, const QString& arg)
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));
    auto& tx = m_radioModel->transmitModel();
    const QString n = name.trimmed().toLower();
    const QString a = arg.trimmed().toLower();

    auto keyOn = [&](const QString& what) -> QJsonObject {
        if (!m_txAllowed)
            return err(QStringLiteral("blocked: key '") + what
                       + QStringLiteral("' keys the transmitter — set AETHER_AUTOMATION_ALLOW_TX=1 to allow"));
        const std::shared_ptr<TxController> controller = txController();
        if (!controller || !controller->capture(TxController::Activity::Mox).start()) {
            return err(QStringLiteral("PTT request was refused"));
        }
        qCInfo(lcAutomation).noquote() << "key" << what << "ON (ALLOW_TX)";
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("key"), what},
                           {QStringLiteral("state"), QStringLiteral("on")}};
    };
    auto keyOff = [&](const QString& what) -> QJsonObject {
        const bool stopped = stopCapturedInput(TxController::Activity::Mox);
        releaseEdgeHandsBackPolicing();
        qCInfo(lcAutomation).noquote() << "key" << what << "OFF"
                                       << (stopped ? "(released)" : "(no captured input)");
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("key"), what},
                           {QStringLiteral("state"), QStringLiteral("off")},
                           {QStringLiteral("stopped"), stopped}};
    };

    if (n == QLatin1String("ptt")) {
        if (a == QLatin1String("off") || a == QLatin1String("0")
            || a == QLatin1String("false") || a == QLatin1String("release"))
            return keyOff(QStringLiteral("ptt"));
        if (a.isEmpty() || a == QLatin1String("on") || a == QLatin1String("1")
            || a == QLatin1String("true") || a == QLatin1String("press"))
            return keyOn(QStringLiteral("ptt"));
        return err(QStringLiteral("key ptt requires on|off"));
    }
    if (n == QLatin1String("mox") || n == QLatin1String("mox_toggle")) {
        // mox_toggle is non-idempotent: toggling while keyed UNKEYS (ungated),
        // toggling while idle KEYS (gated). Mirrors the QShortcut handler.
        return tx.isTransmitting() ? keyOff(QStringLiteral("mox"))
                                   : keyOn(QStringLiteral("mox"));
    }
    return err(QStringLiteral("unknown key '") + name
               + QStringLiteral("' (use: ptt on|off, mox)"));
}

// ── CWX keyer (#3646; repro vehicle for #3804) ──────────────────────────────
// `cwx send <text>` keys CW for the string (gated, arms the watchdog), `cwx
// speed <wpm>` sets keyer speed, `cwx stop` aborts the buffer. Routes through
// the same CwxModel chokepoint the CWX panel uses (which emits `cwx send "..."`).
// The slice should be in a CW mode for the radio to emit; we don't enforce it
// here so a caller can stage mode first.
QJsonObject AutomationServer::doCwx(const QString& action, const QString& arg)
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));
    // All three actions below emit a `cwx` verb at the radio — `cwx send`,
    // `cwx wpm`, `cwx clear` — so a backend with no radio-side text buffer
    // swallows every one of them. An honest error beats an ok:true for work
    // that never happened: a caller polling `get_state cwx` would otherwise
    // watch a keyer that never starts with nothing to blame.
    if (!m_radioModel->hasRadioSideCwKeyer())
        return err(QStringLiteral("cwx unavailable: this radio has no radio-side "
                                  "CW keyer (no `cwx` command plane)"));
    CwxModel& cwx = m_radioModel->cwxModel();
    const QString a = action.trimmed().toLower();

    if (a == QLatin1String("speed") || a == QLatin1String("wpm")) {
        bool ok = false; const int wpm = arg.trimmed().toInt(&ok);
        if (!ok || wpm < m_radioModel->cwTextMinWpm()
            || wpm > m_radioModel->cwTextMaxWpm()) {
            return err(QStringLiteral("cwx speed requires wpm in %1..%2")
                           .arg(m_radioModel->cwTextMinWpm())
                           .arg(m_radioModel->cwTextMaxWpm()));
        }
        cwx.setSpeed(wpm);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("cwx"), QStringLiteral("speed")},
                           {QStringLiteral("wpm"), wpm}};
    }
    if (a == QLatin1String("stop") || a == QLatin1String("abort") || a == QLatin1String("clear")) {
        const bool stopped = stopCapturedInput(TxController::Activity::Cwx);
        releaseEdgeHandsBackPolicing();
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("cwx"), QStringLiteral("stop")},
                           {QStringLiteral("stopped"), stopped}};
    }
    if (a == QLatin1String("send")) {
        const QString text = arg.trimmed();
        if (text.isEmpty()) {
            return err(QStringLiteral("cwx send requires text"));
        }
        const QString rejection = m_radioModel->cwTextValidationError(text);
        if (!rejection.isEmpty()) {
            return err(QStringLiteral("cwx send rejected: ") + rejection);
        }
        if (!m_txAllowed) {
            return err(QStringLiteral("blocked: cwx send keys the transmitter — "
                                      "set AETHER_AUTOMATION_ALLOW_TX=1 to allow"));
        }
        const std::shared_ptr<TxController> controller = txController();
        if (!controller || !controller->capture(TxController::Activity::Cwx).send(text)) {
            return err(QStringLiteral("CW text transmit request was refused"));
        }
        qCInfo(lcAutomation).noquote() << "cwx send" << text.length() << "chars (ALLOW_TX)";
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("cwx"), QStringLiteral("send")},
                           {QStringLiteral("chars"), text.length()}};
    }
    return err(QStringLiteral("unknown cwx action '") + action
               + QStringLiteral("' (use: send <text> | speed <wpm> | stop)"));
}

// ── Per-GUI-client station identity (#3646 fidelity — item 1) ───────────────
// Set `client station <name>` so other MultiFlex clients see the agent's name.
// This is the per-GUI-client station identity (FlexLib SetClientStationName),
// orthogonal to the radio-wide callsign — we NEVER write `radio callsign`,
// which is persisted on the radio's front panel. The station name is
// session-scoped and the radio drops it when this client disconnects, so it is
// inherently non-persistent; we additionally restore the user's real name on
// bridge stop so any live peer reverts immediately.
void AutomationServer::onStationConnectionState(bool connected)
{
    const quint64 schedule = ++m_stationScheduleRevision;
    if (!connected || !m_radioModel || m_agentStation.isEmpty()) { return; }
    const RadioControlSession session = m_radioModel->controlSession();
    const quint64 identityRevision = m_radioModel->stationIdentityRevision();
    const QPointer<AutomationServer> self(this);
    QTimer::singleShot(1000, this, [self, session, schedule, identityRevision] {
        if (self && self->m_server && self->m_radioModel
            && self->m_stationScheduleRevision == schedule
            && self->m_radioModel->controlSessionCurrent(session)
            && self->m_radioModel->stationIdentityRevision() == identityRevision) {
            self->applyAgentStation(self->m_agentStation);
        }
    });
}

bool AutomationServer::applyAgentStation(const QString& name)
{
    const quint64 revision = ++m_stationScheduleRevision;
    if (!m_radioModel || name.isEmpty()) { return false; }
    const QPointer<AutomationServer> alive(this);
    const QPointer<RadioModel> original(m_radioModel);
    const std::optional<RadioStationOverride> owner = original->requestTemporaryStation(name);
    if (!alive || m_stationScheduleRevision != revision || m_radioModel != original) {
        if (owner && original) { original->restoreTemporaryStation(*owner); }
        return false;
    }
    if (!owner) { return false; }
    m_stationOverride = owner;
    qCInfo(lcAutomation).noquote() << "station name set to" << name
                                   << "(other MultiFlex clients will see this)";
    return true;
}

void AutomationServer::restoreStation()
{
    const std::optional<RadioStationOverride> owner = std::exchange(m_stationOverride, {});
    RadioModel* original = owner ? qobject_cast<RadioModel*>(owner->model.data()) : nullptr;
    if (original) { original->restoreTemporaryStation(*owner); }
}

QJsonObject AutomationServer::doStation(const QString& name)
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));
    const QString n = name.trimmed();
    if (n.isEmpty())
        return err(QStringLiteral("station requires a name"));
    if (n.contains(QLatin1Char(' ')))
        return err(QStringLiteral("station name must be a single token (no spaces)"));
    if (!m_radioModel->isConnected())
        return err(QStringLiteral("not connected — connect to a radio before setting the station name"));
    if (!applyAgentStation(n)) { return err(QStringLiteral("station name not dispatched on this radio")); }
    m_agentStation = n;
    if (!m_activityText.isEmpty())
        emit agentActivityChanged(m_activityText, m_agentStation);
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("station"), n}};
}

// ── QRZ callsign lookup (#3646) ─────────────────────────────────────────────
QJsonObject AutomationServer::doQrz(const QString& action, const QString& value)
{
    auto& svc = CallsignLookupService::instance();

    if (action == QLatin1String("status")) {
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("enabled"), svc.enabled()},
            {QStringLiteral("hasCredentials"), svc.hasCredentials()},
            {QStringLiteral("cacheEntries"), svc.cacheEntryCount()},
            {QStringLiteral("hasOwnLocation"), svc.hasOwnLocation()},
        };
    }
    if (action == QLatin1String("cached")) {
        const QString call = Callsigns::normalized(value);
        if (call.isEmpty())
            return err(QStringLiteral("qrz cached requires a callsign"));
        const CallsignInfo info = svc.cachedEntry(call);
        if (!info.isValid())
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("found"), false},
                               {QStringLiteral("call"), call}};
        QJsonObject o = info.toJson();
        o.insert(QStringLiteral("stale"),
                 info.isOlderThan(CallsignLookupService::kCacheTtlSec));
        o.insert(QStringLiteral("photoPath"), svc.photoPathFor(call));
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("found"), true},
                           {QStringLiteral("entry"), o}};
    }
    if (action == QLatin1String("lookup")) {
        const QString call = Callsigns::normalized(value);
        if (call.isEmpty())
            return err(QStringLiteral("qrz lookup requires a callsign"));
        // Shape-gate like the GUI dialog does: the bridge must not let an agent
        // drive unbounded authenticated QRZ queries over arbitrary tokens (#3990).
        if (!Callsigns::isLikelyCallsign(call))
            return err(QStringLiteral("qrz lookup: '") + call
                       + QStringLiteral("' is not a plausible callsign"));
        svc.lookup(call);
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("queued"), true},
                           {QStringLiteral("call"), call},
                           {QStringLiteral("note"),
                            QStringLiteral("async — poll `qrz cached %1` for the result").arg(call)}};
    }
    if (action == QLatin1String("spottext")) {
        if (value.trimmed().isEmpty())
            return err(QStringLiteral("qrz spottext requires CW text, e.g. \"CQ CQ DE KI6BCJ KI6BCJ K\""));
        QWidget* mw = topLevelWindowForTarget({});
        QObject* spotter = mw ? mw->findChild<QObject*>(QStringLiteral("cwCallsignSpotter"))
                              : nullptr;
        if (!spotter)
            return err(QStringLiteral("CW callsign spotter not found (main window not up yet?)"));
        const bool ok = QMetaObject::invokeMethod(spotter, "feedText",
                                                  Qt::DirectConnection,
                                                  Q_ARG(QString, value));
        return QJsonObject{{QStringLiteral("ok"), ok},
                           {QStringLiteral("fed"), value}};
    }
    return err(QStringLiteral("qrz requires status|cached|lookup|spottext"));
}

// Resolve the top-level window a window-scoped verb acts on: the target's
// window() when given, else the QMainWindow (or first visible real top-level).
// Skips scroll-area viewports and popup QMenus so the main window wins. Shared by
// doResize and doWindow.
QWidget* AutomationServer::topLevelWindowForTarget(const QString& target)
{
    if (!target.isEmpty()) {
        QWidget* t = resolveWidget(target);
        return t ? t->window() : nullptr;
    }
    const QWidgetList tops = QApplication::topLevelWidgets();
    for (QWidget* tlw : tops)                 // prefer the QMainWindow
        if (tlw->inherits("QMainWindow")) return tlw;
    for (QWidget* tlw : tops) {               // else first visible real window
        if (tlw->objectName() == QLatin1String("qt_scrollarea_viewport")) continue;
        if (qobject_cast<QMenu*>(tlw)) continue;
        if (tlw->isWindow() && tlw->isVisible()) return tlw;
    }
    return nullptr;
}

// ── Unified title bar ────────────────────────────────────────────────────────
// Validate now, activate on the next main-loop turn.  selectRadio clicks a tab
// (which can raise the Connect window), showDiscovery builds a popup, and close
// runs MainWindow::closeEvent — none of which may run inside this QLocalSocket
// read callback (#3646; see invoke click and doClose).  The snapshot is taken
// BEFORE the action for the same reason close is deferred: afterwards it would
// read a window that has already torn down.  Re-read `get titlebar` to confirm.
QJsonObject AutomationServer::doTitleBar(const QString& action, const QString& target)
{
    if (action.trimmed().isEmpty()) {
        return err(QStringLiteral("titlebar needs an action "
                                  "(selectRadio|showRadioMenu|showDiscovery|minimize|maximize|close)"));
    }
    if (!m_titleBarActionHandler) {
        return err(QStringLiteral("title bar actions unavailable"));
    }
    QString why;
    DeferredUiAction activate;
    if (!m_titleBarActionHandler(action.trimmed(), target.trimmed(), &why, &activate)) {
        return err(why.isEmpty() ? QStringLiteral("titlebar action failed") : why);
    }
    QJsonObject reply{{QStringLiteral("ok"), true},
                      {QStringLiteral("action"), action.trimmed()},
                      {QStringLiteral("deferred"), true}};
    if (!target.trimmed().isEmpty()) {
        reply.insert(QStringLiteral("target"), target.trimmed());
    }
    if (m_titleBarSnapshotHandler) {
        reply.insert(QStringLiteral("titlebar"), m_titleBarSnapshotHandler());
    }
    if (activate) {
        deferInvokeAction(std::move(activate), /*transmitAction=*/false);
    }
    return reply;
}

QJsonObject AutomationServer::doAppletPanel(const QString& action,
                                            const QString& value)
{
    const QString a = action.trimmed().toLower();
    if (a.isEmpty()) {
        return err(QStringLiteral("applet needs an action "
                                  "(dock <left|right>|float <on|off>|show|hide|state)"));
    }
    if (!m_appletPanelSnapshotHandler) {
        return err(QStringLiteral("applet panel unavailable"));
    }

    // `state` is read-only — no action handler needed, and it must stay
    // side-effect free so a test can poll it between transitions.
    DeferredUiAction activate;
    if (a != QLatin1String("state")) {
        if (!m_appletPanelActionHandler) {
            return err(QStringLiteral("applet panel actions unavailable"));
        }
        QString why;
        if (!m_appletPanelActionHandler(a, value.trimmed().toLower(), &why, &activate)) {
            return err(why.isEmpty() ? QStringLiteral("applet action failed") : why);
        }
    }

    QJsonObject reply{{QStringLiteral("ok"), true},
                      {QStringLiteral("action"), a}};
    if (!value.trimmed().isEmpty()) {
        reply.insert(QStringLiteral("value"), value.trimmed().toLower());
    }
    // The state as of this reply.  For an action it is the state BEFORE the
    // change: floating creates/destroys a top-level window, so the change runs
    // on the next main-loop turn, never in this socket callback (#3646).
    // Follow with `applet state` to confirm.
    reply.insert(QStringLiteral("applet"), m_appletPanelSnapshotHandler());
    if (activate) {
        reply.insert(QStringLiteral("deferred"), true);
        deferInvokeAction(std::move(activate), /*transmitAction=*/false);
    }
    return reply;
}

// ── Window state (#3918) ─────────────────────────────────────────────────────
// Drive a top-level window's state so an agent can maximize / restore / minimize
// / fullscreen and prove it via dumpTree's `windowState`. resize only set
// explicit geometry, so an un-maximize (restore) was previously unverifiable.
// State changes don't spin a nested event loop, so they're safe to run
// synchronously here (unlike click/menu, which defer).
QJsonObject AutomationServer::doWindow(const QString& action, const QString& target) const
{
    const QString a = action.trimmed().toLower();
    if (a.isEmpty())
        return err(QStringLiteral("window needs an action "
                                  "(maximize|restore|minimize|fullscreen)"));
    if (!target.isEmpty() && !resolveWidget(target))
        return err(QStringLiteral("window not found for target: ") + target);
    QWidget* win = topLevelWindowForTarget(target);
    if (!win)
        return err(QStringLiteral("no top-level window to drive"));

    if (a == QLatin1String("maximize") || a == QLatin1String("max")) {
        win->showMaximized();
    } else if (a == QLatin1String("restore") || a == QLatin1String("normal")
               || a == QLatin1String("unmaximize")) {
        win->showNormal();
    } else if (a == QLatin1String("minimize") || a == QLatin1String("min")) {
        win->showMinimized();
    } else if (a == QLatin1String("fullscreen") || a == QLatin1String("full")) {
        win->showFullScreen();
    } else {
        return err(QStringLiteral("unknown window action: ") + action
                   + QStringLiteral(" (maximize|restore|minimize|fullscreen)"));
    }

    const Qt::WindowStates st = win->windowState();
    const char* ws = "normal";
    if (st & Qt::WindowMinimized)       ws = "minimized";
    else if (st & Qt::WindowFullScreen) ws = "fullscreen";
    else if (st & Qt::WindowMaximized)  ws = "maximized";
    qCInfo(lcAutomation).noquote() << "window" << a << "->" << ws;
    const QScreen* screen = win->screen();
    const QRect available = screen ? screen->availableGeometry() : QRect{};
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("action"), a},
        {QStringLiteral("windowState"), QLatin1String(ws)},
        {QStringLiteral("screenName"), screen ? screen->name() : QString{}},
        {QStringLiteral("screenDpr"), screen ? screen->devicePixelRatio() : 1.0},
        {QStringLiteral("screenRefreshRate"), screen ? screen->refreshRate() : 0.0},
        {QStringLiteral("screenAvailableGeometry"), QJsonObject{
            {QStringLiteral("x"), available.x()}, {QStringLiteral("y"), available.y()},
            {QStringLiteral("w"), available.width()}, {QStringLiteral("h"), available.height()}}},
        {QStringLiteral("geometry"), QJsonObject{{QStringLiteral("w"), win->width()},
                                                 {QStringLiteral("h"), win->height()}}},
    };
}

// Fire a ShortcutManager action by id, the MIDI path (fireShortcut in
// MainWindow_Controllers.cpp); reaches MIDI-only actions with no key or menu.
// TX safety: actions registered keysTx are refused unless
// AETHER_AUTOMATION_ALLOW_TX is set; the gate reads the registration flag, not a
// bridge-side list. Runs synchronously in the socket callback (handlers spin no
// nested loop). fired:true means the handler ran; it may no-op, so verify effects.
QJsonObject AutomationServer::doShortcut(const QString& id)
{
    if (id.isEmpty()) {
        return err(QStringLiteral("shortcut requires an action id, e.g. 'band_zoom'"));
    }

    QWidget* mw = primaryTopLevelWindow();
    if (!mw) {
        return err(QStringLiteral("no main window to dispatch shortcut"));
    }

    const bool allowTx = m_txAllowed;
    const bool txCeilingArmed = m_txMaxPower >= 0;
    int result = -1;
    bool invoked = false;
    const bool viaHandler = static_cast<bool>(m_shortcutAutomationHandler);
    if (m_shortcutAutomationHandler) {
        const auto handler = m_shortcutAutomationHandler;
        result = handler(id, allowTx, txCeilingArmed, txController());
        invoked = true;
    } else {
        // An unconfigured host can still expose non-TX diagnostic shortcuts,
        // but cannot fall back to borrowing the native operator's authority.
        invoked = QMetaObject::invokeMethod(
            mw, "fireShortcutAction", Qt::DirectConnection,
            Q_RETURN_ARG(int, result), Q_ARG(QString, id), Q_ARG(bool, false));
    }
    if (!invoked) {
        return err(QStringLiteral("fireShortcutAction not invokable on main window"));
    }

    switch (result) {
    case 0:  // MainWindow::ShortcutFireOk
        break;
    case 4:  // MainWindow::ShortcutFireTxOk
        markTxBridgeInitiated();
        break;
    case 1:  // ShortcutFireUnknownId
        return err(QStringLiteral("unknown shortcut action id: ") + id);
    case 2:  // ShortcutFireNoDirectHandler
        return err(QStringLiteral("'") + id
                   + QStringLiteral("' exists but is event-filter-driven (momentary "
                                    "key action) — it has no direct handler the "
                                    "bridge can fire"));
    case 3:  // ShortcutFireTxBlocked
        qCWarning(lcAutomation).noquote()
            << "BLOCKED transmit-keying shortcut" << id;
        return err(QStringLiteral("blocked: '") + id
                   + QStringLiteral("' keys the transmitter (TX-safety guard). "
                                    "Set AETHER_AUTOMATION_ALLOW_TX=1 to override."));
    case 5:  // ShortcutFireTxDriveBlocked
        qCWarning(lcAutomation).noquote() << "BLOCKED transmit-setpoint shortcut" << id;
        if (!viaHandler) {
            return err(txDriveNoHandlerError(id));
        }
        return err(txCeilingBlockedError(id, m_txMaxPower,
                                         QStringLiteral("`invoke 'RF power' setValue <n>` "
                                                        "or `transmit rfpower <n>`, which clamp")));
    default:
        return err(QStringLiteral("unexpected fireShortcutAction result for '")
                   + id + QStringLiteral("'"));
    }

    qCInfo(lcAutomation).noquote() << "shortcut fired:" << id;
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("shortcut"), id},
        {QStringLiteral("fired"), true},
    };
}

// A refused release or a normal tail retains policing of its original
// operation. A later operation is never policed by the earlier claim.
bool AutomationServer::stopCapturedInput(TxController::Activity activity)
{
    if (!m_txController) {
        return false;
    }
    const TxController::Input input = m_txController->current(activity);
    // active() distinguishes a live contribution from a handle whose intent
    // has already been retired; stop() is void and cannot report the
    // difference. Call it either way — a captured-but-inactive input still
    // needs its request closed.
    const bool wasActive = input.valid() && input.active();
    input.stop();
    return wasActive;
}

void AutomationServer::releaseEdgeHandsBackPolicing()
{
    if (txBridgeOwnsCurrentTransmit())
        return;
    clearTxBridgeInitiated();
}

QJsonObject AutomationServer::doKeyEvent(const QString& action, const QString& spec)
{
    const QString act = action.trimmed().toLower();
    const bool press = act == QLatin1String("press") || act == QLatin1String("down");
    if (!press && act != QLatin1String("release") && act != QLatin1String("up"))
        return err(QStringLiteral("keyevent needs press|release"));
    if (spec.isEmpty())
        return err(QStringLiteral("keyevent requires an action id or key sequence, "
                                  "e.g. 'ptt_hold' or 'Ctrl+T'"));

    QWidget* mw = primaryTopLevelWindow();
    if (!mw)
        return err(QStringLiteral("no main window to deliver key event"));

    int result = -1;
    bool invoked = false;
    const bool viaHandler = static_cast<bool>(m_keyEventAutomationHandler);
    if (m_keyEventAutomationHandler) {
        const auto handler = m_keyEventAutomationHandler;
        result = handler(spec, press, m_txAllowed, m_txMaxPower >= 0, txController());
        invoked = true;
    } else {
        invoked = QMetaObject::invokeMethod(
            mw, "injectKeyEventForAutomation", Qt::DirectConnection,
            Q_RETURN_ARG(int, result), Q_ARG(QString, spec), Q_ARG(bool, press),
            Q_ARG(bool, false));
    }
    if (!invoked)
        return err(QStringLiteral("injectKeyEventForAutomation not invokable on main window"));

    bool consumed = false;
    switch (result) {
    case 0:  // MainWindow::KeyInjectOk
        consumed = true;
        break;
    case 4:  // MainWindow::KeyInjectTxOk — a keysTx press the filter claimed
        consumed = true;
        // Arm the watchdog (m_txMaxKeyMs / forceUnkey()): failSafeMomentaryKeyingToRx()
        // fires only on deactivation, which a headless session may never trigger. May
        // over-arm (the filter can consume without keying); onTxWatchdog() clears it on
        // the next poll, and m_txKeyedAtRequestStart stops it claiming a prior TX.
        markTxBridgeInitiated();
        break;
    case 1:  // KeyInjectUnknownKey
        return err(QStringLiteral("not a known action id or key sequence: ") + spec);
    case 5:  // KeyInjectUnbound
        return err(QStringLiteral("action '") + spec
                   + QStringLiteral("' exists but has no key binding; bind it in "
                                    "Settings or pass a literal key sequence"));
    case 2:  // KeyInjectTxBlocked
        qCWarning(lcAutomation).noquote() << "BLOCKED transmit-keying key press" << spec;
        return err(QStringLiteral("blocked: '") + spec
                   + QStringLiteral("' keys the transmitter (TX-safety guard). "
                                    "Set AETHER_AUTOMATION_ALLOW_TX=1 to override."));
    case 6:  // KeyInjectTxDriveBlocked
        qCWarning(lcAutomation).noquote() << "BLOCKED transmit-setpoint key press" << spec;
        if (!viaHandler) {
            return err(txDriveNoHandlerError(spec));
        }
        return err(txCeilingBlockedError(spec, m_txMaxPower,
                                         QStringLiteral("`invoke '<slider>' setValue <n>`, "
                                                        "`transmit rfpower <n>` or "
                                                        "`transmit tunepower <n>`, which clamp")));
    case 3:  // KeyInjectNotConsumed — delivered, but the momentary handler's own
             // gates (shortcuts disabled, text entry focused, radio disconnected)
             // declined it. A real result, not an error: report it.
        break;
    default:
        return err(QStringLiteral("unexpected key injection result for '") + spec
                   + QLatin1Char('\''));
    }
    if (!press)
        releaseEdgeHandsBackPolicing();

    qCInfo(lcAutomation).noquote() << "keyevent" << (press ? "press" : "release")
                                   << spec << "consumed=" << consumed;
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("keyevent"), press ? QStringLiteral("press") : QStringLiteral("release")},
        {QStringLiteral("key"), spec},
        {QStringLiteral("consumed"), consumed},
    };
}

QJsonObject AutomationServer::doMidi(const QString& action, const QString& value) const
{
    if (action.compare(QStringLiteral("cc"), Qt::CaseInsensitive) != 0) {
        return err(QStringLiteral("midi requires 'cc <0-127>'"));
    }

    bool okValue = false;
    const int ccValue = value.toInt(&okValue);
    if (!okValue || ccValue < 0 || ccValue > 127) {
        return err(QStringLiteral("midi cc value must be an integer from 0 to 127"));
    }

    QWidget* mw = primaryTopLevelWindow();
    if (!mw) {
        return err(QStringLiteral("no main window to dispatch MIDI CC"));
    }

    int result = -1;
    const bool invoked = QMetaObject::invokeMethod(
        mw, "injectMidiVfoCcForAutomation", Qt::DirectConnection,
        Q_RETURN_ARG(int, result), Q_ARG(int, ccValue));
    if (!invoked) {
        return err(QStringLiteral("MIDI automation injection is unavailable"));
    }
    if (result == 1) {
        return err(QStringLiteral("MIDI support is unavailable in this build"));
    }
    if (result != 0) {
        return err(QStringLiteral("MIDI CC value was rejected"));
    }

    qCInfo(lcAutomation).noquote() << "MIDI VFO CC injected:" << ccValue;
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("midi"), QStringLiteral("cc")},
        {QStringLiteral("value"), ccValue},
        {QStringLiteral("paramId"), QStringLiteral("rx.tuneKnob")},
        {QStringLiteral("accepted"), true},
    };
}

// ── Headless render size (#3646 fidelity — item 8) ──────────────────────────
// Resize a top-level window so the panadapter x_pixels (== SpectrumWidget
// width) propagates to a realistic value — under QT_QPA_PLATFORM=offscreen the
// window collapses to the tiny virtual screen and x_pixels stalls near the
// floor, so render-size-dependent code (FFT/waterfall stream rate, rhiFlush
// composite cost, burst regressions) is never exercised. We resize the WINDOW
// (not force xpixels via the radio command) so the local FFT decoder, the
// dimensionsChanged debounce, and the radio stay in sync.
QJsonObject AutomationServer::doResize(const QString& value, const QString& target) const
{
    int w = 0, h = 0;
    const QString v = value.trimmed().toLower();
    if (v.isEmpty() || v == QLatin1String("default") || v == QLatin1String("full")) {
        w = 1920; h = 1080;   // realistic full size → SpectrumWidth ~1873
    } else {
        QString s = value;
        s.replace(QLatin1Char('x'), QLatin1Char(' '));
        s.replace(QLatin1Char('X'), QLatin1Char(' '));
        const QStringList parts = s.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (parts.size() >= 2) { w = parts.at(0).toInt(); h = parts.at(1).toInt(); }
        else if (parts.size() == 1) { w = parts.at(0).toInt(); h = w * 9 / 16; }
    }
    if (w <= 0 || h <= 0)
        return err(QStringLiteral("resize requires <width> <height> (e.g. 'resize 1920 1080', or 'full')"));

    if (!target.isEmpty() && !resolveWidget(target))
        return err(QStringLiteral("window not found for target: ") + target);
    QWidget* win = topLevelWindowForTarget(target);
    if (!win)
        return err(QStringLiteral("no top-level window to resize"));

    // The status-bar min-width recompute caps min width to the screen on a small
    // offscreen virtual screen; drop the floor so the resize isn't re-clamped.
    if (win->minimumWidth() > w)
        win->setMinimumWidth(0);
    win->resize(w, h);

    QJsonObject r{
        {QStringLiteral("ok"), true},
        {QStringLiteral("requested"), QJsonObject{{QStringLiteral("w"), w}, {QStringLiteral("h"), h}}},
        {QStringLiteral("actual"), QJsonObject{{QStringLiteral("w"), win->width()},
                                               {QStringLiteral("h"), win->height()}}},
    };
    // Surface the panadapter width — that IS x_pixels, the thing an agent asserts
    // on after the ~300ms dimensionsChanged debounce re-pushes it to the radio.
    if (QWidget* sw = resolveWidget(QStringLiteral("SpectrumWidget")))
        r[QStringLiteral("spectrumWidth")] = sw->width();
    return r;
}

// ── Menu-bar discovery / popup (#3646 fidelity — items 5 + 7) ────────────────
// `menu list` enumerates the menu-bar tree (so an agent can discover exact
// labels to invoke); `menu open <name>` pops a top-level menu non-blocking so a
// follow-up dumpTree/grab can snapshot it. Triggering a leaf is done via
// `invoke <label> trigger` (resolveMenuBarAction), not here.
namespace {
QJsonArray describeMenuActions(QMenu* menu)
{
    QJsonArray arr;
    for (QAction* a : menu->actions()) {
        if (a->isSeparator())
            continue;
        // Section headers (disabled QWidgetAction + QLabel) read their text from
        // the label, not the empty action text — same idiom doDumpTree handles
        // via describeAction (#3858).
        QString headerText;
        if (auto* wa = qobject_cast<const QWidgetAction*>(a)) {
            if (auto* lbl = qobject_cast<const QLabel*>(wa->defaultWidget()))
                headerText = lbl->text();
        }
        QJsonObject o{{QStringLiteral("text"),
                       headerText.isEmpty() ? actionDisplayText(a) : headerText},
                      {QStringLiteral("enabled"), a->isEnabled()}};
        if (!headerText.isEmpty())
            o[QStringLiteral("type")] = QStringLiteral("header");
        if (a->isCheckable()) {
            o[QStringLiteral("checkable")] = true;
            o[QStringLiteral("checked")] = a->isChecked();
        }
        if (QMenu* sub = a->menu())
            o[QStringLiteral("submenu")] = describeMenuActions(sub);
        arr.append(o);
    }
    return arr;
}

// The app's menus from existing bars (including TitleBar's nested bar), with a
// fallback for named top-level QMenu widgets. De-duplicated, in discovery order.
// The fallback can also surface submenus as their own entries.
QList<QPair<QString, QMenu*>> collectTopMenus()
{
    QList<QPair<QString, QMenu*>> out;
    QSet<QMenu*> seen;
    const QWidgetList tops = QApplication::topLevelWidgets();
    for (QWidget* tlw : tops) {
        auto* mw = qobject_cast<QMainWindow*>(tlw);
        for (QMenuBar* menuBar : existingMenuBars(mw)) {
            for (QAction* a : menuBar->actions()) {
                if (QMenu* sub = a->menu(); sub && !seen.contains(sub)) {
                    seen.insert(sub);
                    out.append({actionDisplayText(a), sub});
                }
            }
        }
    }
    for (QWidget* tlw : tops) {
        auto* menu = qobject_cast<QMenu*>(tlw);
        if (!menu || seen.contains(menu))
            continue;
        const QString title = actionDisplayText(menu->menuAction());
        if (title.isEmpty())
            continue;   // a context/combo popup, not a named menu-bar menu
        seen.insert(menu);
        out.append({title, menu});
    }
    return out;
}
} // namespace

QJsonObject AutomationServer::doMenu(const QString& action, const QString& arg) const
{
    const QList<QPair<QString, QMenu*>> menus = collectTopMenus();
    if (menus.isEmpty())
        return err(QStringLiteral("no menus found"));

    if (action == QLatin1String("list")) {
        QJsonArray arr;
        for (const auto& m : menus)
            arr.append(QJsonObject{{QStringLiteral("title"), m.first},
                                   {QStringLiteral("actions"), describeMenuActions(m.second)}});
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("menus"), arr}};
    }
    if (action == QLatin1String("open")) {
        if (arg.isEmpty())
            return err(QStringLiteral("menu open requires a menu name"));
        for (const auto& m : menus) {
            if (m.first.compare(arg, Qt::CaseInsensitive) != 0
                && !actionMatchesTarget(m.second->menuAction(), arg))
                continue;
            // popup() is non-blocking (unlike exec()), so it can't deadlock the
            // socket handler on the GUI thread.
            m.second->popup(QPoint(200, 200));
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("menu"), QStringLiteral("open")},
                               {QStringLiteral("title"), m.first}};
        }
        return err(QStringLiteral("menu not found: ") + arg);
    }
    return err(QStringLiteral("unknown menu action: ") + action + QStringLiteral(" (list|open)"));
}

// ── Window close (#3646 fidelity) ───────────────────────────────────────────
// Close the target's top-level window. We call window()->close() rather than
// synthesizing a click on the custom frameless title-bar close QLabel ("Close
// window") — close() is what that QLabel's handler invokes anyway, and it works
// for ANY window (native or frameless), so `invoke … click` is no longer the
// only path. Deferred to a clean main-loop turn because a closeEvent can pop a
// confirm dialog (a nested event loop) which must not re-enter the socket-read
// callback.
QJsonObject AutomationServer::doClose(const QString& target) const
{
    QWidget* w = resolveWidget(target);
    if (!w)
        return err(QStringLiteral("widget not found: ") + target);
    QWidget* win = w->window();
    if (!win)
        return err(QStringLiteral("no top-level window for target: ") + target);

    const QString title = win->windowTitle();
    const QString cls = shortClassName(win);
    QPointer<QWidget> wg = win;
    QTimer::singleShot(0, qApp, [wg]() {
        if (wg) wg->close();
    });
    qCInfo(lcAutomation).noquote() << "close window for" << target << "(" << cls << ")";

    QJsonObject r{
        {QStringLiteral("ok"), true},
        {QStringLiteral("target"), target},
        {QStringLiteral("class"), cls},
        {QStringLiteral("deferred"), true},   // re-read dumpTree to confirm it's gone
    };
    if (!title.isEmpty())
        r[QStringLiteral("title")] = title;
    return r;
}

QJsonObject AutomationServer::pointerSafetyError(const QWidget* widget,
                                                 const QString& target,
                                                 const QString& verb) const
{
    if (hasAnalyzerRfInChain(widget)) {
        return err(QStringLiteral("Use lab sweep for analyzer RF; pointer automation is unavailable on this control"));
    }
    if (!widget->isVisible()) {
        return err(QStringLiteral("refused: '") + target
                   + QStringLiteral("' is not visible"));
    }
    if (!widget->isEnabled()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("refused: '") + target
                 + QStringLiteral("' is disabled — pointer input would be dropped")},
            {QStringLiteral("disabled"), true},
            {QStringLiteral("class"), shortClassName(widget)},
        };
    }

    if (!m_txAllowed) {
        for (const QWidget* parent = widget; parent; parent = parent->parentWidget()) {
            if (!isTransmitControl(parent) || !txActionRequiresPermission(parent)) {
                continue;
            }
            qCWarning(lcAutomation).noquote()
                << "BLOCKED transmit-related" << verb << "on" << target
                << "(keying control in chain:" << shortClassName(parent) << ')';
            return err(QStringLiteral("blocked: '") + target
                       + QStringLiteral("' resolves into a transmit-keying control "
                                        "(TX-safety guard). Enable \"Allow TX via MCP\" "
                                        "in Radio Setup → Network (or set "
                                        "AETHER_AUTOMATION_ALLOW_TX=1) to override."));
        }
    }

    if (m_txMaxPower >= 0) {
        if (const QWidget* setpoint = txSetpointInChain(widget)) {
            const QString accessibleName = setpoint->accessibleName();
            qCWarning(lcAutomation).noquote()
                << "BLOCKED" << verb << "on power slider" << accessibleName
                << "— power ceiling" << m_txMaxPower << "is armed";
            return err(QStringLiteral("blocked: '") + accessibleName
                       + QStringLiteral("' pointer input would bypass the power "
                                        "ceiling (AETHER_AUTOMATION_TX_MAX_POWER). "
                                        "Use `invoke setValue`, which clamps."));
        }
    }

    return {};
}

// ── Mouse-drag gesture synthesis (#3646 fidelity) ───────────────────────────
// `drag <target> <dx> <dy>` synthesizes a press → moves → release so a resize
// grip or slider handle is provable end-to-end, not just via seed + read-back.
// All global coordinates are computed ONCE from the press position; we never
// re-map after a move. That matters for a QSizeGrip, whose parent (and therefore
// the grip itself) shifts as the window resizes — re-mapping mid-drag would feed
// the grip a compounding delta and overshoot the requested size.
QJsonObject AutomationServer::doDrag(const QString& target, const QString& value)
{
    QWidget* w = resolveWidget(target);
    if (!w) {
        return err(QStringLiteral("widget or window not found: ") + target);
    }
    const QJsonObject safetyError = pointerSafetyError(
        w, target, QStringLiteral("drag"));
    if (!safetyError.isEmpty()) {
        return safetyError;
    }
    const bool transmitControl = hasTransmitControlInChain(w);

    const QStringList parts = value.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (parts.size() < 2) {
        return err(QStringLiteral("drag requires '<dx> <dy>' in pixels (e.g. 'drag sizeGrip 80 60')"));
    }
    bool okx = false, oky = false;
    const int dx = parts.at(0).toInt(&okx);
    const int dy = parts.at(1).toInt(&oky);
    if (!okx || !oky) {
        return err(QStringLiteral("drag dx/dy must be integers"));
    }

    const QPoint start(w->width() / 2, w->height() / 2);
    const QPoint globalStart = w->mapToGlobal(start);
    const std::shared_ptr<TxPointerAction> txPointer = transmitControl
        ? TxPointerAction::prepare(w, txController()) : nullptr;
    if (transmitControl && !txPointer) {
        return err(QStringLiteral("transmit control has no available scoped pointer action"));
    }

    QPointer<QWidget> wp = w;
    auto send = [&](QEvent::Type type, const QPoint& off,
                    Qt::MouseButton button, Qt::MouseButtons buttons) -> bool {
        if (!wp)
            return false;
        const QPoint local = start + off;
        const QPoint global = globalStart + off;
        if (txPointer) {
            if (type == QEvent::MouseButtonPress) { txPointer->press(global); }
            else if (type == QEvent::MouseMove) { txPointer->move(global); }
            else if (type == QEvent::MouseButtonRelease) { txPointer->release(global); }
            return wp != nullptr;
        }
        QMouseEvent ev(type, QPointF(local), QPointF(local), QPointF(global),
                       button, buttons, Qt::NoModifier);
        QCoreApplication::sendEvent(wp, &ev);
        return wp != nullptr;
    };

    // press, then thirds of the travel, then release — fixed-base offsets.
    send(QEvent::MouseButtonPress, QPoint(0, 0), Qt::LeftButton, Qt::LeftButton);
    send(QEvent::MouseMove, QPoint(dx / 3, dy / 3), Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseMove, QPoint(dx * 2 / 3, dy * 2 / 3), Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseMove, QPoint(dx, dy), Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, QPoint(dx, dy), Qt::LeftButton, Qt::NoButton);
    qCInfo(lcAutomation).noquote()
        << "drag" << target << "by" << dx << dy;

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("target"), target},
        {QStringLiteral("class"), wp ? shortClassName(wp) : QStringLiteral("(deleted)")},
        {QStringLiteral("dx"), dx},
        {QStringLiteral("dy"), dy},
    };
}

QJsonObject AutomationServer::doWheel(const QString& target, const QString& value) const
{
    // Synthesize a real QWheelEvent. Wheel tuning is one of the four ways an
    // operator moves the VFO, and it was the only one with no bridge verb — so
    // it was the only one that could not be regression-tested. Steps are wheel
    // detents (positive = away from the user / scroll up), converted at Qt's
    // conventional 120 units per detent.
    QWidget* w = resolveWidget(target);
    if (!w)
        return err(QStringLiteral("widget or window not found: ") + target);
    const QJsonObject safetyError = pointerSafetyError(w, target, QStringLiteral("wheel"));
    if (!safetyError.isEmpty())
        return safetyError;

    const QStringList parts = value.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (parts.size() < 3)
        return err(QStringLiteral("wheel requires '<x> <y> <steps> [modifiers]'"));
    bool okx = false, oky = false, oks = false;
    const int x = parts.at(0).toInt(&okx);
    const int y = parts.at(1).toInt(&oky);
    const int steps = parts.at(2).toInt(&oks);
    if (!okx || !oky || !oks)
        return err(QStringLiteral("wheel x/y/steps must be integers"));
    if (steps == 0)
        return err(QStringLiteral("wheel steps must be non-zero"));

    const QPoint pos(x, y);
    if (!w->rect().contains(pos))
        return err(QStringLiteral("wheel point is outside the target widget"));

    Qt::KeyboardModifiers modifiers = Qt::NoModifier;
    for (int i = 3; i < parts.size(); ++i) {
        const QString m = parts.at(i).trimmed().toLower();
        if (m == QStringLiteral("control") || m == QStringLiteral("ctrl"))
            modifiers |= Qt::ControlModifier;
        else if (m == QStringLiteral("shift"))
            modifiers |= Qt::ShiftModifier;
        else if (m == QStringLiteral("alt") || m == QStringLiteral("option"))
            modifiers |= Qt::AltModifier;
        else if (m == QStringLiteral("meta") || m == QStringLiteral("cmd"))
            modifiers |= Qt::MetaModifier;
        else if (m != QStringLiteral("none"))
            return err(QStringLiteral("wheel unknown modifier: ") + parts.at(i));
    }

    const QPoint globalPos = w->mapToGlobal(pos);
    const QPoint angle(0, steps * 120);
    QWheelEvent ev(QPointF(pos), QPointF(globalPos), QPoint(0, 0), angle,
                   Qt::NoButton, modifiers, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(w, &ev);

    return QJsonObject{{QStringLiteral("ok"), true},
                       {QStringLiteral("wheel"), target},
                       {QStringLiteral("x"), x},
                       {QStringLiteral("y"), y},
                       {QStringLiteral("steps"), steps},
                       {QStringLiteral("angleDeltaY"), angle.y()}};
}

QJsonObject AutomationServer::doDragAt(const QString& target, const QString& value)
{
    QWidget* w = resolveWidget(target);
    if (!w) {
        return err(QStringLiteral("widget or window not found: ") + target);
    }
    const QJsonObject safetyError = pointerSafetyError(
        w, target, QStringLiteral("dragAt"));
    if (!safetyError.isEmpty()) {
        return safetyError;
    }
    const bool transmitControl = hasTransmitControlInChain(w);

    const QStringList parts = value.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (parts.size() < 4) {
        return err(QStringLiteral(
            "dragAt requires '<x> <y> <dx> <dy> [modifiers]' in pixels"));
    }

    bool okx = false, oky = false, okdx = false, okdy = false;
    const int x = parts.at(0).toInt(&okx);
    const int y = parts.at(1).toInt(&oky);
    const int dx = parts.at(2).toInt(&okdx);
    const int dy = parts.at(3).toInt(&okdy);
    if (!okx || !oky || !okdx || !okdy) {
        return err(QStringLiteral("dragAt x/y/dx/dy must be integers"));
    }

    const QPoint start(x, y);
    if (!w->rect().contains(start)) {
        return err(QStringLiteral("dragAt start point is outside the target widget"));
    }

    Qt::KeyboardModifiers modifiers = Qt::NoModifier;
    if (parts.size() > 4) {
        QString modifierText = parts.mid(4).join(QLatin1Char(','));
        modifierText.replace(QLatin1Char('+'), QLatin1Char(','));
        const QStringList modifierParts =
            modifierText.split(QLatin1Char(','), Qt::SkipEmptyParts);
        for (const QString& raw : modifierParts) {
            const QString modifier = raw.trimmed().toLower();
            if (modifier == QStringLiteral("control") || modifier == QStringLiteral("ctrl")) {
                modifiers |= Qt::ControlModifier;
            } else if (modifier == QStringLiteral("meta")
                       || modifier == QStringLiteral("command")
                       || modifier == QStringLiteral("cmd")) {
                modifiers |= Qt::MetaModifier;
            } else if (modifier == QStringLiteral("shift")) {
                modifiers |= Qt::ShiftModifier;
            } else if (modifier == QStringLiteral("alt")
                       || modifier == QStringLiteral("option")) {
                modifiers |= Qt::AltModifier;
            } else if (modifier != QStringLiteral("none")) {
                return err(QStringLiteral("dragAt unknown modifier: ") + raw);
            }
        }
    }

    const QPoint globalStart = w->mapToGlobal(start);
    QPointer<QWidget> wp = w;
    const std::shared_ptr<TxPointerAction> txPointer = transmitControl
        ? TxPointerAction::prepare(w, txController()) : nullptr;
    if (transmitControl && !txPointer) {
        return err(QStringLiteral("transmit control has no available scoped pointer action"));
    }
    auto send = [&](QEvent::Type type, const QPoint& off,
                    Qt::MouseButton button, Qt::MouseButtons buttons) -> bool {
        if (!wp) {
            return false;
        }
        const QPoint local = start + off;
        const QPoint global = globalStart + off;
        if (txPointer) {
            if (type == QEvent::MouseButtonPress) { txPointer->press(global); }
            else if (type == QEvent::MouseMove) { txPointer->move(global); }
            else if (type == QEvent::MouseButtonRelease) { txPointer->release(global); }
            return wp != nullptr;
        }
        QMouseEvent ev(type, QPointF(local), QPointF(local), QPointF(global),
                       button, buttons, modifiers);
        QCoreApplication::sendEvent(wp, &ev);
        return wp != nullptr;
    };

    send(QEvent::MouseButtonPress, QPoint(0, 0), Qt::LeftButton, Qt::LeftButton);
    send(QEvent::MouseMove, QPoint(dx / 3, dy / 3), Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseMove, QPoint(dx * 2 / 3, dy * 2 / 3), Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseMove, QPoint(dx, dy), Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, QPoint(dx, dy), Qt::LeftButton, Qt::NoButton);
    qCInfo(lcAutomation).noquote()
        << "dragAt" << target << "from" << start << "by" << dx << dy
        << "modifiers" << static_cast<int>(modifiers);

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("target"), target},
        {QStringLiteral("class"), wp ? shortClassName(wp) : QStringLiteral("(deleted)")},
        {QStringLiteral("x"), x},
        {QStringLiteral("y"), y},
        {QStringLiteral("dx"), dx},
        {QStringLiteral("dy"), dy},
        {QStringLiteral("modifiers"), static_cast<int>(modifiers)},
    };
}

// `gesture` keeps the left button down across requests on one QLocalSocket.
// This is deliberately connection-owned: an MCP wrapper can hold that socket
// while ordinary tools use independent short-lived sockets, so queued model or
// radio updates and separate bridge requests get normal main-loop turns while
// QAbstractSlider::isSliderDown() remains true. Losing the owner is the cleanup
// signal; no caller-supplied session id can outlive its transport.
QJsonObject AutomationServer::doGesture(const QString& action,
                                        const QString& target,
                                        const QString& value,
                                        QLocalSocket* sock)
{
    const QPointer<AutomationServer> self(this);
    const QString normalizedAction = action.trimmed().toLower();

    auto active = [self]() {
        return self && self->m_pointerGesture.owner && self->m_pointerGesture.widget;
    };
    auto response = [this, sock, &active]() {
        QJsonObject result{
            {QStringLiteral("ok"), true},
            {QStringLiteral("active"), active()},
            {QStringLiteral("leaseMs"), kPointerGestureLeaseMs},
        };
        if (!active()) {
            return result;
        }
        result[QStringLiteral("target")] = m_pointerGesture.target;
        result[QStringLiteral("class")] = shortClassName(m_pointerGesture.widget);
        result[QStringLiteral("dx")] = m_pointerGesture.offset.x();
        result[QStringLiteral("dy")] = m_pointerGesture.offset.y();
        result[QStringLiteral("ownedByCaller")] = m_pointerGesture.owner == sock;
        if (const auto* slider =
                qobject_cast<const QAbstractSlider*>(m_pointerGesture.widget.data())) {
            result[QStringLiteral("sliderDown")] = slider->isSliderDown();
            result[QStringLiteral("value")] = slider->value();
        }
        return result;
    };
    auto parsePoint = [](const QString& text, bool optional, bool coordinates,
                         QPoint* point) -> QString {
        const QStringList parts = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (optional && parts.isEmpty()) {
            return {};
        }
        if (parts.size() != 2) {
            return coordinates
                ? QStringLiteral("requires exactly '<x> <y>' integer coordinates")
                : QStringLiteral("requires exactly '<dx> <dy>' integer offsets");
        }
        bool okX = false;
        bool okY = false;
        const int x = parts.at(0).toInt(&okX);
        const int y = parts.at(1).toInt(&okY);
        if (!okX || !okY) {
            return coordinates
                ? QStringLiteral("coordinates must be integers")
                : QStringLiteral("offsets must be integers");
        }
        *point = QPoint(x, y);
        return {};
    };
    auto send = [this, self](QEvent::Type type, Qt::MouseButton button,
                       Qt::MouseButtons buttons) -> bool {
        if (!self || !m_pointerGesture.widget) {
            return false;
        }
        const QPoint local = m_pointerGesture.startLocal + m_pointerGesture.offset;
        const QPoint global = m_pointerGesture.globalStart + m_pointerGesture.offset;
        if (const std::shared_ptr<TxPointerAction> txPointer = m_pointerGesture.txAction) {
            if (type == QEvent::MouseButtonPress) { txPointer->press(global); }
            else if (type == QEvent::MouseMove) { txPointer->move(global); }
            return self && m_pointerGesture.widget != nullptr;
        }
        QMouseEvent event(type, QPointF(local), QPointF(local), QPointF(global),
                          button, buttons, Qt::NoModifier);
        QCoreApplication::sendEvent(m_pointerGesture.widget, &event);
        return self && m_pointerGesture.widget != nullptr;
    };

    if (normalizedAction == QLatin1String("status")) {
        if (!m_pointerGesture.owner || !m_pointerGesture.widget) {
            cancelGesture(nullptr, QStringLiteral("gesture target or owner disappeared"));
        }
        return response();
    }

    if (!sock) {
        return err(QStringLiteral("gesture requires a live client connection"));
    }

    if (normalizedAction == QLatin1String("begin")) {
        if (active()) {
            return err(QStringLiteral("another phaseful gesture is already active"));
        }
        if (target.isEmpty()) {
            return err(QStringLiteral("gesture begin requires a target"));
        }
        QWidget* widget = resolveWidget(target);
        if (!widget) {
            return err(QStringLiteral("widget or window not found: ") + target);
        }
        const QJsonObject safetyError = pointerSafetyError(
            widget, target, QStringLiteral("gesture"));
        if (!safetyError.isEmpty()) {
            return safetyError;
        }

        QPoint start(widget->rect().center());
        if (!value.trimmed().isEmpty()) {
            const QString coordinateError = parsePoint(value, false, true, &start);
            if (!coordinateError.isEmpty()) {
                return err(QStringLiteral("gesture begin ") + coordinateError);
            }
            if (!widget->rect().contains(start)) {
                return err(QStringLiteral("gesture begin point is outside '")
                           + target + QStringLiteral("'"));
            }
        }

        const bool transmitControl = hasTransmitControlInChain(widget);
        const QPointer<QWidget> guardedWidget(widget);
        const std::shared_ptr<TxPointerAction> txPointer = transmitControl
            ? TxPointerAction::prepare(widget, txController()) : nullptr;
        if (!self || !guardedWidget) {
            return err(QStringLiteral("gesture target disappeared during preparation"));
        }
        if (transmitControl && !txPointer) {
            return err(QStringLiteral("transmit control has no available scoped pointer action"));
        }
        m_pointerGesture.txAction = txPointer;
        m_pointerGesture.owner = sock;
        m_pointerGesture.widget = widget;
        m_pointerGesture.target = target;
        m_pointerGesture.startLocal = start;
        m_pointerGesture.globalStart = widget->mapToGlobal(start);
        m_pointerGesture.offset = QPoint();

        if (!send(QEvent::MouseButtonPress, Qt::LeftButton, Qt::LeftButton)) {
            if (self) { cancelGesture(sock, QStringLiteral("gesture target disappeared during press")); }
            return err(QStringLiteral("gesture target disappeared during press"));
        }
        if (!m_pointerGestureTimer) {
            m_pointerGestureTimer = new QTimer(this);
            m_pointerGestureTimer->setSingleShot(true);
            connect(m_pointerGestureTimer, &QTimer::timeout, this, [this]() {
                cancelGesture(nullptr, QStringLiteral("gesture inactivity timeout"));
            });
        }
        m_pointerGestureTimer->start(kPointerGestureLeaseMs);
        qCInfo(lcAutomation).noquote() << "gesture begin" << target << "at" << start;
        return response();
    }

    if (!active() || m_pointerGesture.owner != sock) {
        return err(QStringLiteral("no phaseful gesture is owned by this client"));
    }

    if (normalizedAction == QLatin1String("cancel")) {
        cancelGesture(sock, QStringLiteral("gesture cancelled by client"));
        return response();
    }

    if (normalizedAction != QLatin1String("move")
        && normalizedAction != QLatin1String("end")) {
        cancelGesture(sock, QStringLiteral("invalid gesture continuation"));
        return err(QStringLiteral("gesture action must be begin, move, end, cancel, or status"));
    }

    QPoint offset = m_pointerGesture.offset;
    const bool hasFinalOffset = normalizedAction == QLatin1String("end")
        && !value.trimmed().isEmpty();
    const QString offsetError = parsePoint(
        value, normalizedAction == QLatin1String("end"), false, &offset);
    if (!offsetError.isEmpty()) {
        cancelGesture(sock, QStringLiteral("invalid gesture offset"));
        return err(QStringLiteral("gesture ") + normalizedAction + QLatin1Char(' ')
                   + offsetError + QStringLiteral("; gesture released"));
    }
    m_pointerGesture.offset = offset;

    if (normalizedAction == QLatin1String("move") || hasFinalOffset) {
        if (!send(QEvent::MouseMove, Qt::NoButton, Qt::LeftButton)) {
            if (self) { cancelGesture(sock, QStringLiteral("gesture target disappeared during move")); }
            return err(QStringLiteral("gesture target disappeared during move"));
        }
    }
    if (normalizedAction == QLatin1String("move")) {
        m_pointerGestureTimer->start(kPointerGestureLeaseMs);
        return response();
    }

    const QString endedTarget = m_pointerGesture.target;
    const QString endedClass = shortClassName(m_pointerGesture.widget);
    const QPoint endedOffset = m_pointerGesture.offset;
    cancelGesture(sock, QStringLiteral("gesture ended by client"), true);
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("active"), false},
        {QStringLiteral("target"), endedTarget},
        {QStringLiteral("class"), endedClass},
        {QStringLiteral("dx"), endedOffset.x()},
        {QStringLiteral("dy"), endedOffset.y()},
    };
}

void AutomationServer::cancelGesture(QLocalSocket* owner, const QString& reason, bool activate)
{
    if (owner && m_pointerGesture.owner != owner) {
        return;
    }
    if (!m_pointerGesture.owner && !m_pointerGesture.widget) {
        return;
    }

    if (m_pointerGestureTimer) {
        m_pointerGestureTimer->stop();
    }

    const PointerGesture gesture = std::exchange(m_pointerGesture, {});
    const QString target = gesture.target;
    if (gesture.widget) {
        const QPoint local = gesture.startLocal + gesture.offset;
        const QPoint global = gesture.globalStart + gesture.offset;
        if (gesture.txAction) {
            if (activate) { gesture.txAction->release(global); }
            else { gesture.txAction->cancel(); }
        } else {
        QMouseEvent release(QEvent::MouseButtonRelease,
                            QPointF(local), QPointF(local), QPointF(global),
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(gesture.widget, &release);
        }
    }

    qCInfo(lcAutomation).noquote()
        << "gesture release" << target << "—" << reason;
}

// hover <target> [leave]: synthesize pointer hover so hover-driven UI is
// provable. Bare form fires QEnterEvent + a no-button QMouseMove at the widget
// centre (mouse tracking is on for hover-aware widgets), which is what the
// HGauge meter readout listens for. The 'leave' form fires QEvent::Leave so a
// driver can watch the value badge fade one second after the pointer exits.
QJsonObject AutomationServer::doHover(const QString& target, const QString& action) const
{
    QWidget* w = resolveWidget(target);
    if (!w)
        return err(QStringLiteral("widget or window not found: ") + target);
    if (!w->isVisible())
        return err(QStringLiteral("refused: '") + target + QStringLiteral("' is not visible"));

    const QPoint center(w->width() / 2, w->height() / 2);
    const QPoint global = w->mapToGlobal(center);
    const bool leave = (action == QLatin1String("leave"));

    const QPointF localF = QPointF(center);
    const QPointF globalF = QPointF(global);
    if (leave) {
        QEvent ev(QEvent::Leave);
        QCoreApplication::sendEvent(w, &ev);
    } else {
        QEnterEvent enter(localF, localF, globalF);
        QCoreApplication::sendEvent(w, &enter);
        QMouseEvent move(QEvent::MouseMove, localF, localF, globalF,
                         Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(w, &move);
    }

    qCInfo(lcAutomation).noquote()
        << "hover" << target << (leave ? "leave" : "enter") << "at" << global;

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("target"), target},
        {QStringLiteral("class"), shortClassName(w)},
        {QStringLiteral("action"), leave ? QStringLiteral("leave")
                                         : QStringLiteral("enter")},
        {QStringLiteral("x"), global.x()},
        {QStringLiteral("y"), global.y()},
    };
}

// tooltip <target> [hide]: explicitly ask the target widget to show its native
// Qt tooltip. Synthetic hover is useful for hover-driven app UI, but platforms
// do not always run the built-in tooltip timer for injected events under
// offscreen automation. Sending QEvent::ToolTip uses the same widget event path
// as a real hover, so a driver can `grab QTipLabel` for PR evidence.
QJsonObject AutomationServer::doTooltip(const QString& target,
                                        const QString& action,
                                        const QString& value) const
{
    if (action == QLatin1String("hide")) {
        // Validate the target like the show path — a typo'd target must not
        // return ok:true (#4122 review). The tip itself is global, so the
        // target is only checked, not used.
        if (!resolveWidget(target)) {
            return err(QStringLiteral("widget or window not found: ") + target);
        }
        bool hidden = false;
        if (QWidget* tip = resolveWidget(QStringLiteral("QTipLabel"))) {
            tip->hide();
            hidden = true;
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("target"), target},
                           {QStringLiteral("action"), QStringLiteral("hide")},
                           {QStringLiteral("hidden"), hidden}};
    }

    if (action == QLatin1String("cell")) {
        // An item view's tips are per item (Qt::ToolTipRole), resolved by the
        // viewport's help-event handler from the event position — the widget
        // form below never reaches them (#5503). Send the same event a real
        // hover would, at the cell's rect, to the viewport.
        QAbstractItemView* view = nullptr;
        QModelIndex index;
        const QJsonObject failure = resolveCell(target, value, view, index);
        if (!failure.isEmpty()) {
            return failure;
        }
        if (!view->isVisible()) {
            return err(QStringLiteral("refused: '") + target + QStringLiteral("' is not visible"));
        }
        const QString text = view->model()->data(index, Qt::ToolTipRole).toString();
        if (text.isEmpty()) {
            return err(QStringLiteral("cell has no tooltip: %1 row %2 col %3")
                           .arg(target).arg(index.row()).arg(index.column()));
        }
        // Scrolling can synchronously reset the model or rebuild the view.
        // Hold both lifetimes before invoking it and reject a stale index.
        QPointer<QAbstractItemView> viewGuard = view;
        const QPersistentModelIndex persistentIndex(index);
        view->scrollTo(index);
        if (!viewGuard || !persistentIndex.isValid()
            || viewGuard->model() != persistentIndex.model()
            || viewGuard->rootIndex() != persistentIndex.parent()) {
            return err(QStringLiteral("cell changed while scrolling: ") + target);
        }
        index = persistentIndex;
        QPointer<QWidget> viewport = viewGuard->viewport();
        // visualRect describes the entire cell, even when it exceeds the
        // viewport. Aim inside its visible intersection, never outside the view
        // or on a different cell (for example, the anchor of a merged span).
        const QRect cellRect = viewGuard->visualRect(index).intersected(viewport->rect());
        if (cellRect.isEmpty() || viewGuard->indexAt(cellRect.center()) != index) {
            return err(QStringLiteral("cell is not visible (hidden or outside viewport): %1 row %2 col %3")
                           .arg(target).arg(index.row()).arg(index.column()));
        }
        const QString className = shortClassName(viewGuard);
        const int row = index.row();
        const int col = index.column();
        // The help-event handler may destroy the view too; nothing below the
        // event delivery touches either raw pointer.
        const QPoint local = cellRect.center();
        const QPoint global = viewport->mapToGlobal(local);
        QHelpEvent event(QEvent::ToolTip, local, global);
        QCoreApplication::sendEvent(viewport, &event);
        const bool accepted = event.isAccepted();
        if (viewGuard.isNull() || viewport.isNull()) {
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("target"), target},
                {QStringLiteral("row"), row},
                {QStringLiteral("col"), col},
                {QStringLiteral("text"), text},
                {QStringLiteral("accepted"), accepted},
                {QStringLiteral("targetDestroyed"), true},
                {QStringLiteral("grabHint"), QStringLiteral("QTipLabel")},
            };
        }
        qCInfo(lcAutomation).noquote()
            << "tooltip" << target << "cell" << row << col << "at" << global << text;
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("target"), target},
            {QStringLiteral("class"), className},
            {QStringLiteral("row"), row},
            {QStringLiteral("col"), col},
            {QStringLiteral("text"), text},
            {QStringLiteral("x"), global.x()},
            {QStringLiteral("y"), global.y()},
            {QStringLiteral("accepted"), accepted},
            {QStringLiteral("grabHint"), QStringLiteral("QTipLabel")},
        };
    }

    QPointer<QWidget> w = resolveWidget(target);
    if (!w) {
        return err(QStringLiteral("widget or window not found: ") + target);
    }
    if (!w->isVisible()) {
        return err(QStringLiteral("refused: '") + target + QStringLiteral("' is not visible"));
    }

    const QString text = value.isEmpty() ? w->toolTip() : value;
    if (text.isEmpty()) {
        return err(QStringLiteral("target has no tooltip: ") + target);
    }

    const QPoint center(w->width() / 2, w->height() / 2);
    const QPoint global = w->mapToGlobal(center);

    const QString originalToolTip = w->toolTip();
    const bool overrideToolTip = !value.isEmpty() && value != originalToolTip;
    if (overrideToolTip) {
        w->setToolTip(value);
    }

    QHelpEvent event(QEvent::ToolTip, center, global);
    QCoreApplication::sendEvent(w, &event);
    const bool accepted = event.isAccepted();

    // QPointer guard (#4122 review): a ToolTip handler that rebuilds UI can
    // destroy the target during sendEvent — restoring through a raw pointer
    // would be a use-after-free.
    if (!w) {
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("target"), target},
            {QStringLiteral("text"), text},
            {QStringLiteral("accepted"), accepted},
            {QStringLiteral("targetDestroyed"), true},
            {QStringLiteral("grabHint"), QStringLiteral("QTipLabel")},
        };
    }
    if (overrideToolTip) {
        w->setToolTip(originalToolTip);
    }

    qCInfo(lcAutomation).noquote()
        << "tooltip" << target << "at" << global << text;

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("target"), target},
        {QStringLiteral("class"), shortClassName(w)},
        {QStringLiteral("text"), text},
        {QStringLiteral("x"), global.x()},
        {QStringLiteral("y"), global.y()},
        {QStringLiteral("accepted"), accepted},
        {QStringLiteral("grabHint"), QStringLiteral("QTipLabel")},
    };
}

// Shared by `cell` and the cell form of `tooltip` (#5503): resolve the
// target to an item view with a model and "row col" to a bounds-checked
// index relative to the view's root. Descendants below that level are not
// addressable by a flat row number in this version.
QJsonObject AutomationServer::resolveCell(const QString& target, const QString& value,
                                         QAbstractItemView*& view, QModelIndex& index) const
{
    QWidget* w = resolveWidget(target);
    if (!w) {
        return err(QStringLiteral("widget or window not found: ") + target);
    }
    view = qobject_cast<QAbstractItemView*>(w);
    if (!view) {
        return err(QStringLiteral("target is not an item view: ") + target
                   + QStringLiteral(" (") + shortClassName(w) + QLatin1Char(')'));
    }
    QAbstractItemModel* m = view->model();
    if (!m) {
        return err(QStringLiteral("view has no model"));
    }
    const QStringList parts = value.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    bool okRow = false;
    bool okCol = false;
    const int row = parts.size() >= 1 ? parts.at(0).toInt(&okRow) : -1;
    const int col = parts.size() >= 2 ? parts.at(1).toInt(&okCol) : -1;
    if (parts.size() != 2 || !okRow || !okCol) {
        return err(QStringLiteral("cell needs integer row and column indices"));
    }
    const QModelIndex root = view->rootIndex();
    const int rows = m->rowCount(root);
    const int cols = m->columnCount(root);
    if (row < 0 || row >= rows) {
        return err(QStringLiteral("row %1 out of range [0,%2)").arg(row).arg(rows));
    }
    if (col < 0 || col >= cols) {
        return err(QStringLiteral("column %1 out of range [0,%2)").arg(col).arg(cols));
    }
    index = m->index(row, col, root);
    if (!index.isValid()) {
        return err(QStringLiteral("cell has no valid model index"));
    }
    return {};
}

// cell <target> <row> <col>: the cell as data. Reads the model roles, not
// QTableWidget::item(), so any QAbstractItemView answers. `rows`/`cols` let
// a driver iterate without guessing.
QJsonObject AutomationServer::doCell(const QString& target, const QString& value) const
{
    QAbstractItemView* view = nullptr;
    QModelIndex index;
    const QJsonObject failure = resolveCell(target, value, view, index);
    if (!failure.isEmpty()) {
        return failure;
    }
    const QAbstractItemModel* m = view->model();
    const QItemSelectionModel* sm = view->selectionModel();
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("target"), target},
        {QStringLiteral("class"), shortClassName(view)},
        {QStringLiteral("row"), index.row()},
        {QStringLiteral("col"), index.column()},
        {QStringLiteral("text"), m->data(index, Qt::DisplayRole).toString()},
        {QStringLiteral("toolTip"), m->data(index, Qt::ToolTipRole).toString()},
        {QStringLiteral("accessibleText"), m->data(index, Qt::AccessibleTextRole).toString()},
        {QStringLiteral("selected"), sm != nullptr && sm->isSelected(index)},
        {QStringLiteral("rows"), m->rowCount(view->rootIndex())},
        {QStringLiteral("cols"), m->columnCount(view->rootIndex())},
    };
}

QJsonObject AutomationServer::doScrollTo(const QString& target) const
{
    QWidget* w = resolveWidget(target);
    if (!w)
        return err(QStringLiteral("widget or window not found: ") + target);

    QScrollArea* area = nullptr;
    for (QWidget* p = w->parentWidget(); p; p = p->parentWidget()) {
        if (auto* sa = qobject_cast<QScrollArea*>(p)) {
            area = sa;
            break;
        }
    }
    if (!area)
        return err(QStringLiteral("'") + target
                   + QStringLiteral("' has no QScrollArea ancestor to scroll"));

    area->ensureWidgetVisible(w);

    // Round-trip confirmation: the scrollbar position that resulted and
    // whether the widget's rect now intersects the viewport.
    const int vValue = area->verticalScrollBar()
        ? area->verticalScrollBar()->value() : 0;
    const int hValue = area->horizontalScrollBar()
        ? area->horizontalScrollBar()->value() : 0;
    const QRect vp = area->viewport()->rect()
        .translated(area->viewport()->mapToGlobal(QPoint(0, 0)));
    const QRect wr = w->rect().translated(w->mapToGlobal(QPoint(0, 0)));

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("target"), target},
        {QStringLiteral("class"), shortClassName(w)},
        {QStringLiteral("scrollArea"), shortClassName(area)},
        {QStringLiteral("vScroll"), vValue},
        {QStringLiteral("hScroll"), hValue},
        {QStringLiteral("inViewport"), vp.intersects(wr)},
    };
}

// ── Button drop-down popup (#3646 fidelity) ─────────────────────────────────
// `showMenu <target>` pops a QToolButton/QPushButton drop-down menu. The show is
// POSTED onto the GUI event loop (singleShot(0)) and the owning window is
// raised+activated first — showing the native popup window from inside the
// socket-read callback, or while the app is backgrounded, re-enters Cocoa and
// segfaults in QWindow::geometry(). Raising is unconditional here (unlike the
// gated raiseWindowForPopup used during sweeps) because an explicit showMenu IS
// a request to bring the menu to the foreground.
QJsonObject AutomationServer::doShowMenu(const QString& target) const
{
    QWidget* w = resolveWidget(target);
    if (!w)
        return err(QStringLiteral("widget not found: ") + target);
    if (!w->isVisible())
        return err(QStringLiteral("refused: '") + target + QStringLiteral("' is not visible"));

    QMenu* menu = nullptr;
    if (auto* tb = qobject_cast<QToolButton*>(w))
        menu = tb->menu();
    else if (auto* pb = qobject_cast<QPushButton*>(w))
        menu = pb->menu();
    if (!menu)
        return err(QStringLiteral("'") + target
                   + QStringLiteral("' has no drop-down menu (expected a QToolButton/QPushButton with menu())"));

    QPointer<QMenu> mg = menu;
    QPointer<QWidget> bg = w;
    QPointer<QWidget> win = w->window();
    QTimer::singleShot(0, qApp, [mg, bg, win]() {
        if (!mg || !bg)
            return;
        if (win && win->isVisible()) {   // realize + activate so Cocoa has an anchor
            win->raise();
            win->activateWindow();
        }
        mg->popup(bg->mapToGlobal(QPoint(0, bg->height())));
    });
    qCInfo(lcAutomation).noquote() << "showMenu on" << target;

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("target"), target},
        {QStringLiteral("class"), shortClassName(w)},
        {QStringLiteral("deferred"), true},   // popup runs next turn; dumpTree to read it
    };
}

// Shared scaffolding for deferred synthetic menu triggers (contextMenu /
// rightClick): resolve and visibility-check the target, parse an optional local
// "<x> <y>" (default centre), then post onto the GUI loop with the window raised
// so the native popup has an anchor. `send` builds and dispatches the event.
QJsonObject AutomationServer::postDeferredMenuTrigger(
    const QString& target, const QString& value, const char* verb,
    std::function<void(QWidget*, QPoint, QPoint)> send) const
{
    QWidget* w = resolveWidget(target);
    if (!w) {
        return err(QStringLiteral("widget not found: ") + target);
    }
    if (!w->isVisible()) {
        return err(QStringLiteral("refused: '") + target + QStringLiteral("' is not visible"));
    }
    // Disabled refusal (parity with clickAt / the #4116-review rightClick):
    // a synthetic gesture on a disabled widget is a silent no-op that would
    // otherwise report ok:true.
    if (!w->isEnabled()) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"),
                            QStringLiteral("refused: '") + target
                                + QStringLiteral("' is disabled")},
                           {QStringLiteral("disabled"), true},
                           {QStringLiteral("class"), shortClassName(w)}};
    }

    QPoint local = w->rect().center();
    const QStringList parts = value.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (!parts.isEmpty() && parts.size() != 2) {
        return err(QString::fromLatin1(verb)
                   + QStringLiteral(" requires either no offset or exactly x y"));
    }
    if (parts.size() == 2) {
        bool okx = false, oky = false;
        const int x = parts.at(0).toInt(&okx);
        const int y = parts.at(1).toInt(&oky);
        if (!okx || !oky) {
            return err(QString::fromLatin1(verb)
                       + QStringLiteral(" offset x/y must be integers"));
        }
        local = QPoint(x, y);
        // Bounds refusal (same parity): an out-of-rect point would deliver a
        // press Qt translates onto an ancestor the caller never named.
        if (!w->rect().contains(local)) {
            return err(QString::fromLatin1(verb) + QStringLiteral(": (")
                       + QString::number(x) + QStringLiteral(", ")
                       + QString::number(y) + QStringLiteral(") is outside '")
                       + target + QStringLiteral("' (")
                       + QString::number(w->width()) + QStringLiteral("x")
                       + QString::number(w->height()) + QStringLiteral(")"));
        }
    }

    QPointer<QWidget> wp = w;
    QPointer<QWidget> win = w->window();
    QTimer::singleShot(0, qApp, [wp, win, local, send = std::move(send)]() {
        if (!wp)
            return;
        if (win && win->isVisible()) {   // realize + activate so Cocoa has an anchor
            win->raise();
            win->activateWindow();
        }
        send(wp, local, wp->mapToGlobal(local));
    });
    qCInfo(lcAutomation).noquote() << verb << "on" << target << "at" << local;

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("target"), target},
        {QStringLiteral("class"), shortClassName(w)},
        {QStringLiteral("x"), local.x()},
        {QStringLiteral("y"), local.y()},
        {QStringLiteral("deferred"), true},   // popup runs next turn; dumpTree to read it
    };
}

// `contextMenu <target> [x y]` (#3858): reaches menus built in a
// customContextMenuRequested handler or contextMenuEvent override, which showMenu
// can't. Sends a QContextMenuEvent through event() so Qt dispatches by
// contextMenuPolicy. Posted to the GUI loop: a QMenu popped inside the socket
// callback re-enters Cocoa and segfaults when backgrounded. The popped menu is
// then visible to dumpTree and invoke.
QJsonObject AutomationServer::doContextMenu(const QString& target,
                                            const QString& value) const
{
    // Qt context-menu policy path (contextMenuEvent / customContextMenuRequested).
    return postDeferredMenuTrigger(target, value, "contextMenu",
        [](QWidget* w, QPoint local, QPoint global) {
            QContextMenuEvent ev(QContextMenuEvent::Mouse, local, global);
            QApplication::sendEvent(w, &ev);
        });
}

// ── Real right-button press for mousePressEvent menus (#3646) ────────────────
// Some widgets build context menus directly from mousePressEvent instead of
// Qt's context-menu policy. SpectrumWidget is the important case: its
// panadapter menu is position-sensitive and lives behind a real right-button
// press, so QContextMenuEvent does not reach it. Post a right-button press onto
// the GUI loop and leave the menu's nested event loop to dumpTree/invoke.
QJsonObject AutomationServer::doDoubleClick(const QString& target,
                                           const QString& value)
{
    if (target.isEmpty())
        return err(QStringLiteral("doubleClick requires a target widget"));

    // Coordinates are optional here (unlike clickAt, whose contract requires
    // them): a double-click is aimed at a control, and its centre is the
    // point a person would hit. Resolve it so the shared clickAt path still
    // receives explicit coordinates and applies every guard it normally does.
    QString coords = value.trimmed();
    if (coords.isEmpty()) {
        QWidget* w = resolveWidget(target);
        if (!w)
            return err(QStringLiteral("widget not found: ") + target);
        if (!w->isVisible())
            return err(QStringLiteral("refused: '") + target
                       + QStringLiteral("' is not visible"));
        const QPoint c = w->rect().center();
        coords = QString::number(c.x()) + QLatin1Char(' ') + QString::number(c.y());
    }
    return doClickAt(target, coords, ClickKind::Double);
}

QJsonObject AutomationServer::doRightClick(const QString& target,
                                           const QString& value) const
{
    // Real right-button press — for widgets that build their menu directly in
    // mousePressEvent (SpectrumWidget), which a QContextMenuEvent never reaches.
    return postDeferredMenuTrigger(target, value, "rightClick",
        [](QWidget* w, QPoint local, QPoint global) {
            QMouseEvent ev(QEvent::MouseButtonPress,
                           QPointF(local), QPointF(local), QPointF(global),
                           Qt::RightButton, Qt::RightButton, Qt::NoModifier);
            QApplication::sendEvent(w, &ev);
        });
}

QJsonObject AutomationServer::doHitTest(const QString& target,
                                        const QString& value) const
{
    QWidget* w = resolveWidget(target);
    if (!w) {
        return err(QStringLiteral("widget not found: ") + target);
    }
    if (!w->isVisible()) {
        return err(QStringLiteral("refused: '") + target
                   + QStringLiteral("' is not visible"));
    }

    QPoint local = w->rect().center();
    const QStringList parts = value.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (parts.size() == 1) {
        // One coordinate is ambiguous — silently hit-testing rect().center()
        // instead lets a mask/pass-through assertion pass against the wrong
        // point with ok:true. (#3999 review)
        return err(QStringLiteral("hitTest needs both x and y (got one coordinate)"));
    }
    if (parts.size() >= 2) {
        bool okx = false;
        bool oky = false;
        const int x = parts.at(0).toInt(&okx);
        const int y = parts.at(1).toInt(&oky);
        if (!okx || !oky) {
            return err(QStringLiteral("hitTest offset x/y must be integers"));
        }
        local = QPoint(x, y);
    }

    const QPoint global = w->mapToGlobal(local);
    QWidget* child = w->childAt(local);
    QWidget* globalHit = QApplication::widgetAt(global);

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("target"), target},
        {QStringLiteral("targetWidget"), describeHitWidget(w)},
        {QStringLiteral("x"), local.x()},
        {QStringLiteral("y"), local.y()},
        {QStringLiteral("globalX"), global.x()},
        {QStringLiteral("globalY"), global.y()},
        {QStringLiteral("insideTarget"), w->rect().contains(local)},
        {QStringLiteral("childAt"), describeHitWidget(child)},
        {QStringLiteral("widgetAt"), describeHitWidget(globalHit)},
    };
}

// clickAt: a real mouse click at a point, for widgets name matching can't reach
// (shared accessibleNames). x/y are GLOBAL (dumpTree geometry), or LOCAL with a
// target. Safety: Qt re-delivers an unaccepted press up the parent chain, so the
// TX-keying guard walks every ancestor of the hit widget, and a disabled hit
// widget is refused. A coordinate click must never bypass
// AETHER_AUTOMATION_ALLOW_TX. Delivery is deferred to a clean main-loop turn.
QJsonObject AutomationServer::doClickAt(const QString& target,
                                        const QString& value,
                                        ClickKind kind)
{
    const QStringList parts = value.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (parts.size() < 2)
        return err(QStringLiteral("clickAt needs both x and y"));
    bool okx = false;
    bool oky = false;
    const int x = parts.at(0).toInt(&okx);
    const int y = parts.at(1).toInt(&oky);
    if (!okx || !oky)
        return err(QStringLiteral("clickAt x/y must be integers"));

    QPoint global;
    QWidget* w = nullptr;
    if (target.isEmpty()) {
        // Global-coordinate form: resolve the widget under the screen point.
        global = QPoint(x, y);
        w = QApplication::widgetAt(global);
        if (!w)
            return err(QStringLiteral("clickAt: no widget at global (")
                       + QString::number(x) + QStringLiteral(", ")
                       + QString::number(y) + QStringLiteral(")"));
    } else {
        // Target-local form: x/y are offsets inside the resolved widget.
        w = resolveWidget(target);
        if (!w)
            return err(QStringLiteral("widget not found: ") + target);
        if (!w->isVisible())
            return err(QStringLiteral("refused: '") + target
                       + QStringLiteral("' is not visible"));
        const QPoint local(x, y);
        // Out-of-bounds local points must not click at all: Qt would translate
        // the press up the parent chain and land it on an ancestor the caller
        // never named (and the TX guard below never saw the reply claim for).
        if (!w->rect().contains(local)) {
            return err(QStringLiteral("clickAt: (") + QString::number(x)
                       + QStringLiteral(", ") + QString::number(y)
                       + QStringLiteral(") is outside '") + target
                       + QStringLiteral("' (") + QString::number(w->width())
                       + QStringLiteral("x") + QString::number(w->height())
                       + QStringLiteral(")"));
        }
        global = w->mapToGlobal(local);
        if (QWidget* child = w->childAt(local))
            w = child;  // route to the deepest child for a faithful click
    }

    // Refuse a disabled hit widget, exactly like invoke(): Qt drops input
    // events to disabled widgets, so the click is a silent no-op that we would
    // otherwise report as ok:true — the control is greyed out for a reason.
    // isEnabled() is effective (false if any ancestor is disabled). (#3646)
    if (!w->isEnabled()) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"),
                            QStringLiteral("refused: '") + shortClassName(w)
                                + QStringLiteral("' at the point is disabled — "
                                                 "the click would be dropped")},
                           {QStringLiteral("disabled"), true},
                           {QStringLiteral("class"), shortClassName(w)}};
    }

    if (hasAnalyzerRfInChain(w)) {
        return err(QStringLiteral("Use lab sweep for analyzer RF; coordinate automation is unavailable on this control"));
    }

    // TX-safety guard — a raw coordinate click must honor the same opt-in as
    // invoke(), or it becomes a bypass around the keying gate. Walk the whole
    // ancestor chain (see the function comment): an unaccepted press propagates
    // to parents, so every widget Qt could deliver this click to must pass.
    // (#3646 safety.)
    const bool transmitControl = hasTransmitControlInChain(w);
    if (!m_txAllowed && transmitControl) {
        for (const QWidget* p = w; p; p = p->parentWidget()) {
            if (!isTransmitControl(p) || !txActionRequiresPermission(p)) {
                continue;
            }
            qCWarning(lcAutomation).noquote()
                << "BLOCKED transmit-related clickAt on" << shortClassName(w)
                << "(keying control in chain:" << shortClassName(p)
                << ") at global" << global;
            return err(QStringLiteral("blocked: point resolves into '")
                       + shortClassName(p)
                       + QStringLiteral("', a transmit-keying control (TX-safety "
                                        "guard). Enable \"Allow TX via MCP\" in Radio "
                                        "Setup → Network (or set "
                                        "AETHER_AUTOMATION_ALLOW_TX=1) to override."));
        }
    }

    // Power-ceiling rail (#3646): invoke() clamps RF/Tune power setValue to
    // AETHER_AUTOMATION_TX_MAX_POWER, but a groove click on the slider pages
    // the setpoint to an arbitrary value we cannot clamp after the fact. When
    // the rail is armed, refuse the click and point at the clamped path instead
    // of letting a coordinate click walk power past the configured ceiling.
    if (m_txMaxPower >= 0) {
        if (const QWidget* setpoint = txSetpointInChain(w)) {
            const QString an = setpoint->accessibleName();
            qCWarning(lcAutomation).noquote()
                << "BLOCKED clickAt on TX setpoint" << an
                << "— power ceiling" << m_txMaxPower
                << "is armed; use invoke setValue (clamped)";
            return err(QStringLiteral("blocked: '") + an
                       + QStringLiteral("' click would bypass the power "
                                        "ceiling (AETHER_AUTOMATION_TX_MAX_"
                                        "POWER). Use `invoke '") + an
                       + QStringLiteral("' setValue <n>`, which clamps."));
        }
    }

    const QPoint local = w->mapFromGlobal(global);
    QPointer<QWidget> wp = w;
    QPointer<QWidget> win = w->window();
    const std::shared_ptr<TxPointerAction> txPointer = transmitControl
        ? TxPointerAction::prepare(w, txController()) : nullptr;
    if (transmitControl && !txPointer) {
        return err(QStringLiteral("transmit control has no available scoped pointer action"));
    }
    const bool wantDouble = (kind == ClickKind::Double);
    QTimer::singleShot(0, qApp, [wp, win, local, global, wantDouble, txPointer]() {
        if (!wp)
            return;
        raiseWindowForPopup(win);  // valid active window for any popup it raises
        if (txPointer) {
            txPointer->press(global);
            txPointer->release(global);
            if (wantDouble && wp) {
                // Reflect the first activation's UI changes (for example a
                // cleared text field), but derive only from the original raw
                // input. A cancelled input cannot capture fresh authority here.
                if (const auto second = TxPointerAction::prepare(wp, txPointer->controller())) {
                    second->press(global);
                    second->release(global);
                }
            }
            return;
        }
        const QPointF lf(local);
        const QPointF gf(global);
        QMouseEvent press(QEvent::MouseButtonPress, lf, lf, gf,
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(wp, &press);
        if (!wp)
            return;
        QMouseEvent release(QEvent::MouseButtonRelease, lf, lf, gf,
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(wp, &release);
        if (!wantDouble || !wp)
            return;
        // The second half of a real double-click. Qt's own sequence is
        // Press, Release, DblClick, Release — the window system sends the
        // DblClick INSTEAD of a second Press, and a widget that overrides
        // mouseDoubleClickEvent only ever sees that type. Sending another
        // Press here would drive the single-click path twice instead.
        QMouseEvent dbl(QEvent::MouseButtonDblClick, lf, lf, gf,
                        Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(wp, &dbl);
        if (!wp)
            return;
        QMouseEvent release2(QEvent::MouseButtonRelease, lf, lf, gf,
                             Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(wp, &release2);
    });

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("clicked"), describeHitWidget(w)},
        {QStringLiteral("globalX"), global.x()},
        {QStringLiteral("globalY"), global.y()},
        {QStringLiteral("localX"), local.x()},
        {QStringLiteral("localY"), local.y()},
        {QStringLiteral("deferred"), true},   // press/release run next main-loop turn
    };
}

namespace {
// Stable token for a refused `pan close` entry; scripts match on it.
QString panCloseRefusalReason(RadioModel::PanCloseRefusal refusal)
{
    using Refusal = RadioModel::PanCloseRefusal;
    switch (refusal) {
    case Refusal::InventoryUncertain: return QStringLiteral("inventory-uncertain");
    case Refusal::NoSuchPan: return QStringLiteral("no-such-pan");
    case Refusal::NotConnected: return QStringLiteral("not-connected");
    case Refusal::StaleSession: return QStringLiteral("stale-session");
    case Refusal::RemoveNotSupported: return QStringLiteral("remove-not-supported");
    case Refusal::NotOwned: return QStringLiteral("not-owned");
    case Refusal::LastPan: return QStringLiteral("last-panadapter");
    case Refusal::Transmitting: return QStringLiteral("transmitting");
    case Refusal::None: break;
    }
    return QStringLiteral("backend-refused");
}
} // namespace

// Panadapter lifecycle (#3646): `pan create|add`; `pan center <mhz>` (the band
// change lever: `tune` clamps to the pan's range, #292); `pan close|remove
// <panId|index|active|all>` via RadioModel::removePanadapter, which sends both
// `display pan remove` and `display panafall remove` (#3843). Create is async
// (the radio assigns pan_id): re-read `get pans`.
QJsonObject AutomationServer::doPan(const QString& action, const QString& arg)
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));
    RadioModel* radio = m_radioModel;

    if (action == QLatin1String("create") || action == QLatin1String("add")) {
        const int have = radio->panadapters().size();
        const int limit = radio->maxPanadapters();
        if (have >= limit)
            return err(QStringLiteral("refused: at panadapter limit (%1)").arg(limit));
        if (!radio->createPanadapter()) {
            return err(QStringLiteral("pan creation was not admitted by this backend"));
        }
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("pan"), QStringLiteral("create")},
                           {QStringLiteral("requested"), true}, {QStringLiteral("priorCount"), have}};
    }

    if (action == QLatin1String("range")) {
        const QStringList parts = arg.trimmed().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (parts.size() != 3) {
            return err(QStringLiteral("pan range requires <panId|index|active> <center MHz> <width MHz>"));
        }
        PanadapterModel* pan = nullptr;
        if (parts[0] == QLatin1String("active")) {
            pan = radio->activePanadapter();
        } else if (parts[0].startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) {
            pan = radio->panadapter(parts[0]);
        } else {
            bool valid = false;
            const int index = parts[0].toInt(&valid);
            if (valid && index >= 0 && index < radio->panadapters().size()) {
                pan = radio->panadapters().at(index);
            }
        }
        bool centerValid = false;
        bool widthValid = false;
        const double center = parts[1].toDouble(&centerValid);
        const double width = parts[2].toDouble(&widthValid);
        if (!pan || !radio->isConnected() || !pan->ownedByClient(radio->ourClientHandle())
            || !centerValid || !widthValid || !std::isfinite(center) || !std::isfinite(width)
            || width <= 0 || center < width / 2.0) {
            return err(QStringLiteral("pan range requires an owned live pan and finite positive geometry"));
        }
        const auto control = radio->backendCapabilities().panDisplayControl;
        if (!control || !control->supports(PanDisplayField::Geometry)
            || !control->geometry.contains(PanGeometryComponent::Center)
            || !control->geometry.contains(PanGeometryComponent::Bandwidth)) {
            return err(QStringLiteral("this backend does not accept pan center and width"));
        }
        const QString id = pan->panId();
        radio->requestPanCenter(id, center, width);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("pan"), QStringLiteral("range")},
                           {QStringLiteral("panId"), id}, {QStringLiteral("requested"), true}};
    }
    if (action == QLatin1String("center")) {
        // Same contract as `tune` — see refuseUntunableMhz(). It matters more
        // here: optimistic receive controls clamp the LOW edge and any declared
        // receivePanCenterControl. Without a declared range, an out-of-range
        // centre can still be optimistically stored and advertised over TCI
        // (`dds:`) even though the radio rejects it — the same silent no-op as
        // #4550, one verb over.
        double mhz = 0.0;
        if (const auto refusal = refuseUntunableMhz(QStringLiteral("pan center"), arg, mhz))
            return *refusal;
        radio->setPanCenter(mhz);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("pan"), QStringLiteral("center")},
                           {QStringLiteral("centerMhz"), mhz}, {QStringLiteral("requested"), true}};
    }

    if (action == QLatin1String("rfgain")) {
        // `pan rfgain <dB>` or `pan rfgain <panId> <dB>`.
        //
        // Added because the control itself lives in the SpectrumOverlayMenu,
        // which is hidden until the operator opens it — so the only way to
        // exercise RF gain from a script was to drive a popup. On a radio where
        // the preamp is RADIO-WIDE (the HL2's single AD9866 behind every DDC)
        // the thing worth asserting is that one change reaches EVERY pan, and
        // that is exactly what could not be tested before.
        const QStringList parts = arg.trimmed().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (parts.isEmpty())
            return err(QStringLiteral("pan rfgain requires a gain in dB"));
        bool okG = false;
        const QString panId = (parts.size() > 1) ? parts.first() : QString();
        const int gain = parts.last().toInt(&okG);
        if (!okG)
            return err(QStringLiteral("pan rfgain requires an integer gain in dB"));
        const QString target = panId.isEmpty()
                                   ? (radio->activePanadapter()
                                          ? radio->activePanadapter()->panId()
                                          : QString())
                                   : panId;
        if (target.isEmpty())
            return err(QStringLiteral("pan rfgain: no panadapter to address"));
        radio->setPanRfGainFor(target, gain);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("pan"), QStringLiteral("rfgain")},
                           {QStringLiteral("panId"), target},
                           {QStringLiteral("gain"), gain}, {QStringLiteral("requested"), true}};
    }

    if (action == QLatin1String("autorfgain")) {
        // `pan autorfgain [on|off]`, report with no argument. The checkbox lives in a
        // popup that doInvoke() can't reach, so this is the scripted on/off switch.
        // Radio-wide: no pan id (one front end behind every DDC).
        const QString raw = arg.trimmed();
        // `pan autorfgain floor <dB>` — how deaf the loop may make the
        // receiver, the second of the two numbers the operator owns. There is
        // no GUI control for it yet; this verb is the whole of it, and it is
        // here rather than nowhere because the DEFAULT is a chosen value inside
        // one station's measured bound and a bench needs to be able to argue
        // with it without a rebuild.
        if (raw.startsWith(QLatin1String("floor"), Qt::CaseInsensitive)) {
            const QStringList fp = raw.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            auto* ag = radio->autoRfGain();
            if (!ag) {
                return err(QStringLiteral(
                    "pan autorfgain: this radio has no automatic RF gain control"));
            }
            if (fp.size() < 2) {
                return err(QStringLiteral(
                    "pan autorfgain floor requires a value in dB below the "
                    "operator's own RF Gain setting"));
            }
            bool okF = false;
            const int floorDb = fp.at(1).toInt(&okF);
            if (!okF)
                return err(QStringLiteral("pan autorfgain floor requires an integer dB"));
            ag->setFloorDb(floorDb);
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("pan"), QStringLiteral("autorfgain")},
                               {QStringLiteral("floorDb"), floorDb},
                               {QStringLiteral("requested"), true}};
        }
        // `pan autorfgain mode <bandscope|ramp|probe|binary>` -- WHICH CONTROL LAW.
        //
        // Here for the same reason `floor` is: the release condition on this
        // radio is an open question (#5535), the three laws are the same pure
        // function with different numbers, and a bench that cannot switch
        // between them without a rebuild cannot answer the question. There is
        // no GUI control and deliberately so -- this is a bench affordance, not
        // an operator one.
        if (raw.startsWith(QLatin1String("mode"), Qt::CaseInsensitive)) {
            const QStringList mp = raw.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            auto* ag = radio->autoRfGain();
            if (!ag) {
                return err(QStringLiteral(
                    "pan autorfgain: this radio has no automatic RF gain control"));
            }
            if (mp.size() < 2) {
                return err(QStringLiteral(
                    "pan autorfgain mode requires a law name; this radio has: "
                    "%1").arg(ag->laws().join(QLatin1String(", "))));
            }
            const QString name = mp.at(1);
            if (!ag->setLaw(name)) {
                return err(QStringLiteral(
                               "pan autorfgain mode: this radio has no law called "
                               "\"%1\". Nothing was changed.").arg(name));
            }
            // As with `on|off`: what the backend actually installed is a
            // `health` row, not this echo.
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("pan"), QStringLiteral("autorfgain")},
                               {QStringLiteral("mode"), name},
                               {QStringLiteral("requested"), true}};
        }
        const QString v = raw.toLower();
        if (v.isEmpty()) {
            auto* status = radio->autoRfGain();
            QJsonObject report{{QStringLiteral("ok"), true},
                               {QStringLiteral("pan"), QStringLiteral("autorfgain")},
                               {QStringLiteral("available"), status != nullptr},
                               {QStringLiteral("requested"), false}};
            if (status) {
                report.insert(QStringLiteral("armed"), status->isArmed());
                report.insert(QStringLiteral("refusal"), status->lastArmRefusalReason());
            }
            return report;
        }
        const bool on = (v == QLatin1String("on") || v == QLatin1String("true")
                         || v == QLatin1String("1"));
        const bool off = (v == QLatin1String("off") || v == QLatin1String("false")
                          || v == QLatin1String("0"));
        if (!on && !off)
            return err(QStringLiteral("pan autorfgain takes on|off, "
                                      "mode <bandscope|ramp|probe|binary>, floor <dB>, "
                                      "or nothing to report"));
        auto* ag = radio->autoRfGain();
        if (!ag) {
            return err(QStringLiteral(
                "pan autorfgain: this radio has no automatic RF gain control"));
        }
        ag->setArmed(on);
        // `requested` is what was asked and `armed` is what the backend did;
        // they differ when it declined, and `refusal` then carries the same
        // sentence the GUI shows (#5817). The verb used to report only the
        // request, so a headless caller had to scrape the log to learn the
        // arm never took.
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("pan"), QStringLiteral("autorfgain")},
                           {QStringLiteral("requested"), on},
                           {QStringLiteral("armed"), ag->isArmed()},
                           {QStringLiteral("refusal"), ag->lastArmRefusalReason()}};
    }

    if (action == QLatin1String("float") || action == QLatin1String("dock")) {
        // `pan float <panId|index|active>` / `pan dock …` — the reparent +
        // GPU re-initialize path (#2495/#4319/#4617) made drivable headlessly
        // (#4864). The UI affordances are unreachable from the bridge: the
        // per-pan float button hides in single-pan mode and the context-menu
        // pop-out is a transient QMenu.
        const QString a = arg.trimmed();
        QString panId;
        if (a.isEmpty() || a.compare(QLatin1String("active"), Qt::CaseInsensitive) == 0) {
            if (const PanadapterModel* p = radio->activePanadapter())
                panId = p->panId();
        } else if (a.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) {
            panId = a;
        } else {
            bool okIdx = false;
            const int idx = a.toInt(&okIdx);
            if (okIdx && idx >= 0 && idx < radio->panadapters().size())
                panId = radio->panadapters().at(idx)->panId();
        }
        if (panId.isEmpty())
            return err(QStringLiteral("pan %1: no panadapter to address (want "
                                      "<panId|index|active>)").arg(action));

        const QList<QWidget*> stacks =
            findWidgetsByClass(QStringLiteral("PanadapterStack"));
        if (stacks.isEmpty())
            return err(QStringLiteral("no PanadapterStack found"));

        QVariantMap snap;
        if (!QMetaObject::invokeMethod(stacks.first(), "automationFloatDock",
                                       Qt::DirectConnection,
                                       Q_RETURN_ARG(QVariantMap, snap),
                                       Q_ARG(QString, action),
                                       Q_ARG(QString, panId))) {
            return err(QStringLiteral("PanadapterStack::automationFloatDock failed"));
        }
        if (snap.contains(QStringLiteral("error")))
            return err(snap.value(QStringLiteral("error")).toString());

        QJsonObject out = QJsonObject::fromVariantMap(snap);
        out[QStringLiteral("ok")] = true;
        return out;
    }

    if (action == QLatin1String("close") || action == QLatin1String("remove")) {
        const QString a = arg.trimmed();
        if (a.isEmpty())
            return err(QStringLiteral("pan close requires <panId|index|active|all>"));

        const bool all = (a.compare(QLatin1String("all"), Qt::CaseInsensitive) == 0);
        QStringList panIds;
        if (all) {
            for (const PanadapterModel* p : radio->panadapters())
                panIds << p->panId();
        } else if (a.compare(QLatin1String("active"), Qt::CaseInsensitive) == 0) {
            if (const PanadapterModel* p = radio->activePanadapter())
                panIds << p->panId();
        } else if (a.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) {
            panIds << a;   // explicit radio stream id
        } else {
            bool okIdx = false;
            const int idx = a.toInt(&okIdx);
            if (!okIdx)
                return err(QStringLiteral("pan close: '") + a
                           + QStringLiteral("' is not a panId (0x…), index, 'active', or 'all'"));
            const QString pid = panIdForIndex(idx);
            if (pid.isEmpty())
                return err(QStringLiteral("no pan with index ") + a);
            panIds << pid;
        }
        if (panIds.isEmpty())
            return err(QStringLiteral("no matching panadapter to close"));
        // Match the GUI guard for a single targeted close; `all` is an explicit
        // teardown so it is allowed to remove the last pan.
        if (!all && radio->panadapters().size() <= 1)
            return err(QStringLiteral("refused: cannot close the last panadapter"));

        const RadioControlSession session = radio->controlSession();
        QMap<QString, QPointer<PanadapterModel>> originals;
        for (const QString& pid : panIds) { originals.insert(pid, radio->panadapter(pid)); }
        bool anyRequested = false;
        QJsonArray closed;
        for (const QString& pid : panIds) {
            const PanadapterModel* p = radio->panadapter(pid);
            const QString wfId = p ? p->waterfallId() : QString();
            // Single source of truth: drive the production teardown so this verb
            // exercises the exact GUI close path. removePanadapter sends the
            // FlexLib-correct pair "display pan remove" + "display panafall
            // remove" for a panafall, so the waterfall is freed too. (#3843)
            const PanCloseIntent intent = all ? PanCloseIntent::ExplicitTeardown : PanCloseIntent::Ordinary;
            bool requested = false;
            QString reason;
            if (!radio->controlSessionCurrent(session)) {
                reason = QStringLiteral("stale-session");
            } else if (!originals.value(pid)) {
                reason = QStringLiteral("no-such-pan");
            } else if (radio->panadapter(pid) != originals.value(pid)) {
                reason = QStringLiteral("pan-replaced");
            } else {
                const RadioModel::PanCloseRefusal refusal = radio->panCloseRefusal(pid, intent);
                requested = radio->removePanadapter(pid, intent);
                if (!requested) {
                    reason = panCloseRefusalReason(refusal);
                }
            }
            anyRequested = anyRequested || requested;
            QJsonObject o{{QStringLiteral("panId"), pid},
                          {QStringLiteral("resolved"), p != nullptr},
                          {QStringLiteral("requested"), requested}};
            if (!reason.isEmpty())
                o[QStringLiteral("reason")] = reason;
            if (!wfId.isEmpty())
                o[QStringLiteral("waterfallId")] = wfId;
            closed.append(o);
            qCInfo(lcAutomation).noquote() << "pan close" << pid
                                           << (wfId.isEmpty() ? QString() : QStringLiteral("+ wf ") + wfId);
        }
        return QJsonObject{
            {QStringLiteral("ok"), anyRequested},
            {QStringLiteral("pan"), QStringLiteral("close")},
            {QStringLiteral("requested"), anyRequested},   // radio echoes removal; re-poll get pans
            {QStringLiteral("closed"), closed},
        };
    }

    return err(QStringLiteral("unknown pan action: ") + action
               + QStringLiteral(" (create|add|remove|close|center|rfgain)"));
}

// ── Panadapter layout (bridge test hook) ────────────────────────────────────
// `layout rearrange <id>` drives PanadapterStack::rearrangeLayout directly, so
// the splitter reparent / GPU-surface path is exercisable regardless of how
// many panadapters the radio has actually granted (MultiFlex capacity caps
// live multi-pan on shared radios, which otherwise makes the add-2nd-pan
// crash path — #4091 — unreachable from the bridge). `layout get` reports the
// saved layout id and current pan counts without changing anything. This does
// NOT persist PanadapterLayout — it is a transient exerciser, not the
// production layout-change path.
QJsonObject AutomationServer::doLayout(const QString& action, const QString& arg)
{
    const QList<QWidget*> stacks =
        findWidgetsByClass(QStringLiteral("PanadapterStack"));
    if (stacks.isEmpty()) {
        return err(QStringLiteral("no PanadapterStack found (connect a radio first)"));
    }

    QString layoutId;   // empty → query-only (the "get" action)
    if (action == QLatin1String("rearrange")) {
        layoutId = arg.trimmed();
        if (layoutId.isEmpty()) {
            return err(QStringLiteral("layout rearrange requires a layout id "
                                      "(1|2v|2h|2h1|12h|3v|2x2|4v|3h2|2x3|4h3|2x4)"));
        }
    } else if (action != QLatin1String("get")) {
        return err(QStringLiteral("unknown layout action: ") + action
                   + QStringLiteral(" (rearrange|get)"));
    }

    QVariantMap snap;
    if (!QMetaObject::invokeMethod(stacks.first(), "automationRearrange",
                                   Qt::DirectConnection,
                                   Q_RETURN_ARG(QVariantMap, snap),
                                   Q_ARG(QString, layoutId))) {
        return err(QStringLiteral("PanadapterStack::automationRearrange failed"));
    }
    // An unknown layout id comes back as an error map — pass it through
    // instead of stamping ok:true over it (#4091 test honesty).
    if (snap.contains(QStringLiteral("error"))) {
        return err(snap.value(QStringLiteral("error")).toString());
    }

    QJsonObject out = QJsonObject::fromVariantMap(snap);
    out[QStringLiteral("ok")] = true;
    out[QStringLiteral("layout")] = action;
    return out;
}

// ── UI scale (report / persist for next launch) ─────────────────────────────
// `scale` reports the effective UI scale so automation can assert the process
// launched at the intended fractional QT_SCALE_FACTOR (pairs with `get rhi`
// to prove the #4091 even-alignment fix). `scale <pct>` persists UiScalePercent
// so a subsequent relaunch reproduces that configuration — QT_SCALE_FACTOR must
// be set before QApplication (main.cpp), so it can only apply on next launch;
// this never mutates the running process's scale. Values match the View → UI
// Scale menu steps.
QJsonObject AutomationServer::doScale(const QString& arg)
{
    AppSettings& s = AppSettings::instance();
    QJsonObject out{{QStringLiteral("ok"), true}, {QStringLiteral("scale"), true}};

    const QByteArray env = qgetenv("QT_SCALE_FACTOR");
    out[QStringLiteral("qtScaleFactorEnv")] =
        env.isEmpty() ? QJsonValue() : QJsonValue(QString::fromUtf8(env));
    out[QStringLiteral("uiScalePercentSaved")] =
        s.value(QStringLiteral("UiScalePercent"), QStringLiteral("100")).toInt();
    if (QScreen* scr = QApplication::primaryScreen()) {
        out[QStringLiteral("primaryScreenDpr")] = scr->devicePixelRatio();
    }

    const QString a = arg.trimmed();
    if (!a.isEmpty()) {
        // Canonical steps duplicate MainWindow.cpp's TU-static kScaleSteps /
        // the View → UI Scale menu (the bridge must not include GUI headers —
        // Engine/UI dependency direction). If the menu grows a step, add it
        // here too; MainWindow.cpp carries the reciprocal note.
        static const QList<int> kScaleSteps = {75, 85, 100, 110, 125, 150, 175, 200};
        bool okI = false;
        const int pct = a.toInt(&okI);
        if (!okI || !kScaleSteps.contains(pct)) {
            return err(QStringLiteral("scale pct must be one of "
                                      "75|85|100|110|125|150|175|200"));
        }
        s.setValue(QStringLiteral("UiScalePercent"), QString::number(pct));
        s.save();
        out[QStringLiteral("uiScalePercentSet")] = pct;
        out[QStringLiteral("appliesOnNextLaunch")] = true;
    }
    return out;
}

QJsonObject AutomationServer::doPanMessage(const QString& action,
                                           const QString& target,
                                           const QString& id,
                                           const QString& title,
                                           const QString& detail,
                                           int timeoutMs,
                                           const QString& tone) const
{
    auto resolveSpectrum = [this, &target]() -> QWidget* {
        const QString trimmed = target.trimmed();
        if (trimmed.isEmpty() || trimmed == QLatin1String("active")) {
            QString activePanId;
            if (m_radioModel && m_radioModel->activePanadapter()) {
                activePanId = m_radioModel->activePanadapter()->panId();
            }
            const QList<QWidget*> spectra =
                findWidgetsByClass(QStringLiteral("SpectrumWidget"));
            if (!activePanId.isEmpty()) {
                for (QWidget* sw : spectra) {
                    for (QWidget* a = sw; a; a = a->parentWidget()) {
                        if (shortClassName(a) == QLatin1String("PanadapterApplet")
                            && a->property("panId").toString() == activePanId) {
                            return sw;
                        }
                    }
                }
            }
            // Active pan unresolved (startup / mid-reconnect / null
            // activePanadapter). Only fall back when there is exactly one
            // panadapter — otherwise silently injecting into pan 0 would target
            // the wrong surface with ok:true. With multiple pans, let the
            // caller surface "no panadapter spectrum for target" (mirrors how
            // `grab pan` errors via panSpectrumWidgetForIndex). (#3999 review)
            if (spectra.size() == 1) {
                return spectra.first();
            }
            return nullptr;
        }

        bool okIndex = false;
        const int index = trimmed.toInt(&okIndex);
        if (okIndex) {
            return panSpectrumWidgetForIndex(index);
        }

        const QList<QWidget*> spectra =
            findWidgetsByClass(QStringLiteral("SpectrumWidget"));
        for (QWidget* sw : spectra) {
            if (sw->objectName() == trimmed) {
                return sw;
            }
            for (QWidget* a = sw; a; a = a->parentWidget()) {
                if (shortClassName(a) == QLatin1String("PanadapterApplet")
                    && a->property("panId").toString() == trimmed) {
                    return sw;
                }
            }
        }
        return nullptr;
    };

    QWidget* spectrum = resolveSpectrum();
    if (!spectrum) {
        return err(QStringLiteral("no panadapter spectrum for target '")
                   + target + QStringLiteral("'"));
    }

    auto snapshot = [spectrum]() {
        QVariantList messages;
        QMetaObject::invokeMethod(spectrum, "overlayMessageSnapshot",
                                  Qt::DirectConnection,
                                  Q_RETURN_ARG(QVariantList, messages));
        QJsonArray arr;
        for (const QVariant& v : messages) {
            arr.append(QJsonObject::fromVariantMap(v.toMap()));
        }
        return arr;
    };

    const QString lower = action.trimmed().toLower();
    if (lower == QLatin1String("list") || lower == QLatin1String("snapshot")) {
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("panmessage"), QStringLiteral("list")},
                           {QStringLiteral("target"), target},
                           {QStringLiteral("messages"), snapshot()}};
    }

    if (lower == QLatin1String("clear")) {
        QMetaObject::invokeMethod(spectrum, "automationClearOverlayMessages",
                                  Qt::DirectConnection);
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("panmessage"), QStringLiteral("clear")},
                           {QStringLiteral("target"), target},
                           {QStringLiteral("messages"), snapshot()}};
    }

    if (lower == QLatin1String("remove") || lower == QLatin1String("dismiss")) {
        if (id.trimmed().isEmpty()) {
            return err(QStringLiteral("panmessage remove requires an id"));
        }
        bool removed = false;
        QMetaObject::invokeMethod(spectrum, "automationRemoveOverlayMessage",
                                  Qt::DirectConnection,
                                  Q_RETURN_ARG(bool, removed),
                                  Q_ARG(QString, id));
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("panmessage"), QStringLiteral("remove")},
                           {QStringLiteral("target"), target},
                           {QStringLiteral("id"), id},
                           {QStringLiteral("removed"), removed},
                           {QStringLiteral("messages"), snapshot()}};
    }

    if (lower == QLatin1String("add") || lower == QLatin1String("upsert")) {
        if (id.trimmed().isEmpty()) {
            return err(QStringLiteral("panmessage add requires an id"));
        }
        if (title.trimmed().isEmpty() && detail.trimmed().isEmpty()) {
            return err(QStringLiteral("panmessage add requires title or detail"));
        }
        const QString toneLower = tone.trimmed().toLower();
        if (!toneLower.isEmpty()
            && toneLower != QLatin1String("info")
            && toneLower != QLatin1String("warning")) {
            // Reject unknown tones instead of silently mapping them to Info
            // while echoing the bogus value back as honored — a `tone=danger`
            // test would otherwise pass while exercising Info styling. (#3999 review)
            return err(QStringLiteral("panmessage tone must be 'info' or 'warning' (got '")
                       + tone.trimmed() + QStringLiteral("')"));
        }
        bool accepted = false;
        QMetaObject::invokeMethod(spectrum, "automationUpsertOverlayMessage",
                                  Qt::DirectConnection,
                                  Q_RETURN_ARG(bool, accepted),
                                  Q_ARG(QString, id),
                                  Q_ARG(QString, title),
                                  Q_ARG(QString, detail),
                                  Q_ARG(int, timeoutMs),
                                  Q_ARG(QString, tone));
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("panmessage"), QStringLiteral("add")},
                           {QStringLiteral("target"), target},
                           {QStringLiteral("id"), id},
                           {QStringLiteral("timeoutMs"), timeoutMs},
                           {QStringLiteral("tone"), tone.trimmed().isEmpty()
                                ? QStringLiteral("info")
                                : tone.trimmed().toLower()},
                           {QStringLiteral("accepted"), accepted},
                           {QStringLiteral("messages"), snapshot()}};
    }

    return err(QStringLiteral("unknown panmessage action: ") + action
               + QStringLiteral(" (add|remove|clear|list)"));
}

QJsonObject AutomationServer::doDss(const QString& action,
                                    const QString& target,
                                    const QString& value) const
{
    const QString lower = action.trimmed().toLower();
    QStringList args = value.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    QString panTarget = target;

    const auto isStreamToken = [](const QString& text) {
        const QString s = text.trimmed().toLower();
        return s == QLatin1String("native")
            || s == QLatin1String("flex")
            || s == QLatin1String("kiwi")
            || s == QLatin1String("kiwisdr");
    };

    bool targetIsInt = false;
    if (!target.isEmpty()) {
        (void)target.toInt(&targetIsInt);
    }
    if (targetIsInt && lower == QLatin1String("inject")
        && (args.size() == 2
            || (args.size() == 3 && isStreamToken(args.value(2)))
            || (args.size() == 5 && isStreamToken(args.value(2))))) {
        args.prepend(target);
        panTarget.clear();
    } else if (targetIsInt
               && (lower == QLatin1String("scrollback")
                   || lower == QLatin1String("pause"))
               && args.isEmpty()) {
        args.prepend(target);
        panTarget.clear();
    }

    bool okIndex = false;
    int panIndex = panTarget.isEmpty() ? 0 : panTarget.toInt(&okIndex);
    if (!panTarget.isEmpty() && !okIndex) {
        args.prepend(panTarget);
        panIndex = 0;
    }

    QJsonArray available;
    QWidget* spectrum = panSpectrumWidgetForIndex(panIndex, &available);
    if (!spectrum) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("no pan with index ") + QString::number(panIndex)},
            {QStringLiteral("available"), available},
        };
    }

    const auto parseStream = [](const QString& text, bool* ok) {
        const QString s = text.trimmed().toLower();
        if (s.isEmpty() || s == QLatin1String("native")
            || s == QLatin1String("flex")) {
            *ok = true;
            return false;
        }
        if (s == QLatin1String("kiwi") || s == QLatin1String("kiwisdr")) {
            *ok = true;
            return true;
        }
        *ok = false;
        return false;
    };

    QVariantMap out;
    if (lower == QLatin1String("snapshot") || lower == QLatin1String("status")) {
        if (!QMetaObject::invokeMethod(spectrum, "automationDssSnapshot",
                                       Qt::DirectConnection,
                                       Q_RETURN_ARG(QVariantMap, out))) {
            return err(QStringLiteral("target pan does not expose automationDssSnapshot"));
        }
    } else if (lower == QLatin1String("reset") || lower == QLatin1String("clear")) {
        bool okStream = false;
        const bool kiwiStream = parseStream(args.value(0), &okStream);
        if (!okStream) {
            return err(QStringLiteral("dss reset stream must be native|kiwi"));
        }
        if (!QMetaObject::invokeMethod(spectrum, "automationDssReset",
                                       Qt::DirectConnection,
                                       Q_RETURN_ARG(QVariantMap, out),
                                       Q_ARG(bool, kiwiStream))) {
            return err(QStringLiteral("target pan does not expose automationDssReset"));
        }
    } else if (lower == QLatin1String("inject")) {
        if (args.size() < 3) {
            return err(QStringLiteral(
                "dss inject requires [pan] <count> <firstPeakBin> <stepBin> "
                "[native|kiwi [rowLowMhz rowHighMhz]]"));
        }
        if (args.size() == 5 || args.size() > 6) {
            return err(QStringLiteral(
                "dss inject frame override requires stream plus rowLowMhz rowHighMhz"));
        }
        bool okCount = false;
        bool okPeak = false;
        bool okStep = false;
        const int count = args.value(0).toInt(&okCount);
        const int firstPeakBin = args.value(1).toInt(&okPeak);
        const int stepBin = args.value(2).toInt(&okStep);
        if (!okCount || !okPeak || !okStep) {
            return err(QStringLiteral("dss inject count/firstPeakBin/stepBin must be integers"));
        }
        bool okStream = false;
        const bool kiwiStream = parseStream(args.value(3), &okStream);
        if (!okStream) {
            return err(QStringLiteral("dss inject stream must be native|kiwi"));
        }
        double rowLowMhz = -1.0;
        double rowHighMhz = -1.0;
        if (args.size() == 6) {
            if (!kiwiStream) {
                return err(QStringLiteral("dss inject frame override is only valid for kiwi"));
            }
            bool okLow = false;
            bool okHigh = false;
            rowLowMhz = args.value(4).toDouble(&okLow);
            rowHighMhz = args.value(5).toDouble(&okHigh);
            if (!okLow || !okHigh || rowHighMhz <= rowLowMhz) {
                return err(QStringLiteral(
                    "dss inject rowLowMhz/rowHighMhz must be ascending numbers"));
            }
        }
        if (!QMetaObject::invokeMethod(spectrum, "automationDssInjectRows",
                                       Qt::DirectConnection,
                                       Q_RETURN_ARG(QVariantMap, out),
                                       Q_ARG(int, count),
                                       Q_ARG(int, firstPeakBin),
                                       Q_ARG(int, stepBin),
                                       Q_ARG(bool, kiwiStream),
                                       Q_ARG(double, rowLowMhz),
                                       Q_ARG(double, rowHighMhz))) {
            return err(QStringLiteral("target pan does not expose automationDssInjectRows"));
        }
    } else if (lower == QLatin1String("scrollback")
               || lower == QLatin1String("pause")) {
        bool okOffset = false;
        const int offsetRows = args.value(0).toInt(&okOffset);
        if (!okOffset) {
            return err(QStringLiteral("dss scrollback requires an offset row count"));
        }
        if (!QMetaObject::invokeMethod(spectrum, "automationDssSetScrollback",
                                       Qt::DirectConnection,
                                       Q_RETURN_ARG(QVariantMap, out),
                                       Q_ARG(bool, false),
                                       Q_ARG(int, offsetRows))) {
            return err(QStringLiteral("target pan does not expose automationDssSetScrollback"));
        }
    } else if (lower == QLatin1String("live")) {
        if (!QMetaObject::invokeMethod(spectrum, "automationDssSetScrollback",
                                       Qt::DirectConnection,
                                       Q_RETURN_ARG(QVariantMap, out),
                                       Q_ARG(bool, true),
                                       Q_ARG(int, 0))) {
            return err(QStringLiteral("target pan does not expose automationDssSetScrollback"));
        }
    } else {
        return err(QStringLiteral("unknown dss action: ") + action);
    }

    QJsonObject response = QJsonObject::fromVariantMap(out);
    response[QStringLiteral("cmd")] = QStringLiteral("dss");
    response[QStringLiteral("action")] = action;
    response[QStringLiteral("panIndex")] = panIndex;
    return response;
}

// `tci start [port|sdc [port]] | status | stop [abrupt]`: in-process TCI client
// simulator (#3305/#4009/#3913); `send`, `trace` and `routes` are diagnostics.
#ifdef HAVE_WEBSOCKETS
void AutomationServer::sendTciSimText(TciSimClient* sim, const QString& text)
{
    if (!sim || !sim->socket) {
        return;
    }
    m_tciTrace.append(QStringLiteral("client->server"), sim->id, text);
    sim->socket->sendTextMessage(text);
}

AutomationServer::TciSimClient* AutomationServer::tciSimById(const QString& id) const
{
    for (TciSimClient* sim : m_tciSims) {
        if (sim && sim->id == id) {
            return sim;
        }
    }
    return nullptr;
}

QJsonObject AutomationServer::tciSimStatus(const TciSimClient* sim) const
{
    if (!sim) {
        return QJsonObject{{QStringLiteral("running"), false}};
    }
    QJsonObject o{
        {QStringLiteral("id"), sim->id},
        {QStringLiteral("running"), sim->socket != nullptr},
        {QStringLiteral("profile"), sim->profile},
        {QStringLiteral("receiver"), sim->receiver},
        {QStringLiteral("connected"),
            sim->socket && sim->socket->state() == QAbstractSocket::ConnectedState},
        {QStringLiteral("ready"), sim->ready},
        {QStringLiteral("audioStarted"), sim->audioStarted},
        {QStringLiteral("iqStarted"), sim->iqStarted},
        {QStringLiteral("binaryFrames"), sim->binaryFrames},
        {QStringLiteral("iqFrames"), sim->iqFrames},
        {QStringLiteral("binaryBytes"), sim->binaryBytes},
        {QStringLiteral("textMessages"), sim->textMsgs},
        {QStringLiteral("msSinceLastFrame"),
            (sim->lastFrameMs >= 0 && sim->timer.isValid())
                ? sim->timer.elapsed() - sim->lastFrameMs : -1},
    };
    if (!sim->closeReason.isEmpty()) {
        o[QStringLiteral("closeReason")] = sim->closeReason;
    }
    return o;
}

void AutomationServer::tciSimTeardown(TciSimClient* sim, bool abrupt)
{
    if (!sim) {
        return;
    }
    // Null the socket BEFORE abort()/close(). abort() emits
    // QWebSocket::disconnected synchronously (same-thread direct delivery),
    // re-entering the disconnected lambda; if the socket were still set there
    // it would deleteLater()+null it and the deleteLater() below would fire on
    // a dangling pointer. Nulling first makes the lambda's guard fail so it
    // no-ops and teardown is owned here (#4017).
    QWebSocket* socket = sim->socket;
    const bool wasAudioStarted = sim->audioStarted;
    const bool wasIqStarted = sim->iqStarted;
    sim->socket = nullptr;
    sim->ready = false;
    sim->audioStarted = false;
    sim->iqStarted = false;
    if (!socket) {
        return;
    }
    if (abrupt) {
        socket->abort();
    } else {
        if (wasAudioStarted) {
            const QString stop
                = QStringLiteral("audio_stop:%1;").arg(sim->receiver);
            m_tciTrace.append(QStringLiteral("client->server"), sim->id, stop);
            socket->sendTextMessage(stop);
        }
        if (wasIqStarted) {
            const QString stop = QStringLiteral("iq_stop:%1;").arg(sim->receiver);
            m_tciTrace.append(QStringLiteral("client->server"), sim->id, stop);
            socket->sendTextMessage(stop);
        }
        socket->close();
    }
    // Sever the socket's signals before handing it to deleteLater(). Every one
    // of its lambdas captures `sim` by pointer, and the caller deletes `sim` as
    // soon as this returns while the socket itself lives until the event loop
    // reaps it — so any late disconnected/textMessageReceived would run against
    // freed memory. In practice DeferredDelete wins that race and it does not
    // fire, but the safety would be Qt's event ordering rather than anything
    // stated here. Make it structural instead.
    QObject::disconnect(socket, nullptr, this, nullptr);
    socket->deleteLater();
}

void AutomationServer::clearTciMonitor()
{
    if (const auto trace = m_activeTciMonitor.lock()) {
        trace->stop();
        trace->clear();
    }
    m_activeTciMonitor.reset();
}

namespace {

QJsonObject handleTciTrace(TciTextTrace& trace, const QString& kind,
                           const QString& action, const QString& arg)
{
    if (action.isEmpty() || action == QLatin1String("status")) {
        bool ok = false;
        const int limit = arg.toInt(&ok);
        return trace.snapshot(ok ? limit : 100);
    }
    if (action == QLatin1String("start")) {
        trace.start();
        return trace.snapshot();
    }
    if (action == QLatin1String("stop")) {
        trace.stop();
        return trace.snapshot();
    }
    if (action == QLatin1String("clear")) {
        trace.clear();
        return trace.snapshot();
    }
    if (action == QLatin1String("export")) {
        if (arg.isEmpty()) {
            return err(QStringLiteral("tci %1 export requires a path").arg(kind));
        }
        QSaveFile file(arg);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return err(QStringLiteral("cannot open %1 path: ").arg(kind) + file.errorString());
        }
#ifdef Q_OS_UNIX
        if (kind == QLatin1String("monitor")
            && !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
            return err(QStringLiteral("cannot restrict monitor export permissions"));
        }
#endif
        const QByteArray payload = QJsonDocument(trace.snapshot(TciTextTrace::kMaxEntries))
                                      .toJson(QJsonDocument::Indented);
        if (file.write(payload) != payload.size() || !file.commit()) {
            return err(QStringLiteral("cannot write %1 path: ").arg(kind) + file.errorString());
        }
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("action"), kind + QStringLiteral("-export")},
            {QStringLiteral("path"), QFileInfo(arg).absoluteFilePath()},
            {QStringLiteral("bytes"), payload.size()},
        };
    }
    return err(QStringLiteral("tci %1 requires start|stop|clear|status [limit]|export <path>").arg(kind));
}

} // namespace
#endif

QJsonObject AutomationServer::doTci(const QString& action, const QString& value)
{
    const QString normalizedAction = action.trimmed().toLower();
    if (normalizedAction == QLatin1String("routes")) {
        if (!m_tciRouteSnapshotHandler) {
            return err(QStringLiteral("TCI route snapshot unavailable"));
        }
        return m_tciRouteSnapshotHandler();
    }

#ifndef HAVE_WEBSOCKETS
    Q_UNUSED(value);
    return err(QStringLiteral("TCI is not built into this binary (HAVE_WEBSOCKETS off)"));
#else
    // `@id` selects one simulated client. Absent, single-client commands act on
    // the only running client (or the default id), which keeps every existing
    // single-sim invocation working unchanged. TCI commands never begin with
    // '@', so the prefix cannot collide with a payload.
    const auto takeSimId = [this](QString& rest) -> QString {
        const QString trimmed = rest.trimmed();
        if (trimmed.startsWith(QLatin1Char('@'))) {
            const QString id = trimmed.section(QLatin1Char(' '), 0, 0).mid(1);
            rest = trimmed.section(QLatin1Char(' '), 1).trimmed();
            return id;
        }
        rest = trimmed;
        if (m_tciSims.size() == 1 && m_tciSims.first()) {
            return m_tciSims.first()->id;
        }
        return QString::fromLatin1(kTciSimDefaultId);
    };

    const auto statusAll = [this]() {
        QJsonArray clients;
        for (const TciSimClient* sim : m_tciSims) {
            clients.append(tciSimStatus(sim));
        }
        QJsonObject o{
            {QStringLiteral("ok"), true},
            {QStringLiteral("running"), !m_tciSims.isEmpty()},
            {QStringLiteral("clientCount"), clients.size()},
            {QStringLiteral("clients"), clients},
        };
        // Single-client shape stays flat so existing assertions keep reading
        // `connected`/`audioStarted`/`iqFrames` off the top-level object.
        if (m_tciSims.size() == 1 && m_tciSims.first()) {
            const QJsonObject one = tciSimStatus(m_tciSims.first());
            for (auto it = one.begin(); it != one.end(); ++it) {
                o[it.key()] = it.value();
            }
            o[QStringLiteral("ok")] = true;
        }
        return o;
    };

    if (normalizedAction == QLatin1String("status")) {
        QString rest = value;
        const QString trimmed = rest.trimmed();
        if (trimmed.startsWith(QLatin1Char('@'))) {
            const QString id = takeSimId(rest);
            TciSimClient* sim = tciSimById(id);
            if (!sim) {
                return err(QStringLiteral("no TCI simulator '%1'").arg(id));
            }
            QJsonObject o = tciSimStatus(sim);
            o[QStringLiteral("ok")] = true;
            return o;
        }
        return statusAll();
    }

    if (normalizedAction == QLatin1String("send")) {
        QString command = value;
        const QString simId = takeSimId(command);
        // Before the simulator lookup: a refused SET is refused whether or not
        // a simulator is connected. Drive is bounded by the ceiling, not by TX
        // permission; the payload is sent as written, so a SET above the armed
        // ceiling is refused rather than rewritten (#5851).
        if (m_txMaxPower >= 0) {
            if (const QString set = tciDriveSetAboveCeiling(command, m_txMaxPower);
                !set.isEmpty()) {
                qCWarning(lcAutomation).noquote()
                    << "BLOCKED tci send" << set << "— power ceiling" << m_txMaxPower;
                const bool tune = set.trimmed().toLower().startsWith(QLatin1String("tune_drive"));
                return err(txCeilingBlockedError(
                    QStringLiteral("tci send ") + set, m_txMaxPower,
                    tune ? QStringLiteral("`transmit tunepower <n>`, which clamps")
                         : QStringLiteral("`transmit rfpower <n>`, which clamps")));
            }
        }
        TciSimClient* sim = tciSimById(simId);
        if (!sim || !sim->socket
            || sim->socket->state() != QAbstractSocket::ConnectedState) {
            return err(QStringLiteral("TCI simulator '%1' is not connected")
                           .arg(simId));
        }
        command = command.trimmed();
        if (command.isEmpty()) {
            return err(QStringLiteral("tci send requires a command"));
        }
        if (command.size() > 4096 || command.contains(QLatin1Char('\n'))
            || command.contains(QLatin1Char('\r'))) {
            return err(QStringLiteral("tci send command is invalid or too long"));
        }
        if (!command.endsWith(QLatin1Char(';'))) {
            command += QLatin1Char(';');
        }
        sendTciSimText(sim, command);
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("action"), QStringLiteral("send")},
            {QStringLiteral("client"), sim->id},
            {QStringLiteral("command"), command},
            {QStringLiteral("traceSeq"), m_tciTrace.lastSequence()},
        };
    }

    if (normalizedAction == QLatin1String("trace") || normalizedAction == QLatin1String("monitor")) {
        const QString trimmed = value.trimmed();
        static const QRegularExpression separator(QStringLiteral("\\s"));
        const qsizetype split = trimmed.indexOf(separator);
        const QString captureAction = trimmed.left(split).toLower();
        const QString arg = split < 0 ? QString() : trimmed.mid(split).trimmed();
        if (normalizedAction == QLatin1String("trace")) {
            return handleTciTrace(m_tciTrace, normalizedAction, captureAction, arg);
        }
        const bool start = captureAction == QLatin1String("start");
        auto monitor = m_activeTciMonitor.lock();
        if (start || !monitor) {
            monitor = m_tciMonitorProvider ? m_tciMonitorProvider() : nullptr;
        }
        if (!monitor) {
            return err(QStringLiteral("TCI server monitor unavailable"));
        }
        if (start) {
            clearTciMonitor();
            m_activeTciMonitor = monitor;
        }
        return handleTciTrace(*monitor, normalizedAction, captureAction, arg);
    }

    if (normalizedAction == QLatin1String("start")) {
        // `tci start [sdc] [port] [@id] [rx=<n>]` — every token optional and
        // order-independent apart from the historical `[sdc] [port]` prefix, so
        // the pre-#4547 spellings still parse exactly as before.
        QString id;
        int receiver = 0;
        bool sdcProfile = false;
        QString portText;
        const QStringList options = value.simplified().split(
            QLatin1Char(' '), Qt::SkipEmptyParts);
        for (const QString& opt : options) {
            if (opt.compare(QLatin1String("sdc"), Qt::CaseInsensitive) == 0) {
                sdcProfile = true;
            } else if (opt.startsWith(QLatin1Char('@'))) {
                id = opt.mid(1);
            } else if (opt.startsWith(QLatin1String("rx="), Qt::CaseInsensitive)) {
                bool okRx = false;
                const int parsed = opt.mid(3).toInt(&okRx);
                if (!okRx || parsed < 0) {
                    return err(QStringLiteral("tci start rx= must be >= 0"));
                }
                receiver = parsed;
            } else if (portText.isEmpty()) {
                portText = opt;
            }
        }
        if (id.isEmpty()) {
            id = QString::fromLatin1(kTciSimDefaultId);
        }
        if (id.size() > 32 || !std::all_of(id.cbegin(), id.cend(), [](QChar c) {
                return c.isLetterOrNumber() || c == QLatin1Char('-')
                    || c == QLatin1Char('_');
            })) {
            return err(QStringLiteral("tci start @id must be 1-32 alphanumerics"));
        }
        if (TciSimClient* existing = tciSimById(id)) {
            if (existing->socket) {
                return err(QStringLiteral(
                    "tci sim '%1' already running — `tci stop @%1` first").arg(id));
            }
            // A server-side close already reaped the socket in the disconnected
            // lambda below, leaving a dead slot behind. Recycle it rather than
            // refusing the restart — refusing is exactly the failure #4017
            // fixed, and matching on the id alone reintroduced it once the sims
            // became a list instead of a single nulled member.
            m_tciSims.removeOne(existing);
            delete existing;
        }
        bool okPort = false;
        int port = portText.toInt(&okPort);
        if (!okPort || port <= 0)
            port = AppSettings::instance().value("TciPort", "50001").toInt();

        auto* sim = new TciSimClient;
        sim->id = id;
        sim->profile = sdcProfile ? QStringLiteral("sdc") : QStringLiteral("wsjtx");
        sim->receiver = receiver;
        sim->timer.start();
        sim->socket = new QWebSocket(
            QStringLiteral("aether-automation-tci-sim-%1").arg(id),
            QWebSocketProtocol::VersionLatest, this);
        m_tciSims.append(sim);

        connect(sim->socket, &QWebSocket::textMessageReceived,
                this, [this, sim](const QString& msg) {
            ++sim->textMsgs;
            m_tciTrace.append(QStringLiteral("server->client"), sim->id, msg);
            if (sim->ready) return;
            const QStringList cmds = msg.split(QLatin1Char(';'));
            for (const QString& c : cmds) {
                if (c.trimmed() == QLatin1String("ready")) {
                    sim->ready = true;
                    // The declared receiver is what binds this client to a
                    // slice (#4547) — it is the whole point of running two.
                    if (sim->profile == QLatin1String("sdc")) {
                        sendTciSimText(sim, QStringLiteral("iq_samplerate:96000;"));
                        sendTciSimText(sim, QStringLiteral("audio_samplerate:24000;"));
                        sendTciSimText(sim,
                            QStringLiteral("iq_start:%1;").arg(sim->receiver));
                        sim->iqStarted = true;
                        qCInfo(lcAutomation)
                            << "tci sim" << sim->id
                            << ": ready received — SDC IQ negotiation sent, receiver"
                            << sim->receiver;
                    } else {
                        sendTciSimText(sim, QStringLiteral("audio_samplerate:48000;"));
                        sendTciSimText(sim,
                            QStringLiteral("audio_start:%1;").arg(sim->receiver));
                        sim->audioStarted = true;
                        qCInfo(lcAutomation)
                            << "tci sim" << sim->id
                            << ": ready received — WSJT-X audio_start sent, receiver"
                            << sim->receiver;
                    }
                    break;
                }
            }
        });
        connect(sim->socket, &QWebSocket::binaryMessageReceived,
                this, [sim](const QByteArray& b) {
            ++sim->binaryFrames;
            sim->binaryBytes += b.size();
            sim->lastFrameMs = sim->timer.elapsed();
            constexpr int kTciTypeOffset = 6 * static_cast<int>(sizeof(quint32));
            if (b.size() >= kTciTypeOffset + static_cast<int>(sizeof(quint32))) {
                quint32 type = 0;
                std::memcpy(&type, b.constData() + kTciTypeOffset, sizeof(type));
                if (type == 0) {
                    ++sim->iqFrames;
                }
            }
        });
        connect(sim->socket, &QWebSocket::disconnected, this, [this, sim]() {
            if (sim->closeReason.isEmpty())
                sim->closeReason = QStringLiteral("server closed");
            // Reap so `tci status` reports running=false and a later start is
            // not rejected as "already running" after a server/radio-side close
            // (PR #4017 review item 5). tciSimTeardown() nulls the socket before
            // its own close lands — only reap here when the disconnect came from
            // the socket still tracked.
            if (auto* sock = qobject_cast<QWebSocket*>(sender());
                    sock && sock == sim->socket) {
                sim->socket->deleteLater();
                sim->socket = nullptr;
                sim->ready = false;
                sim->audioStarted = false;
                sim->iqStarted = false;
                qCInfo(lcAutomation) << "tci sim" << sim->id
                                     << ": torn down after server-side close"
                                     << sim->closeReason;
            }
        });
        sim->socket->open(QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(port)));
        qCInfo(lcAutomation) << "tci sim" << id << ": connecting to ws://127.0.0.1:"
                             << port << "receiver" << receiver;
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("action"), QStringLiteral("start")},
                           {QStringLiteral("client"), id},
                           {QStringLiteral("profile"), sim->profile},
                           {QStringLiteral("receiver"), receiver},
                           {QStringLiteral("port"), port}};
    }

    if (normalizedAction == QLatin1String("stop")) {
        QString rest = value;
        const QString trimmed = rest.trimmed();
        const bool stopAll
            = trimmed.startsWith(QLatin1String("all"), Qt::CaseInsensitive);
        if (stopAll) {
            rest = trimmed.section(QLatin1Char(' '), 1).trimmed();
        }
        const QString simId = stopAll ? QString() : takeSimId(rest);
        const bool abrupt = rest.trimmed().compare(QLatin1String("abrupt"),
                                                   Qt::CaseInsensitive) == 0;
        if (m_tciSims.isEmpty()) {
            return err(QStringLiteral("tci sim is not running"));
        }

        QJsonArray stopped;
        const QList<TciSimClient*> targets = stopAll
            ? m_tciSims
            : QList<TciSimClient*>{ tciSimById(simId) };
        if (!stopAll && !targets.first()) {
            return err(QStringLiteral("no TCI simulator '%1'").arg(simId));
        }
        for (TciSimClient* sim : targets) {
            if (!sim) continue;
            sim->closeReason = abrupt ? QStringLiteral("client abort (abrupt)")
                                      : QStringLiteral("client stop");
            QJsonObject one = tciSimStatus(sim);
            tciSimTeardown(sim, abrupt);
            stopped.append(one);
            m_tciSims.removeOne(sim);
            delete sim;
            qCInfo(lcAutomation) << "tci sim: stopped"
                                 << (abrupt ? "(abrupt)" : "(graceful)");
        }
        QJsonObject o{
            {QStringLiteral("ok"), true},
            {QStringLiteral("action"), QStringLiteral("stop")},
            {QStringLiteral("abrupt"), abrupt},
            {QStringLiteral("stopped"), stopped},
            {QStringLiteral("running"), !m_tciSims.isEmpty()},
        };
        // Keep the single-client flat shape for existing callers.
        if (stopped.size() == 1) {
            const QJsonObject one = stopped.first().toObject();
            for (auto it = one.begin(); it != one.end(); ++it) {
                if (!o.contains(it.key())) o[it.key()] = it.value();
            }
        }
        return o;
    }

    return err(QStringLiteral(
        "tci requires start|status|stop|send|trace|monitor|routes"));
#endif
}

QJsonObject AutomationServer::doModemAutomation(const QString& verb,
                                                const QString& action,
                                                const QString& value)
{
    if (!m_modemAutomationHandler) {
        // No GUI registered the hook (engine-only build, or the main window has
        // gone away). Fail closed and say so, rather than reporting success for
        // work that never happened.
        return err(QStringLiteral("AetherModem automation is unavailable "
                                  "(no main window registered the hook)"));
    }

    // `link connect` transmits a SABM, `link disconnect` a DISC, and `link pms
    // on` puts the mailbox on the air answering callers and beaconing — all of
    // them key the transmitter. The Terminal's Send button is already
    // markTxKeying()-tagged so invoke() refuses it without the env var (#3646);
    // reaching the same TX path through a verb must not be a hole around that
    // rail. Note this is NOT isReadOnlyRequest()'s job — that is the
    // observe-only gate, which only applies when m_readOnly is set. Turning the
    // mailbox OFF never keys, so it stays ungated.
    const QString normalizedAction = action.trimmed().toLower();
    const QString normalizedValue = value.trimmed();
    const QString valueLower = normalizedValue.toLower();
    const bool keysTransmitter =
        (verb == QLatin1String("link")
         && (normalizedAction == QLatin1String("connect")
             || normalizedAction == QLatin1String("disconnect")
             || (normalizedAction == QLatin1String("pms")
                 && valueLower == QLatin1String("on"))))
        || (verb == QLatin1String("modem")
            && normalizedAction == QLatin1String("digi")
            && (valueLower == QLatin1String("on")
                || valueLower == QLatin1String("enable")
                || valueLower == QLatin1String("beacon")));
    if (keysTransmitter && !m_txAllowed) {
        const QString what = (verb == QLatin1String("modem")
                              && normalizedAction == QLatin1String("digi"))
            ? QStringLiteral("modem digi %1").arg(valueLower)
            : QStringLiteral("link %1").arg(normalizedAction);
        return err(QStringLiteral("'%1' keys the transmitter — set "
                                  "AETHER_AUTOMATION_ALLOW_TX=1 to allow")
                       .arg(what));
    }
    const std::shared_ptr<TxController> controller = txController();
    const TxController::Input input = controller
        ? controller->captureProgram(TxController::Activity::Mox) : TxController::Input{};
    return m_modemAutomationHandler(verb, normalizedAction, normalizedValue, controller, input);
}

// Radio-side display-stream leak detector (#3856); `get pans` can't show leaks.
//   `streams`       - VITA-49 streams still arriving for ids we no longer own (#268)
//   `streams radio` - the radio's display objects classified ours/foreign/orphan,
//                     plus waterfalls whose pan is gone (#3843)
//   `streams reset` - re-baseline the orphan tally
QJsonObject AutomationServer::doStreams(const QString& action)
{
    if (!m_radioModel)
        return err(QStringLiteral("no radio model available"));

    const auto hex = [](quint32 id) {
        return QStringLiteral("0x") + QString::number(id, 16);
    };
    const auto ownStr = [](DisplayInventory::Ownership o) {
        switch (o) {
        case DisplayInventory::Ownership::Ours:    return QStringLiteral("ours");
        case DisplayInventory::Ownership::Foreign: return QStringLiteral("foreign");
        default:                                   return QStringLiteral("orphan");
        }
    };

    // Layer B — radio-authoritative display-object inventory.
    if (action.compare(QLatin1String("radio"), Qt::CaseInsensitive) == 0
        || action.compare(QLatin1String("inventory"), Qt::CaseInsensitive) == 0) {
        const DisplayInventory::Report rep = m_radioModel->displayInventoryReport();
        QJsonArray pans;
        for (const auto& p : rep.pans)
            pans.append(QJsonObject{{QStringLiteral("panId"), p.id},
                                    {QStringLiteral("clientHandle"), hex(p.clientHandle)},
                                    {QStringLiteral("ownership"), ownStr(p.ownership)}});
        QJsonArray wfs;
        for (const auto& w : rep.waterfalls) {
            QJsonObject o{{QStringLiteral("waterfallId"), w.id},
                          {QStringLiteral("clientHandle"), hex(w.clientHandle)},
                          {QStringLiteral("ownership"), ownStr(w.ownership)},
                          {QStringLiteral("parentMissing"), w.parentMissing}};
            if (!w.parentPanId.isEmpty())
                o[QStringLiteral("parentPanId")] = w.parentPanId;
            wfs.append(o);
        }
        QJsonArray leaked;
        for (const auto& id : rep.leakedWaterfalls) leaked.append(id);
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("scope"), QStringLiteral("radio")},
            {QStringLiteral("pans"), pans},
            {QStringLiteral("waterfalls"), wfs},
            {QStringLiteral("radioPanCount"), rep.pans.size()},
            {QStringLiteral("radioWaterfallCount"), rep.waterfalls.size()},
            {QStringLiteral("orphanPanCount"), rep.orphanPanCount},
            {QStringLiteral("orphanWaterfallCount"), rep.orphanWfCount},
            {QStringLiteral("foreignPanCount"), rep.foreignPanCount},
            {QStringLiteral("foreignWaterfallCount"), rep.foreignWfCount},
            {QStringLiteral("leakedWaterfalls"), leaked},
            {QStringLiteral("leakCount"), leaked.size()},
        };
    }

    // `streams resync` — force the radio to re-dump its authoritative display
    // set, then re-poll `streams radio` after a moment. Closes the gap where a
    // waterfall lingers as a radio resource but no longer emits UDP (Layer A
    // can't see it) and the client already purged its view (Layer B looked
    // clean). The re-dump is async, so this just triggers and the driver reads
    // the refreshed inventory on the next `streams radio`.
    if (action.compare(QLatin1String("resync"), Qt::CaseInsensitive) == 0
        || action.compare(QLatin1String("refresh"), Qt::CaseInsensitive) == 0) {
        const bool sent = m_radioModel->resyncDisplayInventory();
        if (!sent)
            return err(QStringLiteral("not connected — cannot resync display inventory"));
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("scope"), QStringLiteral("radio")},
            {QStringLiteral("resync"), QStringLiteral("requested")},
            {QStringLiteral("hint"),
             QStringLiteral("re-poll 'streams radio' after ~500ms for the refreshed set")},
        };
    }

    // Layer A — VITA-49 UDP-orphan detector (needs the stream receiver).
    const auto snapshot = m_radioModel->receiveStreamDiagnostics();
    if (!snapshot) {
        return err(QStringLiteral("no panadapter stream available"));
    }

    if (action.compare(QLatin1String("reset"), Qt::CaseInsensitive) == 0) {
        m_radioModel->resetReceiveOrphans();
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("streams"), QStringLiteral("reset")}};
    }
    if (!action.isEmpty())
        return err(QStringLiteral("unknown streams action: ") + action
                   + QStringLiteral(" (use '' for UDP-orphan, 'radio' for inventory,"
                                    " 'resync' to force a re-dump, or 'reset')"));

    QJsonArray panReg;
    for (quint32 id : snapshot->registered.pans) panReg.append(hex(id));
    QJsonArray wfReg;
    for (quint32 id : snapshot->registered.waterfalls) wfReg.append(hex(id));

    QJsonArray orphans;
    for (const auto& o : snapshot->orphans)
        orphans.append(QJsonObject{
            {QStringLiteral("streamId"), hex(o.streamId)},
            {QStringLiteral("kind"), o.waterfall ? QStringLiteral("waterfall")
                                                 : QStringLiteral("panadapter")},
            {QStringLiteral("packets"), static_cast<qint64>(o.packets)},
            {QStringLiteral("age_ms"), o.ageMs},
        });

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("scope"), QStringLiteral("udp")},
        {QStringLiteral("registeredPanStreams"), panReg},
        {QStringLiteral("registeredWfStreams"), wfReg},
        {QStringLiteral("orphanStreams"), orphans},
        {QStringLiteral("orphanCount"), orphans.size()},
    };
}

QJsonObject AutomationServer::memorySnapshot() const
{
    const ProcessMemorySnapshot processSnapshot = ProcessMemorySnapshot::capture();
    QJsonObject process = processSnapshot.toJson();
    QJsonObject subsystems;

    // Panadapter display buffers are explicitly accounted by SpectrumWidget's
    // existing render telemetry. GPU memory is a conservative lower-bound
    // estimate for one RGBA color surface per pan; QRhi/backend staging and
    // driver allocations remain in the deliberately-visible unattributed gap.
    QList<QObject*> panRoots;
    QJsonArray pans;
    quint64 panTrackedBytes = 0;
    quint64 panEstimatedGpuBytes = 0;
    int visiblePanCount = 0;
    QSet<QWidget*> seenPans;
    const QList<QWidget*> spectrumWidgets =
        findWidgetsByClass(QStringLiteral("SpectrumWidget"));
    for (QWidget* widget : spectrumWidgets) {
        if (!widget || seenPans.contains(widget)) {
            continue;
        }
        seenPans.insert(widget);
        panRoots.append(widget);

        QVariantMap variant;
        if (!QMetaObject::invokeMethod(widget, "panstatsSnapshot",
                                       Qt::DirectConnection,
                                       Q_RETURN_ARG(QVariantMap, variant),
                                       Q_ARG(bool, false))) {
            continue;
        }
        const QJsonObject pan = QJsonObject::fromVariantMap(variant);
        pans.append(pan);
        panTrackedBytes += static_cast<quint64>(
            variant.value(QStringLiteral("waterfallAllocatedBytes")).toDouble());
        panTrackedBytes += static_cast<quint64>(
            variant.value(QStringLiteral("dssAllocatedBytes")).toDouble());
        if (variant.value(QStringLiteral("visible")).toBool()) {
            ++visiblePanCount;
        }
        const double dpr = variant.value(QStringLiteral("dpr")).toDouble();
        const double width = variant.value(QStringLiteral("widthPx")).toDouble();
        const double height = variant.value(QStringLiteral("heightPx")).toDouble();
        if (dpr > 0.0 && width > 0.0 && height > 0.0) {
            panEstimatedGpuBytes += static_cast<quint64>(
                std::ceil(width * dpr) * std::ceil(height * dpr) * 4.0);
        }
    }
    const ObjectInventory panObjects = inventoryFor(panRoots);
    QJsonObject panDetails{
        {QStringLiteral("panCount"), pans.size()},
        {QStringLiteral("visiblePanCount"), visiblePanCount},
        {QStringLiteral("pans"), pans},
    };
    if (const auto snapshot = m_radioModel ? m_radioModel->receiveStreamDiagnostics() : std::nullopt) {
        panDetails[QStringLiteral("registeredPanStreams")] = snapshot->registered.pans.size();
        panDetails[QStringLiteral("registeredWaterfallStreams")] = snapshot->registered.waterfalls.size();
        panDetails[QStringLiteral("orphanStreamCount")] = snapshot->orphans.size();
        panDetails[QStringLiteral("kernelReceiveBufferBytes")] = snapshot->kernelReceiveBufferBytes;
    }
    subsystems[QStringLiteral("panadapter")] = QJsonObject{
        {QStringLiteral("trackedBytes"), static_cast<double>(panTrackedBytes)},
        {QStringLiteral("estimatedGpuBytes"),
         static_cast<double>(panEstimatedGpuBytes)},
        {QStringLiteral("objectCount"), panObjects.count},
        {QStringLiteral("classes"), inventoryClassesJson(panObjects)},
        {QStringLiteral("details"), panDetails},
    };

    QList<QObject*> audioRoots;
    QJsonArray audioEndpoints;
    quint64 audioTrackedBytes = 0;
    if (m_audioEngine) {
        audioRoots.append(m_audioEngine);
        audioEndpoints = m_audioEngine->audioEndpointDiagnostics();
        for (const QJsonValue& value : audioEndpoints) {
            const QJsonObject endpoint = value.toObject();
            const double capacity = endpoint.value(
                QStringLiteral("buffer_capacity_bytes")).toDouble(-1.0);
            audioTrackedBytes += static_cast<quint64>(capacity >= 0.0
                ? capacity
                : endpoint.value(QStringLiteral("buffer_bytes")).toDouble(0.0));
        }
    }
    const ObjectInventory audioObjects = audioRoots.isEmpty()
        ? ObjectInventory{} : inventoryForObjectThread(audioRoots.constFirst());
    subsystems[QStringLiteral("audio")] = QJsonObject{
        {QStringLiteral("trackedBytes"), static_cast<double>(audioTrackedBytes)},
        {QStringLiteral("objectCount"), audioObjects.count},
        {QStringLiteral("classes"), inventoryClassesJson(audioObjects)},
        {QStringLiteral("details"), QJsonObject{
            {QStringLiteral("endpoints"), audioEndpoints},
        }},
    };

    QList<QObject*> radioRoots;
    if (m_radioModel) {
        radioRoots.append(m_radioModel);
    }
    const ObjectInventory radioObjects = inventoryFor(radioRoots);
    subsystems[QStringLiteral("radioModels")] = QJsonObject{
        {QStringLiteral("trackedBytes"), 0.0},
        {QStringLiteral("objectCount"), radioObjects.count},
        {QStringLiteral("classes"), inventoryClassesJson(radioObjects)},
    };

    QList<QObject*> guiRoots;
    for (QWidget* widget : QApplication::topLevelWidgets()) {
        guiRoots.append(widget);
    }
    const ObjectInventory guiObjects = inventoryFor(guiRoots);
    subsystems[QStringLiteral("gui")] = QJsonObject{
        {QStringLiteral("trackedBytes"), 0.0},
        {QStringLiteral("objectCount"), guiObjects.count},
        {QStringLiteral("classes"), inventoryClassesJson(guiObjects)},
        {QStringLiteral("details"), QJsonObject{
            {QStringLiteral("topLevelWidgetCount"), guiRoots.size()},
        }},
    };

    quint64 automationTrackedBytes = m_memorySeries.estimatedStorageBytes();
    int logRingEvents = 0;
    {
        QMutexLocker lock(&m_logMutex);
        logRingEvents = static_cast<int>(m_logRing.size());
        automationTrackedBytes += static_cast<quint64>(m_logRing.size())
            * sizeof(LogEvent);
        for (const LogEvent& event : m_logRing) {
            automationTrackedBytes += static_cast<quint64>(
                event.wall.capacity() + event.cat.capacity() + event.msg.capacity())
                * sizeof(QChar);
        }
    }
    for (auto it = m_buffers.constBegin(); it != m_buffers.constEnd(); ++it) {
        automationTrackedBytes += static_cast<quint64>(it.value().capacity());
    }
    const ObjectInventory automationObjects =
        inventoryFor(QList<QObject*>{const_cast<AutomationServer*>(this)});
    subsystems[QStringLiteral("automation")] = QJsonObject{
        {QStringLiteral("trackedBytes"), static_cast<double>(automationTrackedBytes)},
        {QStringLiteral("objectCount"), automationObjects.count},
        {QStringLiteral("classes"), inventoryClassesJson(automationObjects)},
        {QStringLiteral("details"), QJsonObject{
            {QStringLiteral("logRingEvents"), logRingEvents},
            {QStringLiteral("clientBufferCount"), m_buffers.size()},
            {QStringLiteral("profilerStorageBytesEstimate"),
             static_cast<double>(m_memorySeries.estimatedStorageBytes())},
        }},
    };

    quint64 trackedBytes = 0;
    for (auto it = subsystems.constBegin(); it != subsystems.constEnd(); ++it) {
        trackedBytes += static_cast<quint64>(
            it.value().toObject().value(QStringLiteral("trackedBytes")).toDouble());
    }
    process[QStringLiteral("trackedSubsystemBytes")] = static_cast<double>(trackedBytes);
    process[QStringLiteral("unattributedResidentBytes")] = static_cast<double>(
        processSnapshot.residentBytes > trackedBytes
            ? processSnapshot.residentBytes - trackedBytes : 0);

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("schemaVersion"), 1},
        {QStringLiteral("timestampUtc"),
         QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {QStringLiteral("process"), process},
        {QStringLiteral("subsystems"), subsystems},
        {QStringLiteral("objectCountsOverlap"), true},
        {QStringLiteral("limitations"), QJsonArray{
            QStringLiteral("trackedBytes covers explicitly-sized buffers, not every allocation"),
            QStringLiteral("GUI includes panadapter objects, so subsystem object counts are scoped and non-additive"),
            QStringLiteral("estimatedGpuBytes is a lower-bound surface estimate and is excluded from resident attribution"),
            QStringLiteral("OS memory fields use platform-native accounting and are not byte-for-byte comparable across operating systems"),
            QStringLiteral("each snapshot walks the live object tree on the calling (GUI) thread; prefer intervals of a few seconds for long soaks so the profiler's own work does not perturb the numbers it reports"),
            QStringLiteral("report.classCountGrowth compares the first observed class census against the latest and spans the whole profiling session, even when older raw samples have aged out of the bounded ring (so its window can exceed report.durationMs)"),
        }},
    };
}

QJsonObject AutomationServer::recordMemorySample()
{
    if (!m_memoryClock.isValid()) {
        m_memoryClock.start();
    }
    const qint64 elapsedMs = m_memoryClock.elapsed();
    // memorySnapshot() is heavy (full object-tree walk + cross-thread audio
    // round-trips); build it once here and hand the same object back so callers
    // that also want to return it don't take a second snapshot.
    QJsonObject snapshot = memorySnapshot();
    m_memorySeries.addSnapshot(elapsedMs, snapshot);
    m_memoryLastSampleMs = elapsedMs;
    return snapshot;
}

QJsonObject AutomationServer::doMemoryProfile(const QString& action, const QString& value)
{
    const QString normalized = action.trimmed().toLower();
    if (normalized == QLatin1String("snapshot")) {
        QJsonObject snapshot = memorySnapshot();
        snapshot[QStringLiteral("action")] = QStringLiteral("snapshot");
        snapshot[QStringLiteral("running")] = m_memoryTimer && m_memoryTimer->isActive();
        return snapshot;
    }

    if (normalized == QLatin1String("start")) {
        const QStringList parts = value.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        int intervalMs = 5000;
        int maxSamples = 10000;
        if (!parts.isEmpty()) {
            bool ok = false;
            intervalMs = parts.constFirst().toInt(&ok);
            if (!ok || intervalMs < 250 || intervalMs > 3600000) {
                return err(QStringLiteral(
                    "memprofile start intervalMs must be 250..3600000"));
            }
        }
        if (parts.size() >= 2) {
            bool ok = false;
            maxSamples = parts.at(1).toInt(&ok);
            if (!ok || maxSamples < 2 || maxSamples > 10000) {
                return err(QStringLiteral(
                    "memprofile start maxSamples must be 2..10000"));
            }
        }
        if (parts.size() > 2) {
            return err(QStringLiteral(
                "memprofile start accepts only intervalMs and maxSamples"));
        }

        if (!m_memoryTimer) {
            m_memoryTimer = new QTimer(this);
            connect(m_memoryTimer, &QTimer::timeout,
                    this, &AutomationServer::recordMemorySample);
        }
        m_memoryTimer->stop();
        m_memorySeries.clear();
        m_memorySeries.setMaxSamples(maxSamples);
        m_memoryClock.restart();
        m_memoryLastSampleMs = -1;
        recordMemorySample();
        m_memoryTimer->start(intervalMs);
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("action"), QStringLiteral("start")},
            {QStringLiteral("running"), true},
            {QStringLiteral("intervalMs"), intervalMs},
            {QStringLiteral("maxSamples"), maxSamples},
            {QStringLiteral("report"), m_memorySeries.report(false)},
        };
    }

    if (normalized == QLatin1String("sample")) {
        if (!m_memoryClock.isValid()) {
            m_memorySeries.clear();
            m_memoryClock.start();
            m_memoryLastSampleMs = -1;
        }
        QJsonObject snapshot = recordMemorySample();
        snapshot[QStringLiteral("action")] = QStringLiteral("sample");
        snapshot[QStringLiteral("sampleCount")] = m_memorySeries.sampleCount();
        return snapshot;
    }

    if (normalized == QLatin1String("status")) {
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("action"), QStringLiteral("status")},
            {QStringLiteral("running"), m_memoryTimer && m_memoryTimer->isActive()},
            {QStringLiteral("intervalMs"), m_memoryTimer ? m_memoryTimer->interval() : 0},
            {QStringLiteral("report"), m_memorySeries.report(false)},
            {QStringLiteral("snapshot"), memorySnapshot()},
        };
    }

    if (normalized == QLatin1String("report")
        || normalized == QLatin1String("samples")) {
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("action"), normalized},
            {QStringLiteral("running"), m_memoryTimer && m_memoryTimer->isActive()},
            {QStringLiteral("report"),
             m_memorySeries.report(normalized == QLatin1String("samples"))},
        };
    }

    if (normalized == QLatin1String("stop")) {
        if (m_memoryTimer) {
            m_memoryTimer->stop();
        }
        // Take a final sample if enough time has passed, and reuse it for the
        // returned snapshot so `stop` never snapshots twice.
        QJsonObject finalSnapshot;
        bool haveSnapshot = false;
        if (m_memoryClock.isValid()
            && (m_memoryLastSampleMs < 0
                || m_memoryClock.elapsed() - m_memoryLastSampleMs >= 100)) {
            finalSnapshot = recordMemorySample();
            haveSnapshot = true;
        }
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("action"), QStringLiteral("stop")},
            {QStringLiteral("running"), false},
            {QStringLiteral("report"), m_memorySeries.report(false)},
            {QStringLiteral("snapshot"),
             haveSnapshot ? finalSnapshot : memorySnapshot()},
        };
    }

    if (normalized == QLatin1String("reset")) {
        if (m_memoryTimer) {
            m_memoryTimer->stop();
        }
        m_memorySeries.clear();
        m_memoryClock.invalidate();
        m_memoryLastSampleMs = -1;
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("action"), QStringLiteral("reset")},
            {QStringLiteral("running"), false},
        };
    }

    return err(QStringLiteral(
        "memprofile requires snapshot|start|sample|status|report|samples|stop|reset"));
}

QJsonObject AutomationServer::doAudioCapture(const QString& action,
                                             const QString& arg,
                                             const QString& path) const
{
    if (!m_audioEngine) {
        return err(QStringLiteral("no audio engine available"));
    }

    auto compactSnapshot = [this]() {
        QJsonObject snapshot =
            m_audioEngine->automationAudioCaptureSnapshot(false);
        snapshot[QStringLiteral("chunksOmitted")] =
            snapshot.value(QStringLiteral("chunkCount"));
        snapshot.remove(QStringLiteral("chunks"));
        // Without this, chunksOmitted == chunkCount reads as "the capture was
        // lost" when the audio is intact and simply needs somewhere to go.
        snapshot[QStringLiteral("hint")] = QStringLiteral(
            "audio retained; pass path=<file> to audioCapture read to write it out");
        return snapshot;
    };

    const QString normalizedAction = action.trimmed().toLower();
    if (normalizedAction == QLatin1String("start")) {
        const QStringList parts =
            arg.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        int durationMs = 5000;
        int pointStart = 0;
        if (!parts.isEmpty()) {
            bool ok = false;
            const int parsed = parts.constFirst().toInt(&ok);
            if (ok) {
                durationMs = parsed;
                pointStart = 1;
            }
        }

        QStringList points;
        for (int i = pointStart; i < parts.size(); ++i) {
            const QStringList split =
                parts.at(i).split(QLatin1Char(','),
                                  Qt::SkipEmptyParts);
            for (const QString& point : split) {
                points.append(point);
            }
        }
        return m_audioEngine->startAutomationAudioCapture(durationMs, points);
    }

    if (normalizedAction == QLatin1String("stop")) {
        m_audioEngine->stopAutomationAudioCapture();
        return compactSnapshot();
    }

    if (normalizedAction == QLatin1String("status")) {
        return compactSnapshot();
    }

    if (normalizedAction == QLatin1String("read")) {
        const QString outPath =
            !path.trimmed().isEmpty() ? path.trimmed() : arg.trimmed();
        if (outPath.isEmpty()) {
            return compactSnapshot();
        }

        const QJsonObject capture =
            m_audioEngine->automationAudioCaptureSnapshot(true);
        QFile out(outPath);
        const QFileInfo info(outPath);
        if (!info.absoluteDir().exists()
            && !QDir().mkpath(info.absolutePath())) {
            return err(QStringLiteral("failed to create audio capture directory: ")
                       + info.absolutePath());
        }
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return err(QStringLiteral("failed to write audio capture: ")
                       + out.errorString());
        }
        const QByteArray json = QJsonDocument(capture).toJson(
            QJsonDocument::Compact);
        if (out.write(json) != json.size()) {
            return err(QStringLiteral("failed to write complete audio capture"));
        }
        out.close();

        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("path"), outPath},
            {QStringLiteral("bytes"), json.size()},
            {QStringLiteral("active"), capture.value(QStringLiteral("active"))},
            {QStringLiteral("capturedBytes"),
             capture.value(QStringLiteral("capturedBytes"))},
            {QStringLiteral("chunkCount"),
             capture.value(QStringLiteral("chunkCount"))},
        };
    }

    if (normalizedAction == QLatin1String("probenr2stereo")) {
        return m_audioEngine->automationNr2StereoProbe();
    }
    if (normalizedAction == QLatin1String("probedspstereo")) {
        return m_audioEngine->automationDspStereoProbe(arg);
    }

    return err(QStringLiteral("audioCapture action must be start, stop, status, read, probeNr2Stereo, or probeDspStereo"));
}

QJsonObject AutomationServer::doWhoami() const
{
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("pid"), static_cast<qint64>(QCoreApplication::applicationPid())},
        {QStringLiteral("name"), m_serverName},
        {QStringLiteral("socket"), fullServerName()},
        {QStringLiteral("label"), m_label},
        {QStringLiteral("station"), m_agentStation},
        {QStringLiteral("agentName"), AppSettings::instance().automationAgentName()},
        {QStringLiteral("automationIdentity"), AppSettings::instance().automationIdentity()},
        {QStringLiteral("guiClientId"), AppSettings::instance().effectiveGuiClientId()},
        {QStringLiteral("guiClientIdTransient"),
         AppSettings::instance().guiClientIdentityIsTransient()},
        {QStringLiteral("txAllowed"), m_txAllowed},
        {QStringLiteral("readOnly"), m_readOnly},
        {QStringLiteral("version"), QCoreApplication::applicationVersion()},
    };
}

QJsonObject AutomationServer::doLab(const QString& action, const QString& value) const
{
    const QString normalized = action.trimmed().toLower();
    if (normalized == QLatin1String("sweep")
        && qEnvironmentVariable("AETHER_AUTOMATION_ALLOW_LAB_RF") != QLatin1String("1")) {
        return err(QStringLiteral("Analyzer RF automation requires AETHER_AUTOMATION_ALLOW_LAB_RF=1 and physical RF isolation"));
    }
    if (!m_labHandler) { return err(QStringLiteral("AetherLab provider unavailable")); }
    QJsonObject result = m_labHandler(normalized, value);
    result.insert(QStringLiteral("automationRfAllowed"),
                  qEnvironmentVariable("AETHER_AUTOMATION_ALLOW_LAB_RF") == QLatin1String("1"));
    return result;
}

QJsonObject AutomationServer::doDeviceDiagnostics(const QString& action) const
{
    const QString normalized = action.trimmed().toLower();
    if (normalized.isEmpty() || normalized == QLatin1String("list")) {
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("diagnostics"),
             QJsonArray{QStringLiteral("ulanzi")}},
            {QStringLiteral("providerAvailable"),
             static_cast<bool>(m_deviceDiagnosticsHandler)},
        };
    }
    const bool lifecycle = normalized == QLatin1String("ulanzi-start")
        || normalized == QLatin1String("ulanzi-stop");
    if (normalized != QLatin1String("ulanzi") && !lifecycle) {
        return err(QStringLiteral(
            "devices requires list|ulanzi|ulanzi-start|ulanzi-stop"));
    }
    if (!m_deviceDiagnosticsHandler) {
        return err(QStringLiteral("Ulanzi device diagnostics unavailable"));
    }
    if (lifecycle && m_readOnly) {
        return err(QStringLiteral("device lifecycle control is unavailable in read-only mode"));
    }
    return m_deviceDiagnosticsHandler(normalized);
}

// ---------------------------------------------------------------------------
// Observability suite (#3646): log control, event ring, markers.
// ---------------------------------------------------------------------------

namespace {

const char* msgTypeName(int t)
{
    switch (t) {
    case QtDebugMsg:    return "D";
    case QtInfoMsg:     return "I";
    case QtWarningMsg:  return "W";
    case QtCriticalMsg: return "C";
    case QtFatalMsg:    return "F";
    default:            return "?";
    }
}

} // namespace

QJsonObject AutomationServer::buildIdentityJson(const QString& describe, const QString& sha,
                                                const QString& baseline, int commitsSinceTag,
                                                bool dirty)
{
    return QJsonObject{
        {QStringLiteral("describe"), describe},
        {QStringLiteral("sha"), sha},
        {QStringLiteral("baseline"), baseline},
        {QStringLiteral("commitsSinceTag"), commitsSinceTag},
        {QStringLiteral("dirty"), dirty},
    };
}

// Serialize one event for the wire. PII is redacted here, on egress, so the
// in-memory ring stays raw (cheap tap) but nothing sensitive ever leaves.
QJsonObject AutomationServer::logEventToJson(const LogEvent& e)
{
    return QJsonObject{
        {QStringLiteral("type"),    QStringLiteral("log")},
        {QStringLiteral("seq"),     static_cast<qint64>(e.seq)},
        {QStringLiteral("mono_us"), e.monoUs},
        {QStringLiteral("t"),       e.wall},
        {QStringLiteral("lvl"),     QString::fromLatin1(msgTypeName(e.type))},
        {QStringLiteral("cat"),     e.cat},
        {QStringLiteral("msg"),     redactPii(e.msg)},
    };
}

QJsonObject AutomationServer::doLog(const QString& action, const QString& arg,
                                    QLocalSocket* sock)
{
    auto& lm = LogManager::instance();

    if (action == QLatin1String("categories")) {
        QJsonArray arr;
        for (const auto& c : lm.categories())
            arr.append(QJsonObject{{QStringLiteral("id"), c.id},
                                   {QStringLiteral("label"), c.label},
                                   {QStringLiteral("enabled"), c.enabled}});
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("categories"), arr}};
    }

    if (action == QLatin1String("get")) {
        if (arg.isEmpty())
            return err(QStringLiteral("log get requires a category id"));
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("id"), arg},
                           {QStringLiteral("enabled"), lm.isEnabled(arg)}};
    }

    if (action == QLatin1String("set")) {
        // "<id> <on|off>" or "<id>=<on|off>"; id "all" toggles every category.
        const QString id = arg.section(QRegularExpression(QStringLiteral("[ =]")), 0, 0).trimmed();
        const QString st = arg.section(QRegularExpression(QStringLiteral("[ =]")), 1).trimmed().toLower();
        if (id.isEmpty() || st.isEmpty())
            return err(QStringLiteral("log set requires '<category> <on|off>'"));
        const bool on = (st == QLatin1String("on") || st == QLatin1String("true")
                         || st == QLatin1String("1") || st == QLatin1String("debug"));
        if (id == QLatin1String("all")) {
            lm.setAllEnabled(on);
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("id"), id},
                               {QStringLiteral("enabled"), on}};
        }
        lm.setEnabled(id, on);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("id"), id},
                           {QStringLiteral("enabled"), lm.isEnabled(id)}};
    }

    if (action == QLatin1String("reset")) {
        lm.loadSettings();  // restore the operator's persisted category prefs
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("reset"), true}};
    }

    if (action == QLatin1String("tail")) {
        // "[n] [since=<seq>]" — newest n events, optionally only seq > since.
        int n = 100;
        quint64 since = 0;
        for (const QString& tokn : arg.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
            if (tokn.startsWith(QLatin1String("since=")))
                since = tokn.mid(6).toULongLong();
            else
                n = tokn.toInt();
        }
        if (n <= 0) n = 100;
        QJsonArray arr;
        quint64 curSeq;
        quint64 oldest;
        {
            QMutexLocker lk(&m_logMutex);
            curSeq = m_logSeq;
            // Oldest seq still resident in the ring. A driver can compare its
            // `since` against this to detect eviction: `since < oldest` means
            // earlier matching events were dropped (#3756) and the window is a
            // truncated suffix, not a complete bracket.
            oldest = m_logRing.empty() ? curSeq : m_logRing.front().seq;
            for (const auto& e : m_logRing)
                if (e.seq > since)
                    arr.append(logEventToJson(e));
        }
        while (arr.size() > n)              // keep the newest n
            arr.removeFirst();
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("events"), arr},
                           {QStringLiteral("seq"), static_cast<qint64>(curSeq)},
                           {QStringLiteral("oldest"), static_cast<qint64>(oldest)}};
    }

    if (action == QLatin1String("subscribe")) {
        if (!sock)
            return err(QStringLiteral("subscribe requires a connected client"));
        QMutexLocker lk(&m_logMutex);
        m_logSubscribers.insert(sock, m_logSeq);  // stream events from now on
        if (m_logDrain && !m_logDrain->isActive())
            m_logDrain->start();
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("subscribed"), true},
                           {QStringLiteral("seq"), static_cast<qint64>(m_logSeq)}};
    }

    if (action == QLatin1String("unsubscribe")) {
        const bool was = sock && m_logSubscribers.remove(sock);
        if (m_logSubscribers.isEmpty() && m_logDrain)
            m_logDrain->stop();
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("subscribed"), false},
                           {QStringLiteral("was"), was}};
    }

    return err(QStringLiteral("log action must be "
                              "categories|get|set|reset|tail|subscribe|unsubscribe"));
}

QJsonObject AutomationServer::doMark(const QString& text)
{
    // qCInfo runs the installed handler synchronously on this (main) thread, so
    // the tap that assigns the marker its seq fires *inside* the call below.
    // Capture that seq/mono via a thread_local sink (#3756) instead of re-reading
    // m_logSeq/back() afterward — a concurrent logging thread could push in the
    // re-lock gap and hand back a later event's seq, which `log tail since=<seq>`
    // would then skip, defeating the mark→tail bracket.
    MarkCapture cap;
    g_markSink = &cap;
    qCInfo(lcAutomation).noquote() << "MARK" << text;
    g_markSink = nullptr;

    if (!cap.set) {
        // Tap didn't fire (lcAutomation info logging disabled): fall back to the
        // resident tail so callers still get a usable, if approximate, anchor.
        QMutexLocker lk(&m_logMutex);
        cap.seq    = m_logSeq;
        cap.monoUs = m_logRing.empty() ? 0 : m_logRing.back().monoUs;
    }
    return QJsonObject{{QStringLiteral("ok"), true},
                       {QStringLiteral("seq"), static_cast<qint64>(cap.seq)},
                       {QStringLiteral("mono_us"), cap.monoUs},
                       {QStringLiteral("text"), text}};
}

void AutomationServer::onLogDrain()
{
    if (m_logSubscribers.isEmpty()) {
        if (m_logDrain) m_logDrain->stop();
        return;
    }

    // Copy just the new tail once, under the lock, then write to sockets
    // outside it so logging threads are never blocked on socket I/O.
    quint64 minLast = std::numeric_limits<quint64>::max();
    for (const quint64 v : m_logSubscribers)
        minLast = std::min(minLast, v);

    std::deque<LogEvent> fresh;
    quint64 curSeq;
    {
        QMutexLocker lk(&m_logMutex);
        curSeq = m_logSeq;
        for (const auto& e : m_logRing)
            if (e.seq > minLast)
                fresh.push_back(e);
    }
    if (fresh.empty())
        return;

    for (auto it = m_logSubscribers.begin(); it != m_logSubscribers.end(); ++it) {
        QLocalSocket* s = it.key();
        const quint64 last = it.value();
        for (const auto& e : fresh) {
            if (e.seq <= last)
                continue;
            s->write(QJsonDocument(logEventToJson(e)).toJson(QJsonDocument::Compact));
            s->write("\n");
        }
        s->flush();
        it.value() = curSeq;
    }
}
} // namespace AetherSDR
