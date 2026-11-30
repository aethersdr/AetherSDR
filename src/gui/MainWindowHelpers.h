#pragma once

// Pure helpers from MainWindow (#3351): stateless formatters and value
// transforms with no MainWindow dependency (tooltips, spot-ID math, client-list
// parsing, small pixmaps). Anything that needs MainWindow state or mutable
// file-scope statics does not belong here.

#include <QKeySequence>
#include <QList>
#include <QPixmap>
#include <QString>
#include <QMap>
#include <QStringList>
#include <QVector>

#include "models/RadioModel.h"
#include "models/XvtrPolicy.h"

#include "ClientDisconnectDialog.h"  // QList<ClientDisconnectDialog::Client> returns
#include "SpotLabelPolicy.h"        // spot ID bases, isPassiveLocalSpotId()

class QKeyEvent;
class QLabel;

namespace AetherSDR {

class RadioModel;
class SpectrumWidget;
class TnfModel;
struct MemoryEntry;
struct RadioInfo;
struct WanRadioInfo;

// Dispatch a deliberate slice reveal through the canonical pan request.
// False also covers an admitted request awaiting confirmed capture adoption.
bool requestSlicePanCenter(RadioModel& model, int sliceId, double centerMhz);

// ─── Platform checks ─────────────────────────────────────────────────────────

// True when the macOS DAX HAL driver bundle is installed (always true on
// non-mac platforms; the caller is itself #ifdef Q_OS_MACOS-gated).
bool macDaxDriverInstalled();

// ─── Band admissibility ──────────────────────────────────────────────────────

// THE refusal an operator reads when a band gate says no — one sentence for
// every surface that asks.
//
// The decision belongs to XvtrPolicy::evaluateBandTune(); the WORDING belongs
// here, because there are three gates (band button, typed VFO entry, net tune)
// and the same refusal reading differently depending on which one the operator
// touched is a bug they cannot diagnose. XvtrPolicy is a plain namespace with
// no QObject to hang tr() on, which is why the out-of-range case travels as
// typed fields and is composed — translatably — here (#5041).
QString bandTuneRefusalText(const XvtrPolicy::BandTuneAdmissibility& admissibility,
                            const QString& bandName);

// ─── Network diagnostics tooltip ─────────────────────────────────────────────

QString formatNetworkMs(int ms);
QString formatNetworkSeqErrors(int errors, int packets);
// Single source of truth for network quality-level colors, shared by the
// footer status label and the diagnostics tooltip so they never diverge.
// "Off"/unknown maps to a neutral grey (disconnected is not a "good" state).
QString networkQualityColor(const QString& quality);
// The quality-level color matching an adaptive-throttle fps cap
// (≤ 4 Poor, ≤ 8 Fair, else Good), for the throttle indicators.
// Callers pass a cap in force (> 0); 0 is not "no cap" here and maps to Poor.
QString adaptiveFpsCapColor(int fpsCap);
QString buildNetworkTooltip(const RadioModel& model,
                            int adaptiveFpsCap,
                            bool throttleRestorePending);

// ─── TNF tooltip ─────────────────────────────────────────────────────────────

long long tnfFrequencyHz(double freqMhz);
QString formatTnfFrequency(double freqMhz);
QString formatTnfDepth(int depthDb);
QString buildTnfTooltip(const TnfModel& tnfModel);

// ─── Memory / passive spot ID math ───────────────────────────────────────────
//
// Memory spots and passive local spots are folded into the spot model with
// negative indices offset by kMemorySpotIdBase / kPassiveSpotIdBase so they
// can't collide with radio spot indices. The bases and isPassiveLocalSpotId()
// live in SpotLabelPolicy.h, header-only, so the right-click menu and its
// test share the one definition (#6037).

int memorySpotId(int memoryIndex);
int memoryIndexFromSpotId(int spotIndex);
QString memorySpotLabel(const MemoryEntry& memory);
QString memorySpotComment(const MemoryEntry& memory);

// ─── CW momentary action registry IDs ────────────────────────────────────────
//
// Shared between the keyboard-shortcut registry (MainWindow.cpp), the MIDI
// param registry, and the HID action dispatch (MainWindow_Controllers.cpp).

inline constexpr const char* kCwStraightKeyActionId = "cwkey";
inline constexpr const char* kCwLeftPaddleActionId = "cwdit";
inline constexpr const char* kCwRightPaddleActionId = "cwdah";
inline constexpr const char* kCwStraightKeyActionName = "Trigger straight key";
inline constexpr const char* kCwLeftPaddleActionName = "Trigger CW Left Paddle";
inline constexpr const char* kCwRightPaddleActionName = "Trigger CW Right Paddle";

// PTT (Hold) action id. Like the CW momentary keys above, PTT-hold has no
// QShortcut handler (QShortcut has no key-released signal); the app-level
// event filter drives press/release directly and must look the binding up by
// this id so a rebound key actually transmits (#3879).
inline constexpr const char* kPttHoldActionId = "ptt_hold";
// Momentary "hear where I am about to transmit" (#2242). Like ptt_hold it is
// driven from the app-level event filter, because QShortcut has no released
// signal and a hold control needs both edges.
inline constexpr const char* kSplitMonitorActionId = "split_monitor_tx";

// ─── AetherSweep SWR-sweep tuning constants ─────────────────────────────────
//
// Shared between the constructor's poll-timer setup (MainWindow.cpp) and the
// sweep state machine (MainWindow_SwrSweep.cpp).

inline constexpr double kSwrSweepStepMhz = 0.020;
inline constexpr double kSwrSweepEdgeGuardMhz = 0.005;
inline constexpr double kSwrSweepPanPaddingMhz = 0.020;
inline constexpr int kSwrSweepPollMs = 50;
inline constexpr int kSwrSweepInitialSettleMs = 350;
inline constexpr int kSwrSweepStepSettleMs = 160;
inline constexpr int kSwrSweepMaxSettleMs = 900;
inline constexpr int kSwrSweepTgxlBypassTimeoutMs = 3500;
inline constexpr int kSwrSweepTgxlRelaySettleMs = 250;
inline constexpr int kSwrSweepTuneStopWaitMs = 350;
inline constexpr int kSwrSweepTuneStopTimeoutMs = 1800;
inline constexpr int kSwrSweepTgxlRestoreTimeoutMs = 3500;
inline constexpr int kSwrSweepMaxPoints = 260;

// ─── Pan-layout restore window ───────────────────────────────────────────────
//
// Shared between the connect-time restore logic (MainWindow.cpp) and the
// multi-pan lifecycle wiring (MainWindow_Session.cpp).

inline constexpr qint64 kPanLayoutRestoreWaitingForFirstPan = -1;
inline constexpr int kPanLayoutRestoreWindowMs = 30000;

// ─── Panadapter zoom step factors ──────────────────────────────────────────
//
// Keyboard step uses kPanZoomFactor per press; rotary dials use a finer
// per-detent factor (kRotaryPanZoomFactor) for smooth spins.

inline constexpr double kPanZoomFactor = 1.5;
inline constexpr double kRotaryPanZoomFactor = 1.25;

// ─── Pan layout ──────────────────────────────────────────────────────────────

// Pan count for a saved layout id (e.g. "2x2" → 4); 1 for unknown ids.
int panCountForLayoutId(const QString& layoutId);

// ─── XVTR policy summaries (diagnostics) ────────────────────────────────────
//
// Shared by the slice-tuning logs in MainWindow.cpp and the per-pan wiring
// in MainWindow_Wiring.cpp.

QVector<XvtrPolicy::Transverter> xvtrPolicyBandsFrom(
    const QMap<int, RadioModel::XvtrInfo>& xvtrs);
QString xvtrListSummary(const QVector<XvtrPolicy::Transverter>& xvtrs);
// For the band-switch log: the transverter the stack key selects (`X<index>`),
// else the one named after the band, else "(none)".
QString xvtrForBandSummary(const QString& bandName, const QString& stackKey,
                           const QVector<XvtrPolicy::Transverter>& xvtrs);

// ─── Pan pixel dimensions ────────────────────────────────────────────────────
//
// Effective pan stream dimensions for a SpectrumWidget, with safe defaults
// while the widget has no real geometry yet. Shared by the connect-time
// sizing in MainWindow.cpp and the per-pan wiring in MainWindow_Wiring.cpp.

int panXpixelsFor(const SpectrumWidget* spectrum);
// Points a backend that computes its own spectrum should spread across the
// pan's full bandwidth: one per device pixel of the panel, widened for the
// edge crop so the kept span still has one per pixel. Not capped at the Flex
// xpixels limit -- the backend clamps to what it can produce.
int panLocalSpectrumPointsFor(const SpectrumWidget* spectrum);
int panYpixelsFor(const SpectrumWidget* spectrum);
bool panPixelDimensionsReady(const SpectrumWidget* spectrum);

// ─── Status-bar compact labels ──────────────────────────────────────────────

// The small 12 px labels of the status bar's stacked rows (model, version, GPS,
// CPU, …). `color` is a ThemeManager token or literal. Bold is carried in the
// stylesheet rather than QFont so a width recalculation sees the wider text.
QString statusBarCompactLabelStyle(const QString& color, bool bold = false);
void applyStatusBarCompactLabelStyle(QLabel* label, const QString& color, bool bold = false);

// ─── Misc UI ─────────────────────────────────────────────────────────────────

QPixmap buildBandStackIndicatorPixmap(bool active);

// ─── Client connection parsing (discovery / multiFLEX) ──────────────────────

QStringList splitClientField(const QString& raw);
quint32 parseClientHandle(QString text);
QList<ClientDisconnectDialog::Client> buildDisconnectClients(
    const QStringList& handles,
    const QStringList& programs,
    const QStringList& stations);
QList<ClientDisconnectDialog::Client> buildDisconnectClients(const RadioInfo& info);
QList<ClientDisconnectDialog::Client> buildDisconnectClients(const WanRadioInfo& info);
QString cleanClientDisplayText(QString value);
QString clientConnectionStatusMessage(quint32 handle,
                                      const QString& source,
                                      const QString& station,
                                      const QString& program);

} // namespace AetherSDR
