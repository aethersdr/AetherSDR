#pragma once

#include "AutoBlackMode.h"
#include "DbmRangeTransition.h"
#include "core/backends/SquelchLevelScale.h"
#include "RfGainPresentation.h"

#include <limits>
#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <span>
#include <vector>
#include <QHash>
#include <QSet>
#include <QWidget>
#include <QPushButton>
#include <QVector>
#include <QPointer>
#include <QMap>
#include <QImage>
#include <QFont>
#include <QColor>
#include <QDateTime>
#include <QElapsedTimer>
#include <QLineF>
#include <QPolygonF>
#include <QVariant>
#include <QTimer>
#include <QLabel>

#include "DssRenderer.h"
#include "SpectrumPreviewLogic.h"
#include "SpectrumTraceBins.h"
#include "WaterfallHistoryBuffer.h"
#include "WaterfallPanFilter.h"
#include "WaterfallScrollback.h"
#include "WaterfallTimeMarkers.h"
#include "WaterfallTimeScaleLock.h"
#include "WaterfallValue.h"

class QVariantAnimation;
class QSoundEffect;
class QAction;

#ifdef AETHER_GPU_SPECTRUM
#include "SpectrumRhiFailureState.h"
#include <QRhiWidget>
#include <rhi/qrhi.h>
#define SPECTRUM_BASE_CLASS QRhiWidget
#else
#define SPECTRUM_BASE_CLASS QWidget
#endif

namespace AetherSDR {

class SpectrumOverlayMenu;
class SpectralEnvelope;
struct DecombScratch;
class VfoWidget;
class PanadapterRenderScheduler;
struct PanadapterOverlayAction;
struct PanadapterOverlayMessage;
class PanadapterMessageOverlay;

// Shared timeout for the dBm-range echo handshake between MainWindow's
// request-side tracker (wirePanadapter / PendingDbmRange) and SpectrumWidget's
// echo-side tracker (m_pendingDbmRangeEcho).  Both ends must expire on the
// same interval — if the request side stays patient longer than the echo
// side, the spectrum can drop the echo while MainWindow is still waiting
// for a match (and vice versa).  Keep them tied to this one constant.
inline constexpr qint64 kDbmRangeHandshakeTimeoutMs = 2000;

// Waterfall color scheme presets.
enum class WfColorScheme : int {
    Default = 0,   // black → dark blue → blue → cyan → green → yellow → red
    Grayscale,     // black → white
    BlueGreen,     // black → blue → teal → green → white
    Fire,          // black → red → orange → yellow → white
    Plasma,        // black → purple → magenta → orange → yellow
    Purple,        // SmartSDR "Add Purple": black→blue→green→yellow→red→purple→white
    Glacier,       // deep blue → blue → ice blue → white (first preset not black at t=0)
    Count          // sentinel — number of schemes
};

// Gradient stop used by waterfall color mapping.
struct WfGradientStop { float pos; int r, g, b; };

// Returns the gradient stops for a given color scheme.
const WfGradientStop* wfSchemeStops(WfColorScheme scheme, int& count);

// Returns the display name for a color scheme.
// Inlined in header so standalone test targets (e.g. spectrum_overlay_band_highlight_test)
// link cleanly without pulling in the full SpectrumWidget TU.
inline const char* wfSchemeName(WfColorScheme scheme)
{
    switch (scheme) {
    case WfColorScheme::Grayscale: return "Grayscale";
    case WfColorScheme::BlueGreen: return "Blue-Green";
    case WfColorScheme::Fire:      return "Fire";
    case WfColorScheme::Plasma:    return "Plasma";
    case WfColorScheme::Purple:    return "Purple";
    case WfColorScheme::Glacier:   return "Glacier";
    default:                       return "Default";
    }
}

// Spectrum render mode for the panadapter surface.
enum class SpectrumRenderMode : int {
    Mode2D = 0,    // FFT trace + scrolling waterfall (classic)
    Mode3D,        // 3DSS perspective stacked-trace surface
    Count          // sentinel
};

// Panadapter / spectrum display widget: spectrum trace over waterfall over
// frequency scale, with passband and VFO overlays. Inherits QRhiWidget when
// AETHER_GPU_SPECTRUM is enabled, otherwise QWidget with QPainter.
class SpectrumWidget : public SPECTRUM_BASE_CLASS {
    Q_OBJECT
    friend struct SpectrumOffscreenTestAccess;
    friend struct TxMaskTestAccess;   // #5204 TX waterfall mask vs filter drag
    // Expose the measured FFT noise floor (and the pan index that identifies
    // which spectrum this is) to the automation bridge so a driver can read
    // them generically via QObject::property() in dumpTree — without coupling
    // the core bridge to this GUI class. Used to prove post-TX floor recovery
    // (#3804) and any future floor/AGC-settle behaviour over the bridge (#3646).
    Q_PROPERTY(double noiseFloorDbm READ noiseFloorDbm)
    Q_PROPERTY(double displayFloorDbm READ displayFloorDbm)
    Q_PROPERTY(int panIndex READ panIndex)
    Q_PROPERTY(double centerMhz READ centerMhz)
    Q_PROPERTY(double bandwidthMhz READ bandwidthMhz)
    Q_PROPERTY(int centerLockSliceId READ centerLockSliceId)
    Q_PROPERTY(bool threeDSliceDepth READ threeDSliceDepth WRITE setThreeDSliceDepth)
    // Frequency extent of the most recently applied waterfall row. Each row
    // carries its own [low,high] and is resampled into the current view, so a
    // row whose extent disagrees with the pan renders at the wrong frequency —
    // the "waterfall drifts off the panadapter" class of bug. Exposing it makes
    // pan/waterfall alignment machine-checkable instead of eyeball-only.
    // NaN until the first row arrives.
    Q_PROPERTY(double wfRowLowMhz READ wfRowLowMhz)
    Q_PROPERTY(double wfRowHighMhz READ wfRowHighMhz)

public:
    explicit SpectrumWidget(QWidget* parent = nullptr);
    ~SpectrumWidget() override;

    // Per-pan settings persistence
    void setPanIndex(int idx);
    int panIndex() const { return m_panIndex; }
    // Read-only by design: the interval is set through the context menu (or
    // DisplaySettings), never by reflection. Exposing it for reads keeps the
    // automation bridge's dss snapshot honest without adding settable surface.
    Q_PROPERTY(int waterfallTimeMarkerSeconds READ waterfallTimeMarkerSeconds)
    int waterfallTimeMarkerSeconds() const { return m_wfTimeMarkerSeconds; }
    void setWaterfallTimeMarkerSeconds(int seconds);

    QString settingsKey(const QString& base) const;
    void loadSettings();

    QSize sizeHint() const override { return {800, 300}; }
    int spectrumPixelHeight() const;
    // Waterfall pane height in pixels. MUST be the single source of truth for
    // both the waterfall QImage row count (applySettledResizeBuffers) and the
    // destination rect drawWaterfall() blits into (paintEvent): computing it
    // two different ways lets integer truncation make them disagree by a pixel,
    // which shows up as a static horizontal band the waterfall passes through.
    int waterfallPixelHeight() const;

    // Set the frequency range covered by this panadapter.
    void setFrequencyRange(double centerMhz, double bandwidthMhz);
    // Confirmed backends keep gestures as requests. Only this observation
    // entry may move their native view; Flex retains its optimistic path.
    void setPanGeometryConfirmationRequired(bool required);
    bool panGeometryConfirmationRequired() const {
        return m_panGeometryConfirmationRequired && !m_kiwiSdrWaterfallActive;
    }
    void observeFrequencyRange(double centerMhz, double bandwidthMhz);
    // Same range update, but snaps instead of using the small pan-follow
    // animation. Center Lock uses this so the locked slice stays pinned.
    void setFrequencyRangeImmediate(double centerMhz, double bandwidthMhz);
    void clearDisplay();  // blank spectrum and waterfall on disconnect
    void resetGpuResources();  // tear down GPU pipelines for reparenting (#1240)
    void prepareForTopLevelChange(); // unregister QRhiWidget from the current backing-store QRhi
    void prepareForShutdown(); // tear down QRhi/native resources before QWidget backing store destruction
    QString rendererDescription() const;
    void setRenderScheduler(PanadapterRenderScheduler* scheduler);
    // The required Qt 6.12 stack supports shared top-level Metal composition.
    // Native child surfaces are an explicit diagnostic override (#714).
    // Source references and live evidence: docs/performance/backing-store-redraws.md.
    static bool nativeWindowPreferred() {
        return qEnvironmentVariableIntValue("AETHER_PAN_NATIVE_WINDOW") == 1;
    }
    // macOS: apply the native-window isolation policy as one unit — request the
    // native Metal leaf (WA_NativeWindow) *and* block ancestor promotion
    // (WA_DontCreateNativeAncestors), gated on nativeWindowPreferred(). Kept as a
    // single helper so a native-window request can never lose its paired ancestor
    // isolation (#4339): call it from the constructor and from every reparent path
    // that re-realizes the native window (PanadapterStack::refreshAfterReparent).
    // Idempotent; a no-op off macOS / on non-GPU builds.
    void applyNativeWindowIsolationPolicy();
    // panstats (automation bridge): per-widget frame-cost counters — what the
    // GUI thread spends preparing this panadapter's frames, split by section,
    // plus a cause breakdown of static-overlay rebuilds. `reset` zeroes the
    // counters after the read so successive reads measure disjoint intervals.
    Q_INVOKABLE QVariantMap panstatsSnapshot(bool reset);
    Q_INVOKABLE QVariantMap renderSchedulerStatsSnapshot(bool reset);
    // QRhiWidget diagnostics for `get rhi`: widget size, devicePixelRatio,
    // color-buffer sizing mode, and native-widget topology where applicable.
    Q_INVOKABLE QVariantMap automationRhiSnapshot() const;
    Q_INVOKABLE QVariantMap automationDssSnapshot() const;
    Q_INVOKABLE QVariantMap automationDssReset(bool kiwiStream);
    Q_INVOKABLE QVariantMap automationDssInjectRows(int count,
                                                    int firstPeakBin,
                                                    int stepBin,
                                                    bool kiwiStream,
                                                    double rowLowMhz = -1.0,
                                                    double rowHighMhz = -1.0);
    Q_INVOKABLE QVariantMap automationDssSetScrollback(bool live,
                                                       int offsetRows);
    Q_INVOKABLE QVariantMap traceDebugSnapshot();
    // The trace's bins themselves, for `get tracedebug <pan> bins` (#5806).
    Q_INVOKABLE QVariantMap traceBinsSnapshot() const;
    // Every value the Display panel owns, as one flat map keyed by the panel's
    // own control names. Exists so "Clone to all Pans" (and any future
    // display-preference change) is provable field-by-field over the automation
    // bridge instead of by comparing screenshots. See `get display`.
    Q_INVOKABLE QVariantMap automationDisplaySettingsSnapshot() const;
    void setConnectionAnimationVisible(bool on, const QString& label = {});
    void setKiwiSdrConnectionOverlay(bool visible,
                                     const QString& detail = {},
                                     const QString& title = {});
    void upsertOverlayMessage(PanadapterOverlayMessage message);
    bool removeOverlayMessage(const QString& id);
    void clearOverlayMessages();
    Q_INVOKABLE bool automationUpsertOverlayMessage(const QString& id,
                                                    const QString& title,
                                                    const QString& detail,
                                                    int timeoutMs,
                                                    const QString& toneName);
    Q_INVOKABLE bool automationRemoveOverlayMessage(const QString& id);
    Q_INVOKABLE void automationClearOverlayMessages();
    Q_INVOKABLE QVariantList overlayMessageSnapshot() const;
    // Transient card for a TX filter that is swallowing the transmit audio
    // (#4649). Separate from showInterlockNotification: nothing is refusing
    // to key here, so it must not claim "Transmit disabled".
    void showTxFilterNotification(const QString& title,
                                  const QString& detail,
                                  int durationMs);
    void showInterlockNotification(const QString& message,
                                   const QString& key = QString(),
                                   int durationMs = 5000);
    // Transient card for something that is neither a TX block nor a swallowed
    // TX filter -- a control that refused to arm, say. Takes its OWN card id
    // for the reason showTxFilterNotification took one: showInterlockNotification
    // pins every card it raises to "interlock.active" on a latest-wins rule, so
    // routing an unrelated notice through it evicts a live "Transmit disabled"
    // card in place, and is evicted by the next one. `id` must be non-empty and
    // stable, so re-raising the same notice replaces it rather than stacking.
    void showNoticeCard(const QString& detail,
                        const QString& id,
                        int durationMs = 5000);
    void showNoticeCard(const QString& detail,
                        const QString& id,
                        int durationMs,
                        const QVector<PanadapterOverlayAction>& actions);

    // Feed a new FFT frame. bins are scaled dBm values. heldForPresentation:
    // Receive Sync queued it; `get tracedebug <pan> bins` refuses it.
    void updateSpectrum(const QVector<float>& binsDbm, const SpectrumDecodeScale& decodeScale = {},
                        bool heldForPresentation = false);

    // Feed a single waterfall row from a VITA-49 waterfall tile.
    // lowFreqMhz/highFreqMhz describe the tile's frequency span.
    // When waterfall tile data is available, this is used instead of
    // the FFT-derived waterfall rows from updateSpectrum().
    void updateWaterfallRow(const QVector<float>& binsDbm,
                            double lowFreqMhz, double highFreqMhz,
                            quint32 timecode = 0, bool coherentSpectrumCoverage = false);
    void setKiwiSdrWaterfallAvailable(bool available);
    void setKiwiSdrWaterfallActive(bool active);
    bool kiwiSdrWaterfallActive() const { return m_kiwiSdrWaterfallActive; }
    void setKiwiSdrDisplaySourceControlVisible(bool visible);
    void setKiwiSdrDisplaySourceKiwi(bool kiwi);
    bool kiwiSdrDisplaySourceKiwi() const { return m_kiwiSdrDisplaySourceKiwi; }
    void setKiwiSdrWaterfallProfile(const QString& profileId);
    void clearKiwiSdrWaterfallRows();
    void clearKiwiSdrWaterfallRowsForProfile(const QString& profileId);
    void setKiwiSdrWaterfallRate(int rate);
    void setKiwiSdrWaterfallDisplayRange(float minDbm, float maxDbm,
                                         bool autoRange);
    void updateKiwiSdrWaterfallRow(const QVector<float>& binsDbm,
                                   double lowFreqMhz, double highFreqMhz,
                                   quint32 timecode = 0);

    // Update the dBm range used for the waterfall colour map and spectrum Y axis.
    void setDbmRange(float minDbm, float maxDbm);
    void cancelPendingDbmRangeChange();

    // Noise floor auto-adjust: position (1=top, 99=bottom), enable on/off.
    // The enable flag is shared for the pan; the position is stored separately
    // for Flex and Kiwi display sources so switching views restores each scale.
    void setNoiseFloorPosition(int pos);
    void setNoiseFloorEnable(bool on);
    void prepareForFftScaleChange();
    void setEncoderDbmRange(float minDbm, float maxDbm, quint64 decodeGeneration = 0);
    // A y_pixels change re-scales the encoder rows but needs no settle of its
    // own here: the pixel-scale path (prepareForFftPixelScaleChange) owns that.
    void setEncoderYPixels(int yPixels) {
        if (yPixels > 1 && m_encoderYPixels != yPixels) {
            m_encoderYPixels = yPixels;
            ++m_encoderRangeGeneration;
            m_encoderRangeChangedMs = QDateTime::currentMSecsSinceEpoch();
        }
    }
    void prepareForFftPixelScaleChange();
    // Arm the DSS FFT-pixel-scale settle gate without switching the decoder or
    // resetting smoothing. Called when a y_pixels change is *requested* (before
    // the radio echo switches the local decoder) so rows decoded against the
    // stale scale during the request→echo latency window are dropped from 3D
    // history instead of surviving as mis-scaled rows. prepareForFftPixelScaleChange()
    // re-arms it (and resets smoothing) once the decoder actually switches.
    void beginFftPixelScaleSettle();
    void suspendNoiseFloorAutoAdjustUntil(qint64 untilMs);
    void resumeNoiseFloorAutoAdjust();
    void reacquireNoiseFloorLock();

    // Two-pass trimmed-mean noise floor from live FFT bins (dBm), EMA-smoothed.
    // Pass 1 computes the overall mean; pass 2 averages only bins ≤ mean so
    // signal peaks exclude themselves, leaving the flat noise baseline.
    // Reflects the current band, antenna and preamp — no hardcoded dBm value.
    float noiseFloorDbm() const { return m_measuredNoiseFloorDbm; }

    // Noise floor of the *displayed* FFT trace — the smoothed green line the
    // user actually reads — measured off m_smoothed (the client-side EMA) rather
    // than the raw incoming frame that noiseFloorDbm() tracks. This is what moves
    // when the post-TX EMA is (or isn't) reset, so it is the quantity that proves
    // the #3804 recovery fix over the automation bridge. Sentinel -1000 = no trace.
    float displayFloorDbm() const {
        return m_smoothed.isEmpty() ? -1000.0f : estimateNoiseFloorDbm(m_smoothed);
    }

    // Flex squelch threshold overlay line. level is the radio squelch_level
    // (0-100), mapped to absolute dBm via the radio's fixed scale:
    // dBm = -160 + level. (Empirically verified on FLEX-8600 fw 4.1.5.)
    void setSquelchLine(bool visible, int level);
    // KiwiSDR SQL is a dB margin above Kiwi's median noise-floor estimate.
    // marginDb is the server margin, not the UI slider value.
    void setKiwiSdrSquelchLine(bool visible, int marginDb, bool floorRelative);
    void setKiwiSdrSquelchMeterDbm(float dbm, bool squelched);
    void clearKiwiSdrSquelchLine();

    // When enabled, measures the noise floor on every FFT frame using a
    // two-pass trimmed mean (pass 1: overall mean; pass 2: mean of bins
    // at or below pass-1 mean to exclude signal peaks).  An EMA (α=0.1)
    // smooths frame-to-frame variation.  Emits autoSquelchLevelSuggested()
    // with a squelch level just above the smoothed floor.
    void setAutoSquelchEnable(bool on, bool showFloor = true);

    // Margin above the EMA-smoothed noise floor for auto-squelch suggestion
    // (5-20 dB, default 10).  User-tunable via Display > SQL Margin.
    void setAutoSqlMarginDb(int dB);

    // (getters for display settings are below with their members)

    // Set the VFO frequency (draws the orange VFO marker).
    void setVfoFrequency(double freqMhz);

    // Set the filter edges (Hz offsets from VFO frequency).
    void setVfoFilter(int lowHz, int highHz);

    // Getters for band settings capture.
    float spectrumFrac()  const { return m_spectrumFrac; }
    float refLevel()      const { return m_refLevel; }
    float dynamicRange()  const { return m_dynamicRange; }
    bool isDraggingDbmScale() const {
        return m_draggingDbm || m_draggingDbmRange || m_draggingDssFloor;
    }
    bool pendingAutoNoiseFloorDbmRange() const {
        return m_pendingDbmRangeEcho && m_pendingDbmRangeEchoFromAutoFloor;
    }
    // True only while the 3D floor resync after a zoom emits
    // dbmRangeChangeRequested: the range follows a measured frame, not an
    // operator edit. The request is still sent to the radio.
    bool emittingDssZoomFloorDbmRange() const {
        return m_emittingDssZoomFloorDbmRange;
    }
    bool noiseFloorAutoAdjustEnabled() const { return m_noiseFloorEnable; }
    // False when the connected backend decodes its scope at a FIXED scale it
    // does not accept range commands for (Icom CI-V). The auto-floor loop is
    // built on the radio echoing a requested range back; with no echo it reads
    // the unchanged floor as "not there yet" and steps the reference level
    // again, forever. Kept separate from m_noiseFloorEnable, which is the
    // OPERATOR's toggle — clobbering that would fight the overlay menu and
    // persist to the next radio. See RadioCapabilities::radioOwnsDbmScale.
    // Each wirePanadapter() pass takes a new epoch; replies and timers armed
    // by an earlier pass compare theirs and stand down.
    quint64 advanceDbmRangeWireEpoch() {
        if (m_pendingDbmRangeEcho) {
            cancelPendingDbmRangeChange();
        }
        return ++m_dbmRangeWireEpoch;
    }
    quint64 dbmRangeWireEpoch() const { return m_dbmRangeWireEpoch; }
    // Whether this session may command the pan's dBm range (it owns the pan).
    // Unset means yes, matching PanadapterModel::ownedByClient's fail-open.
    void setDbmRangeCommandEligibility(std::function<bool()> eligible) {
        m_dbmRangeCommandEligible = std::move(eligible);
    }
    bool canCommandDbmRange() const {
        return !m_dbmRangeCommandEligible || m_dbmRangeCommandEligible();
    }
    void setRadioOwnsDbmScale(bool on) {
        m_radioOwnsDbmScale = on;
        if (!on) {
            m_noiseFloorReacquisition.cancel();
        }
    }
    bool radioOwnsDbmScale() const { return m_radioOwnsDbmScale; }
    // The connected backend's spectrum bins carry ABSOLUTE levels — they do not
    // move when m_refLevel moves. Pushed in alongside the flag above rather
    // than read from capabilities here, because the widget has no backend: both
    // are set from applyCapabilitiesToUi and again when a pane is added after
    // connect. Together they form the auto-floor gate, an OR — see
    // noiseFloorAutoAdjustAllowed() and RadioCapabilities::panBinsAbsolute().
    void setPanBinsAbsolute(bool on)
    {
        if (m_panBinsAbsolute != on)
            resetWfBlankerState();  // the blanker ring's unit follows this flag
        m_panBinsAbsolute = on;
        if (on) {
            m_noiseFloorReacquisition.cancel();
        }
    }
    bool panBinsAbsolute() const { return m_panBinsAbsolute; }
    // The active slice's squelch mapping (RadioCapabilities::squelchLevelScale,
    // filtered by mode), pushed in like the two flags above. nullopt: no SQL
    // line and no Auto SQL level, except on Kiwi's own path.
    void setSquelchScale(std::optional<SquelchLevelScale> scale);
    const std::optional<SquelchLevelScale>& squelchScale() const { return m_squelchScale; }
    double centerMhz()    const { return m_centerMhz; }
    // Where the view is heading: the pan-follow animation's destination while
    // it runs, otherwise centerMhz(). Follow steps chain from this so a step
    // landing mid-glide does not restart from the glide's interim position.
    double panCenterTargetMhz() const;
    double bandwidthMhz() const { return m_bandwidthMhz; }
    // Width of the frequency canvas, in logical pixels: the widget width minus
    // the right-edge dBm / waterfall-time strip that is painted on top of it.
    // The spectrum, waterfall, and every mhzToX/xToMhz mapping span this width
    // so the trace ends at the tape (not under it) and Pan-Follows-VFO margins
    // are symmetric in pixels, not just in frequency (#3482).
    int contentWidth() const;

    // Set the FFT/waterfall split ratio programmatically.
    void setSpectrumFrac(float f);

    // Get/set the click/scroll tuning step size in Hz (default 100).
    int stepSize() const { return m_stepHz; }
    void setStepSize(int hz) { m_stepHz = hz; }

    // Set panadapter bandwidth zoom limits (MHz). Called per-radio model.
    void setBandwidthLimits(double minMhz, double maxMhz) { m_minBwMhz = minMhz; m_maxBwMhz = maxMhz; }

    // Crop the outer kEdgeTaperFraction of each side of the spectrum trace,
    // waterfall and 3D surface, and narrow the displayed coordinate mapping to
    // match (croppedBinsForDisplay(), effectiveBandwidthMhz()). Display-only: the
    // bandwidth this widget requests and reports stays the real one, so zoom math
    // is unaffected. Enabled only for DDC backends with edge roll-off (ANAN).
    void setPanEdgeTaperEnabled(bool enabled)
    {
        if (m_edgeTaperEnabled == enabled)
            return;
        m_edgeTaperEnabled = enabled;
        markOverlayDirty("edgeTaper");
    }
    // True when the crop above is applied to what this widget is showing now
    // (off for a Kiwi overlay, which brings its own uncropped span).
    bool panEdgeCropActive() const;

    // Skip the fixed client-side EMA (SMOOTH_ALPHA) on the spectrum trace
    // when the backend already averages per the operator's FFT AVG
    // (RadioCapabilities::backendPanAveraging). m_smoothed then simply
    // tracks the latest frame, so its readers (trace, noise floor) keep
    // working unchanged.
    void setClientFftSmoothingEnabled(bool enabled)
    {
        if (m_clientFftSmoothing == enabled)
            return;
        m_clientFftSmoothing = enabled;
        m_resetFftSmoothingOnNextFrame = true;
    }

    // Flex uses radio-owned zoom flags; a radio declaring a native scope span
    // (Icom today) zooms by setting that span. Keyed on the declaration, not
    // the family, so the text stays right for the next backend that declares it.
    // `blockedReason` says why the buttons are dimmed, when the caller knows.
    void setBandSegmentZoomAvailable(bool available, bool nativeSpan = false,
                                     const QString& blockedReason = {})
    {
        m_bandSegZoomAvailable = available;
        m_bandSegZoomNativeSpan = nativeSpan;
        m_bandSegZoomBlockedReason = blockedReason;
        // Lock view dims a pair that would otherwise be live; a pair that is
        // dimmed for its own reason keeps it, since unlocking would not help.
        const bool live = available && !m_viewLocked;
        const QString tip = !available
            ? (!blockedReason.isEmpty() ? blockedReason
               : nativeSpan ? tr("Waiting for the radio's scope geometry.")
                            : tr("Band and segment zoom are not available."))
            : m_viewLocked ? viewLockZoomTip()
            : nativeSpan
                ? tr("Zoom using the radio's scope span; the tuned frequency stays unchanged.")
                : QString();
        // Refreshed on capability, limit and placement changes: skip no-ops.
        if (m_zoomBandBtn && m_zoomBandBtn->isEnabled() == live
            && m_zoomBandBtn->toolTip() == tip) {
            return;
        }
        for (QPushButton* btn : {m_zoomBandBtn, m_zoomSegBtn}) {
            if (btn) {
                btn->setEnabled(live);
                btn->setToolTip(tip);
                btn->setAccessibleDescription(tip);
            }
        }
    }

    // Say whether this pane's -/+ span pair is live, and why not (#5750).
    // On a radio whose span is one register for the whole board
    // (RadioCapabilities::panSpanModel->radioWide), MainWindow keeps the pair
    // LIVE on one pane only -- see PanSpanControlGate.h -- and DIMS it on the
    // others, never hides it (AGENTS.md: "Dim it, never hide it"). A dimmed
    // pair states its reason in the tooltip (shown on a disabled button by
    // eventFilter()) and in the accessible description, which is what a
    // screen reader announces; the live pair says the span is shared.
    // `spanFixed` dims the pair on every pane: the backend cannot change span.
    // `live = true, radioWide = false` is the per-pan default and restores
    // exactly what the constructor built: enabled, no tooltip, no description.
    void setSpanControlPlacement(bool live, bool radioWide, bool spanFixed = false)
    {
        const bool becameFixed = spanFixed && !m_spanControlFixed;
        m_spanControlLive = live;
        m_spanControlRadioWide = radioWide;
        m_spanControlFixed = spanFixed;
        if (becameFixed) {
            discardSpanGesture();
        }
        QString outTip;
        QString inTip;
        QString desc;
        if (spanFixed) {
            live = false;
            desc = tr("Span buttons unavailable: this radio's span is fixed, so zoom "
                      "cannot change it.");
            outTip = desc;
            inTip = desc;
        } else if (radioWide && live) {
            outTip = tr("Zoom out. The span is shared: this changes every panadapter on this radio.");
            inTip = tr("Zoom in. The span is shared: this changes every panadapter on this radio.");
            desc = tr("This radio has one span for all panadapters, so this control changes every panadapter.");
        } else if (radioWide) {
            desc = tr("Span buttons unavailable here: this radio has one span for all "
                      "panadapters, so its −/+ buttons are on one pane only (the one "
                      "holding the transmit slice, or the first panadapter). A span "
                      "change from any pane changes them all.");
            outTip = desc;
            inTip = desc;
        }
        if (m_viewLocked && live) {
            live = false;
            desc = viewLockZoomTip();
            outTip = desc;
            inTip = desc;
        }
        // Re-derived often; an unchanged description is not re-announced.
        if (m_zoomOutBtn) {
            m_zoomOutBtn->setEnabled(live);
            m_zoomOutBtn->setToolTip(outTip);
            if (m_zoomOutBtn->accessibleDescription() != desc)
                m_zoomOutBtn->setAccessibleDescription(desc);
        }
        if (m_zoomInBtn) {
            m_zoomInBtn->setEnabled(live);
            m_zoomInBtn->setToolTip(inTip);
            if (m_zoomInBtn->accessibleDescription() != desc)
                m_zoomInBtn->setAccessibleDescription(desc);
        }
    }

    // Set the per-mode filter limits (Hz). Called when mode changes.
    void setFilterLimits(int minHz, int maxHz) { m_filterMinHz = minHz; m_filterMaxHz = maxHz; }

    // Set the current demod mode (for zoom centering behavior).
    void setMode(const QString& mode) { m_mode = mode; }

    // Access the floating overlay menu (for wiring signals).
    SpectrumOverlayMenu* overlayMenu() const { return m_overlayMenu; }
    void setCapturePlacementAction(QAction* action);
    QAction* capturePlacementAction() const;

    // Access VFO info widgets (one per slice).
    VfoWidget* vfoWidget() const { return m_vfoWidget; }  // active slice (compat)
    VfoWidget* vfoWidget(int sliceId) const;
    VfoWidget* addVfoWidget(int sliceId);
    VfoWidget* takeVfoWidget(int sliceId);
    void       adoptVfoWidget(int sliceId, VfoWidget* widget);
    void       removeVfoWidget(int sliceId);
    void       setActiveVfoWidget(int sliceId);
    bool vfoFlagOnLeftForSlice(int sliceId, double freqMhz,
                               int panelWidth, bool previousOnLeft) const;
    // True if the slice has a split partner whose own VFO flag is rendered on
    // the opposite side via LockLeft / LockRight.  panFollowVfo() uses this
    // to extend the pan-follow trigger on both sides so neither flag clips
    // the pan edge (#2761).
    bool sliceHasSplitPartner(int sliceId) const;

    // WNB and RF gain state for on-screen indicators.
    bool wnbActive()   const { return m_wnbActive; }
    bool wnbUpdating() const { return m_wnbUpdating; }
    int  rfGainValue() const { return m_rfGainValue; }
    bool wideActive()  const { return m_wideActive; }
    void setWnbActive(bool on) { syncWnbState(on, 0, false); }
    void syncWnbState(bool on, int level, bool updating) {
        Q_UNUSED(level);
        if (m_wnbActive != on || m_wnbUpdating != updating) {
            m_wnbActive = on;
            m_wnbUpdating = updating;
            markStaticOverlayDirty("wnb");
        }
    }
    void setRfGain(int gain) {
        if (m_rfGainValue != gain) {
            clearDbmReleaseRebase();
            m_rfGainValue = gain;
            reacquireNoiseFloorLock();
            markStaticOverlayDirty("rfGain");
        }
    }
    void setRfGainPresentation(const QString& suffix, int neutralValue) {
        const QString normalized = normalizedRfGainUnitSuffix(suffix);
        if (m_rfGainUnitSuffix != normalized
            || m_rfGainNeutralValue != neutralValue) {
            m_rfGainUnitSuffix = normalized;
            m_rfGainNeutralValue = neutralValue;
            markStaticOverlayDirty("rfGain");
        }
    }
    void setPreampIndicator(const QString& text) {
        if (m_preampIndicator != text) {
            m_preampIndicator = text;
            markStaticOverlayDirty("preamp");
        }
    }
    // Named while the picture is another antenna's than the panadapter's own.
    void setShownAntenna(const QString& antenna) {
        if (m_shownAntenna != antenna) {
            m_shownAntenna = antenna;
            markStaticOverlayDirty("antenna");
        }
    }
    QString shownAntenna() const { return m_shownAntenna; }
    void setWideActive(bool on) {
        if (m_wideActive != on) {
            m_wideActive = on;
            markStaticOverlayDirty("wide");
        }
    }

    // HF propagation forecast overlay (K-index, A-index, and Solar Flux Index).
    // Values of -1 mean not yet fetched; visible only when enabled.
    void setPropForecastVisible(bool on) {
        if (m_propForecastVisible != on) {
            m_propForecastVisible = on;
            markStaticOverlayDirty("propForecast");
        }
    }
    void setPropForecast(double kIndex, int aIndex, int sfi) {
        if (m_propKIndex == kIndex && m_propAIndex == aIndex && m_propSfi == sfi) {
            return;
        }
        m_propKIndex = kIndex;
        m_propAIndex = aIndex;
        m_propSfi = sfi;
        if (m_propForecastVisible) {
            markStaticOverlayDirty("propForecast");
        }
    }
    bool propForecastVisible() const { return m_propForecastVisible; }

    // MQTT device status overlay (#699)
    void setMqttDisplayValue(const QString& key, const QString& value) {
        auto it = m_mqttDisplayValues.find(key);
        if (it != m_mqttDisplayValues.end() && it.value() == value) {
            return;
        }
        m_mqttDisplayValues[key] = value;
        markStaticOverlayDirty("mqtt");
    }
    void clearMqttDisplay() {
        if (m_mqttDisplayValues.isEmpty()) {
            return;
        }
        m_mqttDisplayValues.clear();
        markStaticOverlayDirty("mqtt");
    }

    // NB Waterfall Blanker (#277) — client-side impulse suppression
    void setWfBlankerEnabled(bool on);
    void setWfBlankerThreshold(float t);
    void setWfBlankerMode(int mode);  // 0=Fill, 1=Interpolate
    bool  wfBlankerEnabled()   const { return m_wfBlankerEnabled; }
    float wfBlankerThreshold() const { return m_wfBlankerThreshold; }
    int   wfBlankerMode()      const { return m_wfBlankerMode; }

    // Waterfall scrollback (#8077). On keeps history as 8-bit levels; off keeps
    // only the screen, as 16-bit values, so black level, gain and palette apply
    // to every visible row.
    void setWfScrollbackEnabled(bool on);
    void setWfScrollbackMinutes(int minutes);
    bool wfScrollbackEnabled() const { return m_wfScrollback.enabled; }
    int  wfScrollbackMinutes() const { return m_wfScrollback.minutes; }
    void setShowBandPlan(bool on) { setBandPlanFontSize(on ? 6 : 0); }
    void setBandPlanFontSize(int pt) {
        if (m_bandPlanFontSize == pt) return;
        m_bandPlanFontSize = pt;
        markFrequencyOverlayDirty("bandPlan");
    }
    void setBandPlanShowSpots(bool on) {
        if (m_bandPlanShowSpots == on) return;
        m_bandPlanShowSpots = on;
        markFrequencyOverlayDirty("bandPlan");
    }
    bool bandPlanShowSpots() const { return m_bandPlanShowSpots; }
    void setKiwiDxSpotsEnabled(bool on) {
        if (m_showKiwiDxSpots != on) {
            m_showKiwiDxSpots = on;
            markFrequencyOverlayDirty("spots");
        }
    }
    bool showKiwiDxSpots() const { return m_showKiwiDxSpots; }
    void setBandPlanManager(class BandPlanManager* mgr);
    void setSingleClickTune(bool on) { m_singleClickTune = on; }
    void setShowCursorFreq(bool on) {
        if (m_showCursorFreq != on) {
            m_showCursorFreq = on;
            markStaticOverlayDirty("cursor");
        }
    }
    bool showCursorFreq() const { return m_showCursorFreq; }
    void setShowFpsMeters(bool on);
    bool showFpsMeters() const { return m_showFpsMeters; }
    void setFpsMeterSyncStatsProvider(std::function<QString()> provider);
    void setShowTuneGuides(bool on);
    bool showTuneGuides() const { return m_showTuneGuides; }
    void setExtendedFrequencyLine(bool on);
    bool extendedFrequencyLine() const { return m_extendedFrequencyLine; }
    void setExtendedPassband(bool on);
    bool extendedPassband() const { return m_extendedPassband; }
    void setExtendedTnf(bool on);
    bool extendedTnf() const { return m_extendedTnf; }
    // Push a global pan-display flag onto every other open panadapter,
    // floating ones included. See the definition for why the walk is over
    // topLevelWidgets() rather than window()'s children.
    // `onApplied` runs on each sibling that actually changed, for toggles that
    // own more than a flag (e.g. stopping that pan's tune-guide timer).
    void propagateGlobalDisplayToggle(
        bool SpectrumWidget::*flag, bool on, const char* cause,
        const std::function<void(SpectrumWidget*)>& onApplied = {});
    void setThreeDSliceDepth(bool on);
    bool threeDSliceDepth() const { return m_threeDSliceDepth; }
    void setFloating(bool on) { m_isFloating = on; }
    // The bundled background for every theme, used until the operator picks one.
    static constexpr const char* kDefaultBackground = ":/bg-2027.jpg";
    void setBackgroundImage(const QString& path);
    QString backgroundImagePath() const { return m_bgImagePath; }
    void setBackgroundOpacity(int pct) {
        const int clamped = qBound(0, pct, 100);
        if (m_bgOpacity != clamped) {
            m_bgOpacity = clamped;
            markBackgroundOverlayDirty("background");
        }
    }
    int backgroundOpacity() const { return m_bgOpacity; }
    void setBackgroundFillColor(const QColor& c);

    // Space at the top of the spectrum covered by the host's header (a
    // CanonPan's transparent canon header). The background, grid, trace and
    // band plan still render under it; the controls anchored to the top edge
    // (overlay menu, dBm arrows, CW / RIT / XIT labels) start below it. The
    // slice flags and the marks drawn with them (VFO triangle, center-lock
    // target, slice-link label) and the top-right text (WNB, RF gain,
    // propagation, MQTT values) stay at the very top, riding over the header.
    void setTopInset(int px);
    int topInset() const { return m_topInset; }
    // Under a host's header the slice flags (and the marks drawn with them)
    // sit 2 px below the top edge rather than flush against it.
    int flagTopPad() const { return m_topInset > 0 ? 2 : 0; }

    // Width at the top right taken by the host's controls (the pan header's
    // buttons): the top-right text ends left of it when it is wider than the
    // dBm strip.
    void setTopRightReserve(int px);
    QColor backgroundFillColor() const { return m_bgFillColor; }
    bool showBandPlan() const { return m_bandPlanFontSize > 0; }
    int  bandPlanFontSize() const { return m_bandPlanFontSize; }

    // ── Display control setters ───────────────────────────────────────────
    // FFT processing controls are radio-owned. These setters update the local
    // view only; MainWindow sends explicit operator changes and live radio
    // status updates the same fields without creating a feedback loop.
    void setFftAverage(int frames);
    void setFftWeightedAvg(bool on);
    void setFftFps(int fps);
    void setFftFillAlpha(float a);
    void setFftFillColor(const QColor& c);
    void setFftLineColor(const QColor& c);
    void setFftHeatMap(bool on);
    void setShowGrid(bool on);
    void setFreqGridSpacing(int khz);
    void setFreqScaleFontPt(int pt);
    void setFftLineWidth(float w);
    void setFftSmoothing(int halfWidthPx);
    void setFftDecombHz(int hz);       // 0 = off
    float fftFillAlpha() const         { return m_fftFillAlpha; }
    QColor fftFillColor() const        { return m_fftFillColor; }
    QColor fftLineColor() const        { return m_fftLineColor; }
    bool fftHeatMap() const            { return m_fftHeatMap; }
    bool showGrid() const              { return m_showGrid; }
    int  freqGridSpacing() const       { return m_freqGridSpacingKhz; }
    int  freqScaleFontPt() const       { return m_freqScaleFontPt; }
    float fftLineWidth() const         { return m_fftLineWidth; }
    int   fftSmoothing() const         { return m_fftSmoothing; }
    int   fftDecombHz() const          { return m_fftDecombHz; }
    int   fftAverage() const           { return m_fftAverage; }
    int   fftFps() const               { return m_fftFps; }
    bool  fftWeightedAvg() const       { return m_fftWeightedAvg; }
    bool panDragActive() const { return m_draggingPan; }
    bool frequencyRangeGestureActive() const
    {
        return m_draggingBandwidth || m_frequencyRangeSettlePending;
    }
    bool waterfallViewUpdateDeferred() const
    {
        return m_draggingPan;
    }

    // Client-rendered waterfall controls persist locally except line_duration,
    // which is radio-owned and is updated from live status.
    void setWfColorGain(int gain);
    void setWfBlackLevel(int level);
    void setWfAutoBlack(bool on);
    // Auto-black offset (0-100, 50 = noise floor, <50 darker, >50 lighter).
    // Only consulted while m_wfAutoBlack is on; lets users bias the noise-
    // floor target without leaving auto-black.
    void setWfAutoBlackOffset(int level);
    // Radio-computed auto-black level from the latest waterfall tile (raw uint16
    // domain, radio-authoritative). 0 = not yet received → the client falls back
    // to its own noise-floor estimate.
    void setRadioAutoBlackLevel(quint32 rawLevel);
    // Auto-black source: false = client-side noise-floor estimate (default,
    // legacy look); true = the radio's per-tile auto-black level. Only consulted
    // while m_wfAutoBlack is on.
    void setWfAutoBlackRadioSide(bool radioSide);
    void setWfLineDuration(int ms);
    // Whether THIS host paces the waterfall rows (a backend with no radio-side
    // display engine) rather than the radio. Selects which rate-to-cadence law
    // seeds the time axis — see lineDurationToVisualMsPerRow. Mirrors
    // RadioModel::shapesDisplayRatesLocally(); defaults false, the radio-paced
    // case, which is what a widget built before any backend connects should
    // assume.
    void setWfRateShapedLocally(bool shapedLocally);
    void setWfColorScheme(int scheme);
    // Spectrum render mode: 2D (FFT trace + waterfall) or 3D (3DSS stacked
    // perspective trace surface). Persisted per-panadapter.
    void setSpectrumRenderMode(int mode);
    int  spectrumRenderMode() const { return static_cast<int>(m_spectrumRenderMode); }
    // 3DSS floor depth: how far below the measured noise floor to surface (dB),
    // lifting the floor carpet into view. Stored separately for Flex and Kiwi
    // display sources so switching views restores each 3D trace position.
    void setDssFloorDepth(int dB);
    int  dssFloorDepth() const { return static_cast<int>(std::lround(-m_dssFloorOffsetDb)); }
    // 3DSS colour floor (0-100): how far down the strength range the colormap
    // reaches. Higher lifts colour toward the noise floor; lower keeps colour on
    // strong signals only (gamma-shapes the palette lookup). Persisted per-pan.
    void setDssGain(int pct);
    int  dssGain() const { return m_dssGain; }
    // 3DSS row span (0-100): how far the nearest traces may overhang the plot
    // edges to close the empty wedges beside the surface, as a fraction of the
    // widest useful span. Capped by the offscreen spectrum the source provides.
    void setDssRowSpan(int pct);
    int  dssRowSpan() const { return m_dssRowSpanPct; }
    // 3DSS tilt (10-90): height of the back edge as a percentage of the plot.
    void setDssTilt(int pct);
    int  dssTilt() const { return m_dssTiltPct; }
    // 3DSS history (100-400): rows from front to back, in percent of the
    // least the view shows. Kept in steps of 25.
    void setDssHistory(int pct);
    int  dssHistory() const { return m_dssHistoryPct; }
    // Re-read the owned 3D config object (profile recall re-applies it per pan).
    // legacyGain seeds 3D Gain when no object has been written yet.
    void loadDisplay3DSettings(int legacyGain = 70);
    // Restore the 3D controls to defaults and persist the object as a unit.
    void resetDisplay3DSettings();
    void resetWfTimeScale();
    int   wfColorGain() const          { return m_wfColorGain; }
    int   wfBlackLevel() const         { return m_wfBlackLevel; }
    bool  wfAutoBlack() const          { return m_wfAutoBlack; }
    int   wfAutoBlackOffset() const    { return m_wfAutoBlackOffset; }
    // The operator's stored INTENT — what they chose, on whatever radio they
    // chose it. Persisted, and deliberately NOT cleared by connecting a radio
    // that cannot serve it: a Flex user who selected HW keeps HW across a
    // session on an HL2. Read this when persisting or seeding the menu.
    bool  wfAutoBlackRadioSide() const { return m_wfAutoBlackRadioSide; }
    // What is actually IN EFFECT — intent masked by whether this radio computes
    // a black level at all (RadioCapabilities::hasRadioSideWaterfallAutoBlack).
    // Read this when rendering, or when telling the radio anything. (#4606)
    bool  effectiveWfAutoBlackRadioSide() const {
        return AutoBlackMode::effectiveRadioSide(m_wfAutoBlackRadioSide,
                                                 m_radioSideAutoBlackAvailable);
    }
    // The capability mask. Never persists — that is the whole point, see
    // wfAutoBlackRadioSide() above.
    void  setRadioSideAutoBlackAvailable(bool available);
    int   wfLineDuration() const       { return m_wfLineDuration; }
    int   wfColorScheme() const        { return static_cast<int>(m_wfColorScheme); }
    int   noiseFloorPosition() const   { return m_noiseFloorPosition; }
    bool  noiseFloorEnabled() const    { return m_noiseFloorEnable; }

    // Set slice info for the off-screen VFO indicator (legacy single-slice).
    void setSliceInfo(int sliceId, bool isTxSlice);

    // ── Multi-slice overlay API ───────────────────────────────────────────
    struct SliceOverlay {
        int    sliceId{0};
        double freqMhz{0};
        int    filterLowHz{0};
        int    filterHighHz{0};
        bool   isTxSlice{false};
        bool   isActive{false};
        bool   inCapture{true};
        int    splitPartnerId{-1};  // slice ID of split partner, -1 if not in split
        bool   diversity{false};
        bool   diversityParent{false};
        bool   diversityChild{false};
        int    diversityIndex{-1};
        QString mode;               // "RTTY", "USB", etc.
        int    rttyMark{2125};      // RTTY mark audio offset (Hz)
        int    rttyShift{170};      // RTTY shift (Hz)
        bool   rttyMarkRelative{true};
        bool   ritOn{false};
        int    ritFreq{0};          // Hz offset
        bool   xitOn{false};
        int    xitFreq{0};          // Hz offset
        // Per-slice VFO marker display preferences (#1526).
        // markerWidth: 0 = off (no center line / triangle, passband only),
        // 1 = 1 px, 3 = 3 px.
        int    markerWidth{1};
        bool   filterEdgesHidden{false};  // skip drawing filter-edge vertical lines
        bool   adaptiveEnabled{false};    // draw adaptive-filter edge markers (RFC #3878)
        bool   adaptiveActive{false};     // a confident auto fit is currently applied
        QString perClientLetter;   // radio-provided index_letter (Multi-Flex)
    };

    // Add or update a slice overlay (called per-slice on any state change).
    // True while a filter-edge drag is moving this slice's overlay. The drag
    // writes activeOverlay(), so other slices on the pan are not held back.
    bool isDraggingFilterOf(int sliceId) const
    {
        if (m_draggingFilter == FilterEdge::None) { return false; }
        const SliceOverlay* dragged = activeOverlay();
        return dragged && dragged->sliceId == sliceId;
    }
    void setSliceOverlay(int sliceId, double freq, int fLow, int fHigh,
                         bool tx, bool active, const QString& mode = {},
                         int rttyMark = 2125, int rttyShift = 170,
                         bool ritOn = false, int ritFreq = 0,
                         bool xitOn = false, int xitFreq = 0,
                         bool diversity = false,
                         bool diversityParent = false,
                         bool diversityChild = false,
                         int diversityIndex = -1, bool rttyMarkRelative = true);
    // Update just the frequency on an existing overlay (for optimistic scroll-to-tune)
    void setSliceOverlayFreq(int sliceId, double freqMhz);
    void setSliceOverlayInCapture(int sliceId, bool inCapture);
    // Update the per-client letter on an existing overlay; safe to call
    // before/after setSliceOverlay.  Used by the Multi-Flex display mode
    // so the slice marker / passband colour can follow the radio's
    // index_letter assignment (#2606).
    void setSliceOverlayLetter(int sliceId, const QString& letter);
    // Update per-slice marker display style (#1526)
    void setSliceOverlayMarkerStyle(int sliceId, int markerWidth, bool filterEdgesHidden);
    // Toggle the adaptive-filter floor-level edge markers for a slice (RFC #3878)
    void setSliceOverlayAdaptive(int sliceId, bool enabled);
    // RTTY decoder REV (#7408): the active slice's M and S letters and colors
    // swap; the two lines stay on their frequencies.
    void setRttyToneCuesSwapped(bool swapped)
    {
        if (m_rttyToneCuesSwapped == swapped) { return; }
        m_rttyToneCuesSwapped = swapped;
        markOverlayDirty();
    }
    // Status of the adaptive fit (green/red ball after the high-cut label)
    void setSliceOverlayAdaptiveActive(int sliceId, bool active);
    QString accessibleAdaptiveFilterSummary() const;
    void setCenterLockSliceId(int sliceId);
    int centerLockSliceId() const { return m_centerLockSliceId; }
    // Lock view (see PanViewLockPolicy.h). setViewLocked() is the programmatic
    // path (restore, Center Lock exclusivity); only the operator's own toggle
    // emits viewLockToggled().
    void setViewLocked(bool locked);
    bool viewLocked() const { return m_viewLocked; }
    bool viewLockAvailable() const { return m_viewLockAvailable; }
    // Dim the Lock view button (never hide it) on a backend whose pan center is
    // tied to the slice, saying why in the tooltip and accessible description.
    void setViewLockAvailable(bool available, const QString& reason = QString());
    // RadioCapabilities::PanViewHold::holdableSpanFraction (1.0 when the radio
    // holds the whole span, or when disconnected).
    void setViewHoldFraction(double fraction);
    // Whether mhz is inside the hold window: the drawn range (after any
    // edge-taper crop) narrowed to the radio's holdable fraction — what "on
    // screen" means for Lock view.
    bool frequencyInView(double mhz) const;
    double wfRowLowMhz() const { return m_lastWfRowLowMhz; }
    double wfRowHighMhz() const { return m_lastWfRowHighMhz; }
    // Slice Link (cross-panadapter VFO link). MainWindow pushes every current
    // pair plus the roster of linkable slices — links may span pans, so the
    // context menu needs peers this pan's own overlays can't see.
    struct SliceLinkCandidate {
        int sliceId{-1};
        QString display;  // menu label form, e.g. "A" (SliceLabel::unicodeForm)
    };
    struct SliceLinkPair {
        int aSliceId{-1};
        int bSliceId{-1};
        bool suspended{false};
        bool operator==(const SliceLinkPair&) const = default;
    };
    void setSliceLinkPairs(const QVector<SliceLinkPair>& pairs);
    void setSliceLinkCandidates(const QVector<SliceLinkCandidate>& candidates);
    // Remove a slice overlay.
    void removeSliceOverlay(int sliceId);

    // Mark two slices as a split pair (RX + TX). Pass -1 to clear.
    void setSplitPair(int rxSliceId, int txSliceId);
    // What this spectrum presents for the slice, for `get flags`: split
    // partner (-1 when none), marker width, hidden filter edges and the
    // adaptive-filter markers. Empty when it holds no overlay for the slice.
    Q_INVOKABLE QVariantMap automationSliceOverlay(int sliceId) const;

    // ── TNF overlay ─────────────────────────────────────────────────────
    struct TnfMarker {
        int    id;
        double freqMhz;
        int    widthHz;
        int    depthDb;
        bool   permanent;
    };
    void setTnfMarkers(const QVector<TnfMarker>& markers);
    void setTnfGlobalEnabled(bool on);
    // What the connected radio can do with notches, from RadioCapabilities.
    //
    // maxNotches 0 removes the add-notch entries entirely — the control used to
    // be offered on every backend while only a Flex did anything with it.
    // hasDepth gates the depth and permanence submenus, which are radio-owned
    // attributes a host-DSP null does not have. The width bounds clamp both the
    // preset list and the vertical drag-resize, because a host-DSP notch has a
    // real minimum width that WDSP enforces SILENTLY: ask for less and the
    // overlay draws a narrower notch than the operator is hearing.
    void setNotchCapabilities(int maxNotches, bool hasDepth,
                              int minWidthHz, int maxWidthHz);

    struct SpotMarker {
        int    index;
        QString callsign;
        double freqMhz;
        QString color;       // #AARRGGBB or empty for default
        QString mode;
        QColor  dxccColor;   // DXCC-aware color from DxccColorProvider (#330)
        QString source;
        QString spotterCallsign;
        QString comment;
        qint64  timestampMs{0};
        // Protocol-supplied pill color (#AARRGGBB). Honored only when
        // Override Background is off — see drawSpotMarkers().
        QString backgroundColor;
    };
    void setSpotMarkers(const QVector<SpotMarker>& markers);

    // Live WSJT-X Rx/Tx frequency overlay (#4526). One entry per WSJT-X
    // instance currently reporting Status — MainWindow expires an instance's
    // entry after it goes quiet, so this list is never fed a stale marker
    // that just sits there after WSJT-X exits or loses network. Deliberately
    // separate from SpotMarker/drawSpotMarkers(): this is the digital-mode
    // program's live Rx/Tx position, not a DX spot, and the issue calls out
    // that the two must stay visually distinct.
    struct WsjtxMarker {
        QString id;               // WSJT-X instance id, for tooltip/debugging only
        double  dialFreqHz{0.0};  // raw radio dial frequency, no audio offset
        double  rxFreqHz{0.0};    // dial + Rx audio offset (full RF)
        double  txFreqHz{0.0};    // dial + Tx audio offset (full RF)
        bool    transmitting{false};
        QString mode;             // WSJT-X mode name ("FT8"/"FT4"/"FT2"/...), drives
                                  // the double-line occupied-bandwidth width below.
    };
    void setWsjtxMarkers(const QVector<WsjtxMarker>& markers);
    // Per-pan, unlike setShowTuneGuides/setExtendedFrequencyLine (which
    // propagate globally to every sibling SpectrumWidget). Deliberately NOT
    // global here: the whole point of the overlay is one WSJT-X instance per
    // band/slice, so an operator showing it on the 20 m pan and hiding it on
    // the 40 m pan is the normal case, not an edge case. Persisted as part of
    // the WsjtxOverlay config object — see WsjtxOverlayConfig.h. Lives in this pan's own
    // right-click menu next to Show Tune Guides (#4526 follow-up: moved here
    // from a Spots-dialog checkbox).
    void setShowWsjtxFreq(bool on);
    bool showWsjtxFreq() const { return m_showWsjtxFreq; }

    struct SpotCluster {
        QRect rect;
        QVector<SpotMarker> spots;
    };

    struct SwrSweepPoint {
        double freqMhz{0.0};
        float swr{1.0f};
    };
    void setSwrSweepPoints(const QVector<SwrSweepPoint>& points,
                           bool running = false,
                           double currentFreqMhz = -1.0,
                           const QString& sourceLabel = {});
    void clearSwrSweepPoints();

    void setShowSpots(bool on) {
        if (m_showSpots == on) return;
        m_showSpots = on;
        m_hoveredSpotKey.clear();
        m_lastTooltipRect = {};
        m_spotClickRects.clear();
        m_spotClusters.clear();
        markFrequencyOverlayDirty("spots");
    }
    bool showSpots() const { return m_showSpots; }
    // Per-pan spot marker visibility (#5711). Gates drawSpotMarkers() and all
    // hit-testing for this pan independently of the global IsSpotsEnabled flag.
    // Persisted via ClientDisplaySettings; default on.
    void setSpotMarkersOnPan(bool on);
    bool spotMarkersOnPan() const { return m_spotMarkersOnPan; }
    // Called only from wirePanDisplayStatus() to seed the restore target
    // without scheduling a redundant write of the value just read. Same side
    // effects as setSpotMarkersOnPan() (overlay dirty, hover/hit clear on
    // off), but no signal — the value was just read from disk. (#5711)
    void loadSpotMarkersOnPan(bool on);
    void setShowSHistory(bool on) {
        if (m_showSHistory == on) return;
        m_showSHistory = on;
        markFrequencyOverlayDirty("sHistory");
    }
    bool showSHistory() const         { return m_showSHistory; }
    void setShowSHistoryQrm(bool on) {
        if (m_showSHistoryQrm == on) return;
        m_showSHistoryQrm = on;
        markFrequencyOverlayDirty("sHistory");
    }
    bool showSHistoryQrm() const      { return m_showSHistoryQrm; }
    // Smart Spot Filtering: dim SSB/voice spots whose frequency is not within
    // ±1 kHz of a live S-History detection.  Once matched, a spot stays at full
    // opacity for 2 minutes after its last confirmation.  CW/digital spots are
    // always shown at full opacity regardless of this setting.
    void setSmartSpotFilter(bool on, qint64 enabledMs = 0) {
        if (m_smartSpotFilter == on) return;
        if (on)
            m_smartSpotFilterEnabledMs = (enabledMs > 0) ? enabledMs
                                                         : QDateTime::currentMSecsSinceEpoch();
        m_smartSpotFilter = on;
        markFrequencyOverlayDirty("spots");
    }
    bool smartSpotFilter() const     { return m_smartSpotFilter; }
    void setSmartSpotFilterOpacity(int pct) {
        const int next = std::clamp(pct, 0, 100);
        if (m_smartSpotFilterOpacity == next) return;
        m_smartSpotFilterOpacity = next;
        markFrequencyOverlayDirty("spots");
    }
    void setSmartSpotFilterDelayS(int s) {
        const int next = std::max(0, s);
        if (m_smartSpotFilterDelayS == next) return;
        m_smartSpotFilterDelayS = next;
        markFrequencyOverlayDirty("spots");
    }
    // Match window between a DX-cluster spot and an S-History voice
    // detection (Hz, clamped to 100–5000).  ±this many Hz around each
    // S-History center counts as a match.  Tight = fewer false confirms
    // on crowded phone bands; loose = better tolerance for cluster
    // operators who spot the QRG they tuned through rather than the
    // exact carrier.  (#2609)
    void setSmartSpotFilterMatchHz(int hz) {
        const int next = std::clamp(hz, 100, 5000);
        if (m_smartSpotFilterMatchHz == next) return;
        m_smartSpotFilterMatchHz = next;
        markFrequencyOverlayDirty("spots");
    }
    // When on, click-to-tune on a SHistory/QRM marker rounds the target to
    // the nearest multiple of stepSize().  Compensates for the inherent
    // detector edge-bin imprecision (typically 100–300 Hz off carrier).
    void setSHistorySnapToStep(bool on) { m_sHistorySnapToStep = on; }
    bool sHistorySnapToStep() const     { return m_sHistorySnapToStep; }
    void setSHistoryMarkers(const QVector<SpotMarker>& markers);
    void setSpotFontSize(int px) {
        if (m_spotFontSize != px) { m_spotFontSize = px; markFrequencyOverlayDirty("spots"); }
    }
    void setSpotMaxLevels(int n) {
        if (m_spotMaxLevels != n) { m_spotMaxLevels = n; markFrequencyOverlayDirty("spots"); }
    }
    void setSpotStartPct(int pct) {
        if (m_spotStartPct != pct) { m_spotStartPct = pct; markFrequencyOverlayDirty("spots"); }
    }
    void setSpotOverrideColors(bool on) {
        if (m_spotOverrideColors != on) { m_spotOverrideColors = on; markFrequencyOverlayDirty("spots"); }
    }
    void setSpotOverrideBg(bool on) {
        if (m_spotOverrideBg != on) { m_spotOverrideBg = on; markFrequencyOverlayDirty("spots"); }
    }
    void setSpotShowLines(bool on) {
        if (m_spotShowLines != on) { m_spotShowLines = on; markFrequencyOverlayDirty("spots"); }
    }
    bool spotShowLines() const { return m_spotShowLines; }
    void setSpotColor(const QColor& c) {
        if (m_spotColor != c) { m_spotColor = c; markFrequencyOverlayDirty("spots"); }
    }
    void setSpotBgColor(const QColor& c) {
        if (m_spotBgColor != c) { m_spotBgColor = c; markFrequencyOverlayDirty("spots"); }
    }
    void setSpotBgOpacity(int pct) {
        if (m_spotBgOpacity != pct) { m_spotBgOpacity = pct; markFrequencyOverlayDirty("spots"); }
    }
    void setTransmitting(bool tx);
    void setShowTxInWaterfall(bool on) { m_showTxInWaterfall = on; }
    void setHasTxSlice(bool has) { m_hasTxSlice = has; }
    void setTxWaterfallSlice(double freqMhz, int filterLowHz, int filterHighHz,
                             bool xitOn, int xitFreq);
    void clearTxWaterfallSlice();

signals:
    // Emitted when auto-squelch computes a new suggested level (0-100 radio units).
    // Connect to SliceModel::setSquelch and setSquelchLine to apply.
    void autoSquelchLevelSuggested(int level);
    void autoSquelchNoiseFloorChanged(float floor);

    // Emitted when user clicks on an inactive slice marker.
    void sliceClicked(int sliceId);
    // Emitted when the user clicks an off-screen slice indicator. MainWindow
    // owns the resulting activation and canonical pan recenter request.
    void offScreenSliceCenterRequested(int sliceId);
    // Emitted when the user requests an absolute jump in the panadapter area.
    void frequencyClicked(double mhz);
    // Emitted when user clicks on a KiwiSDR DX Community spot marker.
    void kiwiSpotClicked(double freqMhz, const QString& mode, int loOffsetHz, int hiOffsetHz);
    // Emitted when the user makes an incremental tuning gesture such as
    // wheel tuning or VFO drag.
    void incrementalTuneRequested(double mhz);
    // Edge auto-pan step: pan the view to newCenterMhz AND tune the slice to
    // sliceFreqMhz in one shot, WITHOUT triggering pan-follow/reveal (which is
    // already accounted for by the explicit center).  Keeps the dragged slice
    // pinned under the cursor while the band scrolls.  (user-reported)
    void edgePanTuneRequested(double newCenterMhz, double sliceFreqMhz);
    // Emitted when a slice drag (in-window tune or edge auto-pan) starts (true)
    // and ends (false), so Pan Follow can stand down for the drag's duration and
    // recenter once on release. (user-reported)
    void sliceDragActiveChanged(bool active);
    void sliceDragCancelled();
    void spotTriggered(int spotIndex);
    // Emitted when the per-pan WSJT-X Rx/Tx overlay is switched on so
    // MainWindow can start the UDP listener if the radio is already connected
    // (the auto-start path in onConnectionStateChanged only runs at connect
    // time and would miss a mid-session toggle). (#4526)
    void wsjtxListenerNeeded();
    // Emitted when the per-pan spot marker toggle changes so MainWindow can
    // schedule the ClientDisplaySettings write. (#5711)
    void spotMarkersOnPanChanged(bool on);
    // Emitted when the user changes both center and bandwidth as one explicit
    // pan/zoom operation and the radio should apply them coherently. Splitting
    // those into separate commands was a known source of waterfall edge loss
    // and zoom drift during bandwidth drag / keyboard zoom.
    void frequencyRangeChangeRequested(double newCenterMhz, double newBandwidthMhz);
    void frequencyRangeChanged(double centerMhz, double bandwidthMhz);
    // Emitted when the user drags the frequency scale bar to change bandwidth.
    void bandwidthChangeRequested(double newBandwidthMhz);
    // Band/segment zoom: the connected backend handles radio flags or native span.
    void bandZoomRequested();
    void segmentZoomRequested();
    // Emitted when the user drags the waterfall to pan the center frequency.
    void centerChangeRequested(double newCenterMhz);
    // Emitted when waterfall pan-dragging pauses or ends. Remote waterfall
    // providers use this to avoid resetting their stream on every drag step.
    void panDragSettled(double centerMhz, double bandwidthMhz);
    // Emitted when zoom/range interaction pauses or ends. Remote waterfall
    // providers use this to avoid resetting their stream on every zoom step.
    void frequencyRangeSettled(double centerMhz, double bandwidthMhz);

    // Emitted when a gesture that was suppressing inbound pan geometry has
    // released and a value was suppressed while it ran. The owner should
    // re-push the authoritative pan centre/bandwidth; the widget deliberately
    // does not replay the suppressed value (it may be a stale echo).
    void panGeometryResyncNeeded();
    // Emitted when the user drags a filter edge to resize the passband.
    void filterChangeRequested(int lowHz, int highHz);
    // Emitted when the user adjusts the dBm scale (drag or arrows).
    void dbmRangeChangeRequested(float minDbm, float maxDbm);
    void dbmRangeDragFinished(float minDbm, float maxDbm);
    // Recover clipped encoder endpoints without moving the presentation axis.
    void radioDbmHeadroomRecoveryRequested(float lowerHeadroomDb, float upperHeadroomDb);
    void noiseFloorPositionResolved(int pos);
    void dssFloorDepthResolved(int dB);
    void waterfallLineDurationChangeRequested(int ms);
    void kiwiSdrDisplaySourceRequested(bool kiwi);
    // TNF signals
    void tnfCreateRequested(double freqMhz);
    void tnfMoveRequested(int id, double newFreqMhz);
    void tnfRemoveRequested(int id);
    void tnfWidthRequested(int id, int widthHz);
    void tnfDepthRequested(int id, int depthDb);
    void tnfPermanentRequested(int id, bool permanent);
    void sliceCreateRequested(double freqMhz);
    void sliceCloseRequested(int sliceId);
    void propForecastClicked();  // click on K/A/SFI overlay text
    void sliceTuneRequested(int sliceId, double freqMhz);
    void popOutRequested(bool popOut);  // true=float, false=dock
    void sliceTxRequested(int sliceId);
    void centerLockRequested(int sliceId, bool locked);
    // Operator clicked the Lock view button (MainWindow persists the choice and
    // clears Center Lock on this pan).
    void viewLockToggled(bool locked);
    void sliceLinkRequested(int aSliceId, int bSliceId, bool on);
    // Emitted when FFT bin-mapping dimensions change so MainWindow can re-push
    // xpixels/ypixels to the radio (#1511).
    void dimensionsChanged(int w, int h);
    // Spot signals
    void spotAddRequested(double freqMhz, const QString& callsign,
                          const QString& comment, int lifetimeSec,
                          bool forwardToCluster);
    void spotRemoveRequested(int spotIndex);

protected:
#ifdef AETHER_GPU_SPECTRUM
    void initialize(QRhiCommandBuffer* cb) override;
    void render(QRhiCommandBuffer* cb) override;
    void releaseResources() override;
    QSize fullFrameTextureSize() const;
    // Shadows QRhiWidget::renderTarget() so all SpectrumWidget TUs (including
    // SpectrumWidget_TimeMarkers.cpp) resolve to our color-only render target
    // once setAutoRenderTarget(false) drops the unused DepthStencil buffer.
    QRhiRenderTarget* renderTarget() const {
        return m_colorOnlyRt
            ? static_cast<QRhiRenderTarget*>(m_colorOnlyRt)
            : QRhiWidget::renderTarget();
    }
#else
    void paintEvent(QPaintEvent* event) override;
#endif
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    bool event(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void leaveEvent(QEvent* event) override;

public:
    void showAddSpotDialog(double freqMhz);

    // Starstruck easter egg: Ctrl+Shift+A toggles the panadapter pan-drag sound.
    static void toggleStarstruckMode();

private:
    // The one builder behind showInterlockNotification, showTxFilterNotification
    // and showNoticeCard. The three differ only in how they choose the id and
    // the title; everything a warning card IS -- dismissible, Warning tone, a
    // floor of 1 ms -- is decided here once.
    void raiseWarningCard(const QString& id, const QString& title,
                          const QString& detail, int durationMs,
                          const QVector<PanadapterOverlayAction>& actions);
    // Shared body for setSpotMarkersOnPan / loadSpotMarkersOnPan: flips
    // m_spotMarkersOnPan, clears hover/hit state on false, marks overlay
    // dirty. Returns true if the value changed. (#5711)
    bool applySpotMarkersOnPan(bool on);
    void setFrequencyRangeInternal(double centerMhz, double bandwidthMhz,
                                   bool animateSmallNudges, bool confirmedObservation = false);
    double effectiveGridStepMhz(int widgetWidth) const;
    void drawGrid(QPainter& p, const QRect& r);
    void drawSpectrum(QPainter& p, const QRect& r);
    void drawSliceMarkers(QPainter& p, const QRect& specRect, const QRect& wfRect);
    struct DssDepthBand {
        QPolygonF polygon;
        QColor frontColor;
        QColor backColor;
    };
    struct DssDepthLine {
        QLineF line;
        QColor frontColor;
        QColor backColor;
        qreal width{1.0};
    };
    struct DssDepthGeometry {
        QVector<DssDepthBand> bands;
        QVector<DssDepthLine> lines;
        QLineF firstProjection;
        bool hasFirstProjection{false};
    };
    DssDepthGeometry buildDssDepthGeometry(const QRect& specRect,
                                           float floorDbm) const;
    void drawDssDepthGeometry(QPainter& painter,
                              const DssDepthGeometry& geometry) const;
    // Draw each flag's SmartMTR extremes value labels on top of the slice markers.
    void drawSmartMtrValueLabels(QPainter& p);
    void drawOffScreenSlices(QPainter& p, const QRect& specRect);
    void drawBandPlan(QPainter& p, const QRect& specRect);
    // wfRect is the waterfall band the notch is optionally extended into; pass
    // an empty rect (or leave it defaulted) where there is no waterfall to
    // paint, e.g. a pan rendered without one.
    void drawTnfMarkers(QPainter& p, const QRect& specRect,
                        const QRect& wfRect = QRect());
    void drawSpotMarkers(QPainter& p, const QRect& specRect);
    void drawWsjtxMarkers(QPainter& p, const QRect& specRect, const QRect& wfRect);
    void drawSwrSweep(QPainter& p, const QRect& specRect);
    void drawAutoSqlFloor(QPainter& p, const QRect& specRect);
    void drawSquelchLine(QPainter& p, const QRect& specRect);
    void updateAutoSquelchFromBins(const QVector<float>& binsDbm);
    QRect leftOccludedRect() const;
    void showSpotClusterPopup(const SpotCluster& cluster, const QPoint& globalPos);
    const TnfMarker* tnfMarkerById(int id) const;
    QColor tnfColor(const TnfMarker& tnf) const;
    QColor tnfFillColor(const TnfMarker& tnf) const;
    QColor tnfLineColor(const TnfMarker& tnf) const;
    int  tnfAtPixel(int x, int preferredId = -1) const;
    bool sliceCursorShapeAt(const QPoint& localPos, Qt::CursorShape& shape) const;
    bool spectrumDefaultsToCrosshairAt(const QPoint& localPos) const;
    void installVfoCursorEventFilter(VfoWidget* widget);
    void setVfoCursorOverride(Qt::CursorShape shape);
    void clearVfoCursorOverride();
    void applyActiveVfoZOrder();
    void repositionVfoFlags(const QRect& specRect);
    void placeVfoFlags(const QRect& specRect);
    // Where the flags sit, for the passband drawn around them.
    QVector<QRect> m_vfoFlagAreas;
    bool m_passbandCutByFlag{false};  // #3617 — shared flag positioner
    void setSpectrumCursor(Qt::CursorShape shape);
    void updateTrackedCursorState(const QPoint& localPos, bool insideWidget);
    void updateTnfHoverPopup();
    void drawWaterfall(QPainter& p, const QRect& r);
    void createFpsMeterLabels();
    void updateFpsMeterLabels();
    void updateFpsMeterSyncStatsLabel(bool force = false);
    void positionFpsMeterLabels();
    void positionZoomButtons();
    void drawFreqScale(QPainter& p, const QRect& r);
    double frequencyCanvasFractionAtGlobal(const QPointF& globalPosition) const;
    // Zoom the pan by a bandwidth multiplier, pinning the frequency under
    // globalPosition to its pixel. Shared by the macOS trackpad pinch
    // (QNativeGestureEvent, ZoomNativeGesture) and the touch pinch
    // (QPinchGesture) paths in event(). Returns true (the event is consumed)
    // whether the zoom applied or was clamped at a bandwidth limit.
    bool applyAnchoredZoom(double bandwidthFactor, const QPointF& globalPosition);
    void drawDbmScale(QPainter& p, const QRect& specRect);
    // Shared strip chrome (background, border, ref-adjust arrows) for both the
    // 2D linear dBm scale and the 3D stacked-trace amplitude scale, so the
    // strip's geometry and click targets are identical in either render mode.
    void drawDbmScaleChrome(QPainter& p, const QRect& specRect);
    // Shared full-height LINEAR dBm tick labels: topDbm at specRect.top(),
    // topDbm-rangeDb at the baseline, evenly spaced.
    void drawDbmScaleLabels(QPainter& p, const QRect& specRect,
                            float topDbm, float rangeDb);
    // Full-height dBm amplitude reference for 3D stacked-trace mode. It follows
    // the floor anchor and scale span; perspective means individual history rows
    // do not share a single pixel-exact y-axis.
    void drawDbmScale3D(QPainter& p, const QRect& specRect, float floorDbm);
    void drawTimeScale(QPainter& p, const QRect& wfRect);
    void drawConnectionAnimation(QPainter& p, const QRect& contentRect);
    void positionPanadapterMessageOverlay();
    void raisePanadapterMessageOverlay();
    void applySettledResizeBuffers();
    int waterfallStripWidth() const;
    QRect waterfallLiveButtonRect(const QRect& wfRect) const;
    QRect waterfallTimeScaleRect(const QRect& wfRect) const;
    void ensureWaterfallHistory();
    quint64 waterfallPaletteToken() const;
    void paintWaterfallRowsFromHistory(double centerMhz, double bandwidthMhz,
                                       int writeRowOrigin,
                                       WaterfallPipelineMode pipelineMode);
    void recolorWaterfallViewport();
    void rebuildWaterfallViewport();
    void rebuildWaterfallViewportForFrame(double centerMhz, double bandwidthMhz);
    void rebuildDssViewportFromHistory();
    void rebuildDssViewportFromHistoryForFrame(double centerMhz, double bandwidthMhz);
    void setWaterfallLive(bool live);
    void startWaterfallScrollAnimation(float distanceRows = 1.0f);
    void stopWaterfallScrollAnimation();
    void resetWfBlankerState();
    float waterfallScrollProgressRows() const;
    float waterfallPresentationMsPerRow() const;
    float waterfallTimeScaleMsPerRow() const;
    void observeKiwiSdrWaterfallCadence(qint64 rowTimestampMs);
    void resetKiwiSdrWaterfallCadence();
    bool flexDssFftScaleSettling() const;
    void handleWaterfallFrequencyFrameChange(double oldCenterMhz,
                                             double oldBandwidthMhz,
                                             double newCenterMhz,
                                             double newBandwidthMhz);
    // The waterfall shader maps each row through its own frequency frame. The
    // one predicate for both the shader flag and the view-frame decision.
    bool waterfallRowFramesReady() const;
    // Brings the waterfall/3D rows to a new view frame by the cheapest correct
    // route for the active pipeline (see waterfallViewFrameAction()).
    void applyWaterfallViewFrameChange(double oldCenterMhz,
                                       double oldBandwidthMhz,
                                       double newCenterMhz,
                                       double newBandwidthMhz);
    bool updateFrequencyPreview(double oldCenterMhz, double oldBandwidthMhz,
                                double newCenterMhz, double newBandwidthMhz);
    void scheduleFrequencyPreviewFrame();
    void commitFrequencyPreview();
    void clearFrequencyPreview();
    bool frequencyPreviewAvailable() const;
    void requestFrequencyRangeChange(double centerMhz, double bandwidthMhz,
                                     bool force = false);
    void applyPanDragCenter(double newCenterMhz, bool force);
    void beginPanDrag(const QMouseEvent& press);
    void endPanDrag();
    void endBandwidthDrag();
    void discardSpanGesture();
    void schedulePanDragDeferredUpdate();
    void schedulePanDragSettleUpdate();
    void scheduleFrequencyRangeSettleUpdate(double centerMhz, double bandwidthMhz);
    void finishFrequencyRangeSettleUpdate();
    // Deep-copies its DssRenderer on copy but stays a cheap pointer move on
    // move, so WaterfallStreamState keeps the value semantics QHash's
    // copy-on-write detach expects: relocating entries on rehash never
    // aliases two profile states onto one DssRenderer the way a bare
    // shared_ptr<DssRenderer> would. Const accessors also restore the const
    // propagation a raw shared_ptr member loses through
    // `const WaterfallStreamState&`.
    class DeepCopyDssPtr {
    public:
        DeepCopyDssPtr() = default;
        DeepCopyDssPtr(const DeepCopyDssPtr& other)
            : m_ptr(other.m_ptr
                ? std::make_shared<DssRenderer>(*other.m_ptr)
                : nullptr) {}
        DeepCopyDssPtr(DeepCopyDssPtr&&) noexcept = default;
        DeepCopyDssPtr& operator=(const DeepCopyDssPtr& other) {
            m_ptr = other.m_ptr
                ? std::make_shared<DssRenderer>(*other.m_ptr)
                : nullptr;
            return *this;
        }
        DeepCopyDssPtr& operator=(DeepCopyDssPtr&&) noexcept = default;

        bool isNull() const { return !m_ptr; }
        explicit operator bool() const { return m_ptr != nullptr; }
        void reset() { m_ptr.reset(); }
        DssRenderer& ensure() {
            if (!m_ptr) {
                m_ptr = std::make_shared<DssRenderer>();
            }
            return *m_ptr;
        }
        const DssRenderer* get() const { return m_ptr.get(); }

        DssRenderer& operator*() { return ensure(); }
        const DssRenderer& operator*() const {
            static const DssRenderer empty;
            return m_ptr ? *m_ptr : empty;
        }
        DssRenderer* operator->() { return &ensure(); }
        const DssRenderer* operator->() const { return &**this; }

    private:
        std::shared_ptr<DssRenderer> m_ptr;
    };
    struct WaterfallStreamState {
        QImage waterfall;
        QImage waterfallSupplemental;
        int wfWriteRow{0};
        QVector<WaterfallTimeRow> visibleTimeRows;
        QVector<double> visibleRowCenterMhz;
        QVector<double> visibleRowBwMhz;
        QVector<double> visibleSupplementalCenterMhz;
        QVector<double> visibleSupplementalBwMhz;
        WaterfallValue::VisibleRows visibleValues;
        WaterfallHistoryBuffer waterfallHistory;
        WaterfallHistoryBuffer waterfallSupplementalHistory;
        QVector<qint64> historyTimestamps;
        int historyWriteRow{0};
        int historyRowCount{0};
        int historyOffsetRows{0};
        QVector<double> historyRowCenterMhz;
        QVector<double> historyRowBwMhz;
        QVector<double> historySupplementalCenterMhz;
        QVector<double> historySupplementalBwMhz;
        QVector<WaterfallValue::RowScale> historyRowScales;
        bool live{true};
        int rowsSinceRateChange{0};
        QVector<quint8> prevTileLevels;
        QVector<float> kiwiFftTrace;
        QVector<quint8> kiwiFftFallbackSeedMask;
        QVector<float> kiwiLastWaterfallBins;
        double kiwiLastWaterfallCenterMhz{0.0};
        double kiwiLastWaterfallBandwidthMhz{0.0};
        bool kiwiLastWaterfallFrameValid{false};
        // Heap-indirected (#4595): DssRenderer holds ~1.6MB of row buffers, too big
        // for stack-local WaterfallStreamState copies. DeepCopyDssPtr (not shared_ptr)
        // keeps the type copy-constructible for QHash rehash/detach without aliasing
        // between profile states. Always non-null.
        DeepCopyDssPtr dss;
        float kiwiDisplayFloorDbm{-110.0f};
        float kiwiDisplayCeilDbm{-10.0f};
        bool kiwiDisplayRangeValid{false};
        bool kiwiDisplayRangeAutoRange{false};
        float kiwiFftTraceFloorDbm{-1000.0f};
        bool kiwiFftTraceFloorValid{false};
        // Palette the saved RGB rows were rendered with. A parked stream
        // cannot see a Scheme or theme change, so restore compares this
        // against the live token and recolours once instead of on every
        // hidden-source row write.
        quint64 visiblePaletteToken{0};
        bool valid{false};
#ifdef AETHER_GPU_SPECTRUM
        bool wfTexFullUpload{true};
        int wfLastUploadedRow{-1};
        bool dssTexNeedsUpload{true};
        quint64 dssLastUploadedGen{~0ull};
        int dssMeshHeadUploaded{-1};
        quint64 dssMeshRowGenUploaded{~0ull};
#endif
    };
    // #4595: this type is materialized as a stack local by save/restore; keep
    // large fixed buffers behind indirection so this can't silently regress.
    static_assert(sizeof(WaterfallStreamState) < 16 * 1024);
    void clearCurrentWaterfallRows();
    void resetKiwiSdrWaterfallDisplayRange();
    void resetCurrentWaterfallRowsForSize(const QSize& waterfallSize,
                                          const QSize& historySize);
    void saveCurrentWaterfallStreamState();
    void restoreCurrentWaterfallStreamState();
    void discardRetainedHistory(WaterfallStreamState& state);
    WaterfallStreamState& activeKiwiWaterfallState();
    const WaterfallStreamState* activeKiwiWaterfallStateConst() const;
    bool beginWaterfallStreamWrite(bool kiwiStream);
    void endWaterfallStreamWrite(bool kiwiStream, bool visibleStream);
    // Exactly one of intensityData and values.primary is set, matching
    // m_wfScrollback.enabled.
    void appendHistoryRow(
        const quint8* intensityData,
        qint64 timestampMs,
        double frameCenterMhz = -1.0,
        double frameBandwidthMhz = -1.0,
        const quint8* supplementalIntensityData = nullptr,
        double supplementalCenterMhz = -1.0,
        double supplementalBandwidthMhz = -1.0,
        const WaterfallValue::RowSamples& values = {});
    void appendDssHistoryRow(const QVector<float>& binsDbm,
                             double frameCenterMhz = -1.0,
                             double frameBandwidthMhz = -1.0,
                             const QVector<float>& supplementalBinsDbm = {},
                             double supplementalCenterMhz = 0,
                             double supplementalBandwidthMhz = 0,
                             bool preserveInput = false);
    void appendDssWaterfallRow(const QVector<float>& binsDbm,
                               double frameCenterMhz = -1.0,
                               double frameBandwidthMhz = -1.0,
                               bool updateLiveSurface = true,
                               const QVector<float>& supplementalBinsDbm = {},
                               double supplementalCenterMhz = -1.0,
                               double supplementalBandwidthMhz = -1.0,
                               bool preserveInput = false);
    void appendLatestDssWaterfallRow(double frameCenterMhz = -1.0,
                                     double frameBandwidthMhz = -1.0);
    QVector<float> buildNativeDssSupplementalRow(
        const QVector<float>& tileIntensity,
        double tileLowMhz,
        double tileHighMhz, bool sameSpectrumScale = false) const;
    void pushDssLiveRow(DssRenderer& dss, const QVector<float>& binsDbm,
                        bool hiddenStream, double frameCenterMhz,
                        double frameBandwidthMhz,
                        const QVector<float>& supplementalBinsDbm = {},
                        double supplementalCenterMhz = -1.0,
                        double supplementalBandwidthMhz = -1.0,
                        bool preserveInput = false);
    void retainDssHistoryRow(DssRenderer& dss, const QVector<float>& binsDbm,
                             double centerMhz, double bandwidthMhz,
                             float fallbackDbm,
                             const QVector<float>& supplementalBinsDbm = {},
                             double supplementalCenterMhz = 0,
                             double supplementalBandwidthMhz = 0,
                             bool preserveInput = false);
    float dssHistoryFallbackDbm() const;
    const QVector<float>& remapPreviewDssRow(const QVector<float>& binsDbm,
                                             double frameCenterMhz,
                                             double frameBandwidthMhz);
    void resetVisibleWaterfallFrequencyFrames(double centerMhz,
                                              double bandwidthMhz);
#ifdef AETHER_GPU_SPECTRUM
    void prepareWaterfallFrameUpload();
#endif
    // startScrollAnimation: begin the one-row scroll interpolation. Multi-row
    // callers (updateWaterfallRow) pass false and issue a single start() for the
    // whole tile instead of restarting the clock once per appended row.
    void appendVisibleRow(
        const QRgb* rowData,
        double frameCenterMhz = -1.0,
        double frameBandwidthMhz = -1.0,
        bool startScrollAnimation = true,
        const QRgb* supplementalRowData = nullptr,
        double supplementalCenterMhz = -1.0,
        double supplementalBandwidthMhz = -1.0,
        const WaterfallValue::RowSamples& values = {});
    QString wfScrollbackSettingsKey() const;
    void saveWfScrollback();
    void applyWfScrollbackEnabled(bool on);
    WaterfallHistoryBuffer::Format waterfallHistoryFormat() const;
    int minimumWaterfallHistoryRows() const;
    void trimWaterfallHistory();
    void discardParkedWaterfallHistory();
    // Redraw the 16-bit rows after a black level, gain or range change.
    void refreshWaterfallValueLevels();
    WaterfallValue::Controls waterfallValueControls() const;
    WaterfallValue::CodeWindow waterfallValueWindow(
        const WaterfallValue::RowScale& scale) const;
    WaterfallValue::RowScale tileRowScale() const;
    const QVector<QRgb>& waterfallValuePalette() const;
    QVector<WaterfallTimeMarker> visibleWaterfallTimeMarkers(qreal height) const;
    void prepareWaterfallTimeMarkerAtlas(const QVector<WaterfallTimeMarker>& markers);
    void drawWaterfallTimeMarkers(QPainter& painter, const QRect& rect);
#ifdef AETHER_GPU_SPECTRUM
    void prepareWaterfallTimeMarkersGpu(QRhiResourceUpdateBatch* batch, const QRect& rect, const QSize& logicalSize);
    void drawWaterfallTimeMarkersGpu(QRhiCommandBuffer* cb);
    void releaseWaterfallTimeMarkersGpu();
#endif
    int waterfallHistoryCapacityRows() const;
    int maxWaterfallHistoryOffsetRows() const;
    int historyRowIndexForAge(int ageRows) const;
    QString pausedTimeLabelForAge(int ageRows) const;
    void updateWaterfallMsPerRowFromHistory();
    int waterfallFallbackIntervalMs() const;
    int waterfallFallbackTimeoutMs() const;
    int nativeWaterfallFallbackHoldMs(int intervalMs) const;
    void updateNativeWaterfallFallbackState(qint64 nowMs);
    bool pushRxWaterfallFallbackIfDue(const QVector<float>& bins, qint64 nowMs);
    void applyFpsMeterVisibility(bool on);
    void resetFpsMeterWindow();
    void updateFpsMeterValues();
    void recordPanadapterFrame();
    void recordWaterfallFrame(int rows = 1);
    void recordKiwiSdrWaterfallFrame(int rows = 1);
    bool anyDragActive() const;
    void publishPerfDragState() const;

    // Two-pass trimmed-mean noise-floor estimator: pass 1 takes the
    // overall mean across the bins (stride-sampled for speed), pass 2
    // averages only bins ≤ that mean.  Signal peaks inflate the pass-1
    // mean and therefore exclude themselves from pass 2, leaving the
    // flat noise baseline that a human eye reads as the "noise floor"
    // on the scope.
    float estimateNoiseFloorDbm(const QVector<float>& bins) const;

    // Update the smoothed-baseline tracker for the noise-floor auto-
    // adjust path.  Per-frame, asymmetric smoothing (drops follow
    // quickly, rises slowly), with a candidate-state transient filter
    // so brief upward spikes (lightning crashes) don't pull the lock.
    bool updateNoiseFloorBaseline(const QVector<float>& bins, bool forceBaseline);
    float estimateKiwiSdrVisualNoiseFloorDbm(const QVector<float>& bins) const;
    float estimateKiwiSdrTraceFloorDbm(const QVector<float>& bins) const;
    void stabilizeKiwiSdrFftTrace(QVector<float>& bins, bool allowFloorAdapt);
    void updateKiwiSdrSquelchVisualFloor(float floorDbm);
    void pinKiwiSdrManualSquelchLine();
    // Adjust m_refLevel toward the target so the smoothed noise floor
    // sits at m_noiseFloorPosition.  Pans the dB range (keeps span
    // fixed) rather than zooming it (existing zoom-when-floor-moves
    // semantic was jarring — span changes shifted signal visual heights
    // every time the floor drifted).
    void applyNoiseFloorAutoAdjust(qint64 nowMs);
    bool noiseFloorAutoAdjustHeld(qint64 nowMs);
    void recordRenderedTrace(float floorDbm);
    bool flexHeadroomRecoveryAllowed() const;
    bool flexFloorClipAwaitsRecovery() const;
    void armNoiseFloorFastLock(int freshFrames, int snapFrames);
    void moveRefLevelToward(float targetRef, qint64 nowMs);
    void sendNoiseFloorRangeCommand(qint64 nowMs, bool force);
    bool flexInputFloorLooksClipped() const;
    bool requestFlexRadioHeadroom(qint64 nowMs);
    void beginDbmRangeTransition(float oldMinDbm, float oldMaxDbm,
                                 float newMinDbm, float newMaxDbm);
    void clearDbmReleaseRebase(bool forgetFrames = true);
    void armDssZoomFloorSyncAfterSettle();
    void syncDssRangeFromFreshZoomFrame(const QVector<float>& bins);
    // Reset the baseline tracker — called on any input change (zoom,
    // band switch, manual dBm drag) so the next frame re-acquires
    // rather than smooths from a stale value.
    void resetNoiseFloorBaseline();
    void reacquireNoiseFloorLockFromVisibleSource();
    // Re-capture the target frac. Explicit user changes (slider/right dBm bar)
    // can persist; startup/enable/layout refreshes only rebuild transient state.
    void refreshNoiseFloorTarget(bool captureCurrentScale = false, bool persistCapture = false);
    bool captureNoiseFloorTargetFromCurrentScale(bool notify, bool persist);
    // ── Display3DSettings — the 3D view's owned configuration object ───────
    // Principle V: one self-contained, versioned, atomically-written object
    // rather than loose flat keys. Holds the 3D Gain, Span, Tilt and History controls.
    // (3D Floor is per-source and already owned by DisplaySourceTraceSettings.)
    QString display3DSettingsKey() const;
    // FFT Smooth + FFT De-comb: one owned object per pan (Principle V).
    QString fftTraceShapingKey() const;
    void loadFftTraceShaping();
    void saveFftTraceShaping();
    void saveDisplay3DSettings();

    QString displaySourceTraceSettingsKey() const;
    void loadDisplaySourceTraceSettings(int legacyNoiseFloorPosition,
                                        int legacyDssFloorDepth);
    void saveDisplaySourceTraceSettings();
    void setNoiseFloorPositionForSource(bool kiwiSource, int pos, bool persist);
    void restoreNoiseFloorPositionForCurrentSource(bool syncMenu);
    void setDssFloorDepthForSource(bool kiwiSource, float dB, bool persist);
    void restoreDssFloorDepthForCurrentSource(bool syncMenu);

    // Helper: find overlay index for a sliceId, or -1.
    int overlayIndex(int sliceId) const;
    // Helper: find active overlay (or nullptr).
    const SliceOverlay* activeOverlay() const;
    // Composes the shared accessible description from Center Lock + Slice
    // Link state (one description per widget; the setters must not clobber
    // each other's announcement).
    void updateAccessibleStateDescription();
    // Helper: find TX overlay (or nullptr).
    const SliceOverlay* txOverlay() const;
    bool txWaterfallMaskRange(double& lowMhz, double& highMhz) const;
    bool txWaterfallAffectsThisPan() const;
    void beginTxDbmRangeFreeze();
    void endTxDbmRangeFreeze();
    void resetTxDbmRangeFreeze();
    void deferTxDbmRange(float minDbm, float maxDbm);
    void applyDbmRangeImmediate(float minDbm, float maxDbm, bool preserveFrameTransition = false);
    void reprojectBinsToFrozenTxDbmRange(QVector<float>& bins) const;
    void clearWaterfallRows();
    QVector<float> smoothKiwiSdrWaterfallBins(const QVector<float>& bins);
    const QVector<float>& displaySpectrumBins() const;
    // Returns a reference into shared mutable scratch — valid only until the
    // next call. Consume the result before invoking again; never hold two live.
    // `logicalWidthPx` is the logical-pixel width the trace is drawn across,
    // so FFT Smooth's window is the same on screen at any sampling density.
    const QVector<float>& buildFftDisplayTrace(const QVector<float>& bins,
                                               int targetPoints,
                                               int logicalWidthPx) const;
    // FFT De-comb then FFT Smooth, in place on source bins.
    void shapeFftTrace(std::span<float> bins, double hzPerBin, double hzPerPx) const;
    const QVector<float>& noiseFloorAutoLevelBins() const;

    void pushWaterfallRow(const QVector<float>& bins, int destWidth,
                          double tileLowMhz = -1, double tileHighMhz = -1);
    void pushKiwiSdrWaterfallRow(const QVector<float>& bins, int destWidth,
                                 double rowCenterMhz, double rowBandwidthMhz);
    QRgb dbmToRgb(float dbm) const;
    QRgb kiwiSdrLevelToRgb(float level) const;
    QRgb intensityToRgb(float intensity) const;  // for native waterfall tiles
    float dbmToWaterfallLevel(float dbm) const;
    WaterfallLevelMap::Window kiwiSdrWaterfallRange() const;
    float kiwiSdrWaterfallLevel(float level) const;
    float intensityToWaterfallLevel(float intensity, float radioBlackRaw) const;
    QRgb waterfallLevelToRgb(float level) const;
    // The colour a cleared / not-yet-painted waterfall pixel takes: the current
    // palette's floor, not Qt::black. Every preset through Purple is #000000 at
    // t=0, so this is a no-op for them; Glacier is the first palette with a
    // non-black floor.
    QRgb waterfallFloorRgb() const;
    static quint8 encodeWaterfallLevel(float level);
    std::array<QRgb, 256> waterfallHistoryColorLut() const;
    // 3DSS surface colour for a normalised strength s in [0,1] across the stable
    // colour aperture. The full colormap gradient is gamma-shaped by "3D Gain".
    // Shared by the GPU LUT and CPU fallback so both paths colour identically
    // (deliberately NOT dbmToRgb(), whose waterfall black-level window clipped
    // the lower range to black).
    QRgb dssStrengthToRgb(float s) const;

    // 3DSS — rebuild/return the cached perspective surface for the given pixel
    // size (scaleStripPx = transparent frequency-scale strip at the bottom).
    const QImage& buildDssImage(const QSize& px, int scaleStripPx,
                                float floorDbm);
    void pushDssRowForWaterfallStream(bool kiwiStream,
                                      const QVector<float>& binsDbm,
                                      double frameCenterMhz = -1.0,
                                      double frameBandwidthMhz = -1.0,
                                      bool updateLiveSurface = true);
    void resetDssUploadState();
    void refreshDssSurfaceStyle();
    void applyDssStyle(DssRenderer& dss) const;
    // Token folding the dbmToRgb() palette inputs so the 3DSS cache rebuilds
    // when the colour mapping (scheme/gain/floor) changes.
    quint64 dssPaletteToken() const;
    // Source-selected floor anchor (dBm, quantised) for the 3D surface.
    float dssFloorDbm();
    float peekDssFloorDbm() const;
    float kiwiDssPresentationFloorDbm(float fallbackFloorDbm) const;
    // dB span shown above the 3D floor anchor — follows the normal dBm scale,
    // with an upper cap so an excessively wide Flex window cannot flatten it.
    float dssSpanDb() const;

    // Pixel x coordinate for a given frequency in MHz (0 = left edge).
    int mhzToX(double mhz) const;
    // Convert pixel x back to MHz.
    double xToMhz(int x) const;
    // m_bandwidthMhz narrowed by kEdgeTaperFraction when m_edgeTaperEnabled,
    // else the value unchanged. This is the DISPLAY bandwidth (what
    // mhzToX()/xToMhz(), the trace, and the waterfall lay out on screen) --
    // deliberately NOT what gets requested from or reported to the backend,
    // so it must never feed a setPanBandwidth() call or similar (that
    // coupling caused a documented zoom-out regression). Center is
    // unaffected: the crop is symmetric.
    double effectiveBandwidthMhz() const;
    // Central (1 - 2*kEdgeTaperFraction) fraction of bins, or bins unchanged
    // when m_edgeTaperEnabled is false. Pairs with effectiveBandwidthMhz():
    // cropping the bin array here is what
    // lets the trace/waterfall's existing "stretch the whole array across
    // the whole width" pixel math fill the panel with just the cropped
    // range, with no changes to that math itself.
    QVector<float> croppedBinsForDisplay(const QVector<float>& bins) const;

    QVector<float> m_bins;       // raw FFT frame (dBm)
    QVector<float> m_smoothed;   // exponential-smoothed for visual stability
    QVector<quint8> m_fftFallbackSeedMask; // 1 = replace from next real FFT frame
    mutable QVector<float> m_fftDisplaySmoothScratch;
    mutable QVector<float> m_fftDisplayTraceScratch;
    mutable std::vector<double> m_fftSmoothLinearScratch;
    mutable std::unique_ptr<SpectralEnvelope> m_fftDecombEnvelope;
    mutable std::unique_ptr<DecombScratch> m_fftDecombScratch;
    QVector<float> m_kiwiSdrFftTrace;  // Kiwi-derived FFT trace, kept separate from Flex FFT
    QVector<quint8> m_kiwiSdrFftFallbackSeedMask; // 1 = replace from next real Kiwi row
    bool m_shutdownPrepared{false};
    bool m_kiwiSdrWaterfallAvailable{false};
    bool m_kiwiSdrWaterfallActive{false};
    PanadapterMessageOverlay* m_panadapterMessageOverlay{nullptr};
    WaterfallStreamState m_nativeWaterfallState;
    WaterfallStreamState m_kiwiWaterfallState;
    QHash<QString, WaterfallStreamState> m_kiwiProfileWaterfallStates;
    QHash<QString, ObservedWaterfallCadence> m_kiwiWaterfallCadenceByProfile;
    QHash<QString, int> m_kiwiWaterfallRateByProfile;
    // Presentation anchors outlive stream-row resets/rebinds. Motion cadence
    // may reacquire independently; only an explicit rate change relatches time.
    QHash<QString, StablePresentationAnchor> m_kiwiTimeScaleAnchorsByProfile;
    QHash<QString, StablePresentationAnchor> m_kiwiDssFloorAnchorsByProfile;
    // True while the current waterfall state is the operator-visible source.
    // Hidden Flex/Kiwi updates temporarily swap their state into the current
    // fields; instrumentation and retention policy need to distinguish that
    // background work from visible work (#4081).
    bool m_waterfallWriteVisible{true};
    QString m_kiwiSdrWaterfallProfileId;
    QVector<float> m_kiwiSdrLastWaterfallBins;
    double m_kiwiSdrLastWaterfallCenterMhz{0.0};
    double m_kiwiSdrLastWaterfallBandwidthMhz{0.0};
    bool m_kiwiSdrLastWaterfallFrameValid{false};
    float m_kiwiSdrDisplayFloorDbm{-110.0f};
    float m_kiwiSdrDisplayCeilDbm{-10.0f};
    bool m_kiwiSdrDisplayRangeValid{false};
    bool m_kiwiSdrDisplayRangeAutoRange{false};
    float m_kiwiSdrFftTraceFloorDbm{-1000.0f};
    bool m_kiwiSdrFftTraceFloorValid{false};

    double m_centerMhz{14.225};
    double m_bandwidthMhz{0.200};
    // Pan-follow smooth animation (#989): animates m_centerMhz toward the target
    // for small nudges so the VFO widget glides instead of snapping.
    QVariantAnimation* m_panCenterAnim{nullptr};
    double             m_panCenterTarget{14.225};
    double             m_panCenterStart{14.225}; // m_centerMhz at animation start (stale-echo guard)

    // Multi-slice overlays (replaces single m_vfoFreqMhz / m_filterLowHz / etc.)
    QVector<SliceOverlay> m_sliceOverlays;
    bool m_rttyToneCuesSwapped{false};  // #7408, active slice only
    int m_centerLockSliceId{-1};
    // Extent of the last waterfall row applied (see the Q_PROPERTY note).
    double m_lastWfRowLowMhz{std::numeric_limits<double>::quiet_NaN()};
    double m_lastWfRowHighMhz{std::numeric_limits<double>::quiet_NaN()};
    QVector<SliceLinkPair> m_sliceLinkPairs;
    QVector<SliceLinkCandidate> m_sliceLinkCandidates;

    int    m_filterMinHz{-12000};  // per-mode lower bound (active slice)
    int    m_filterMaxHz{12000};   // per-mode upper bound (active slice)
    QString m_mode{"USB"};         // current demod mode (active slice)

    float m_refLevel{-50.0f};       // top of display (dBm)
    float m_dynamicRange{100.0f};   // dB range shown in spectrum (-50 to -150)
    DbmRangeTransition::FrameGuard m_dbmFrameGuard;
    float m_encoderMinDbm{0.0f};
    float m_encoderMaxDbm{0.0f};
    bool m_encoderRangeValid{false};
    int m_encoderYPixels{700};
    quint64 m_encoderRangeGeneration{0};
    quint64 m_dbmRangeWireEpoch{0};
    std::function<bool()> m_dbmRangeCommandEligible;
    qint64 m_encoderRangeChangedMs{0};
    quint64 m_fftFrameSequence{0};
    // The last frame as received, for `get tracedebug <pan> bins`; only
    // updateSpectrum() writes it. See noteTraceGeometryChange().
    SpectrumTraceBins::FrameCapture m_traceCapture;
    quint64 m_renderedFftFrameSequence{0};
    quint64 m_renderedEncoderRangeGeneration{0};
    qint64 m_renderedTraceMs{0};
    float m_renderedRefLevelDbm{0.0f};
    float m_renderedDynamicRangeDb{0.0f};
    float m_renderedFloorDbm{-1000.0f};
    bool  m_resetFftSmoothingOnNextFrame{false};
    bool  m_pendingDbmRangeEcho{false};
    bool  m_pendingDbmRangeEchoFromAutoFloor{false};
    bool  m_emittingDssZoomFloorDbmRange{false};
    qint64 m_pendingDbmRangeEchoStartMs{0};
    qint64 m_dbmReleaseRebaseUntilMs{0};
    float m_dbmReleasePreviewOldMinDbm{0.0f};
    float m_dbmReleasePreviewOldMaxDbm{0.0f};
    float m_dbmReleasePreviewNewMinDbm{0.0f};
    float m_dbmReleasePreviewNewMaxDbm{0.0f};
    float m_pendingMinDbm{0.0f};
    float m_pendingMaxDbm{0.0f};

    // Two-pass trimmed-mean noise floor (dBm), EMA-smoothed across ~20 frames.
    // -1000 = cold start (not yet measured).
    float m_measuredNoiseFloorDbm{-1000.0f};
    float m_adaptiveMarkerFloorDbm{-1000.0f}; // floor at the last adaptive-marker repaint

    // Noise floor auto-adjust
    bool  m_noiseFloorEnable{false};
    // Defaults true so every existing backend is unaffected; only a backend
    // that opts out (RadioCapabilities::radioOwnsDbmScale=false) disarms.
    bool  m_radioOwnsDbmScale{true};
    // Mirrors RadioCapabilities::panBinsAbsolute(), and defaults FALSE for the
    // same reason it does there: the gate is an OR and m_radioOwnsDbmScale
    // above already defaults true, so this default changes nothing on its own.
    bool  m_panBinsAbsolute{false};
    int   m_noiseFloorPosition{75};  // 1=top, 99=bottom
    int   m_flexNoiseFloorPosition{75};
    int   m_kiwiNoiseFloorPosition{75};
    int   m_noiseFloorFrameCount{0};
    // Noise-floor auto-adjust state machine (per-frame baseline tracker
    // with asymmetric smoothing + transient rejection — keeps the floor
    // visually pinned at m_noiseFloorPosition without chasing lightning
    // crashes).
    bool   m_noiseFloorBaselineValid{false};
    bool   m_noiseFloorTargetValid{false};
    float  m_noiseFloorBaselineDbm{-1000.0f};
    float  m_noiseFloorTargetFrac{0.75f};
    qint64 m_noiseFloorLastSampleMs{0};
    qint64 m_noiseFloorLastMotionMs{0};
    qint64 m_noiseFloorLastCommandMs{0};
    qint64 m_noiseFloorScaleSettlingUntilMs{0};
    qint64 m_noiseFloorAutoAdjustHoldUntilMs{0};
    float  m_noiseFloorLastCommandRef{-1000.0f};
    bool   m_noiseFloorCandidateValid{false};
    float  m_noiseFloorCandidateDbm{-1000.0f};
    qint64 m_noiseFloorCandidateStartMs{0};
    int    m_noiseFloorCandidateFrames{0};
    int    m_noiseFloorFreshFrameCount{0};
    int    m_noiseFloorFastLockFrames{0};
    NoiseFloorReacquisition m_noiseFloorReacquisition;

    // Percentile EWMA used for the amber floor overlay line and auto-squelch.
    // Tracked separately from m_measuredNoiseFloorDbm (two-pass trimmed mean)
    // so the auto-adjust display feature and auto-squelch are independent.
    // Squelch threshold overlay lines. Flex and KiwiSDR keep independent
    // state because they can be controlled from different receive surfaces.
    bool  m_flexSquelchLineRequested{false};
    bool  m_flexSquelchLineVisible{false};
    int   m_flexSquelchLevel{0};
    std::optional<SquelchLevelScale> m_squelchScale;
    bool  m_kiwiSdrSquelchLineVisible{false};
    int   m_kiwiSdrSquelchLevel{0};
    bool  m_kiwiSdrSquelchLineFloorRelative{false};
    float m_kiwiSdrSquelchLiveFloorDbm{-999.0f};
    float m_kiwiSdrSquelchPinnedFloorDbm{-999.0f};
    bool  m_kiwiSdrSquelchPinnedFloorValid{false};
    float m_kiwiSdrSquelchPinnedThresholdDbm{-999.0f};
    bool  m_kiwiSdrSquelchPinnedThresholdValid{false};
    float m_kiwiSdrSquelchPinnedDisplayNorm{-1.0f};
    bool  m_kiwiSdrSquelchPinnedDisplayNormValid{false};
    bool  m_kiwiSdrSquelchMeterFloorValid{false};
    QVector<float> m_kiwiSdrSquelchMeterSamples;
    QTimer* m_squelchLineHideTimer{nullptr}; // auto-hides yellow line 3 s after enable/adjust (manual SQL only)
    bool  m_autoSquelchFloorVisible{true};
    bool  m_autoSquelchEnabled{false};
    float m_sqlNoiseFloorDbm{-999.0f};  // auto-squelch own two-pass trimmed-mean EWMA
    // dBm above noise floor for auto-squelch suggestion (5-20, default 10)
    int   m_autoSqlMarginDb{10};
    int   m_lastAutoSquelchLevel{-1};    // dedup — only emit when level changes

    // Tuning step size for click-snap and wheel scroll (Hz)
    int m_stepHz{100};
    int m_scrollAccum{0};   // trackpad pixel scroll accumulator (macOS)
    int m_angleAccum{0};    // mouse wheel angle accumulator (#390)
    qint64 m_lastWheelMs{0}; // debounce: timestamp of last accepted wheel step

    // Starstruck easter egg (Ctrl+Shift+A) — shared across all instances
    static bool s_starstruckMode;
    static QSoundEffect* s_starstruckSound;
    static void ensureStarstruckSoundLoaded();

    // Panadapter bandwidth zoom limits (MHz), set per-radio model
    double m_minBwMhz{0.010};   // 10 kHz default
    double m_maxBwMhz{5.400};   // safe default for unknown radios

    // ── FFT display controls (radio-side via "display pan set") ──────────
    int   m_panIndex{0};             // per-pan settings index (0, 1, 2, 3)
    int   m_fftAverage{0};           // 0=off, 1-10 frames
    bool  m_fftWeightedAvg{false};
    int   m_fftFps{25};
    float m_fftFillAlpha{0.70f};     // client-side fill opacity (0-1)
    QColor m_fftFillColor{0x00, 0xe5, 0xff};  // client-side fill color (default cyan)
    QColor m_fftLineColor{0x00, 0xe5, 0xff};  // client-side trace line color (default cyan)
    bool m_fftHeatMap{true};        // true = intensity heat map, false = solid color
    bool m_showGrid{true};          // false = hide grid lines
    int  m_freqGridSpacingKhz{0};   // 0=Auto, or 1/2/5/10/25/50/100 kHz (#1390)
    int  m_freqScaleFontPt{8};      // freq-scale label size, 8..14 pt (#3501)
    float m_fftLineWidth{1.0f};     // spectrum trace width in pixels (RFC #5561)
    int   m_fftSmoothing{0};        // FFT Smooth half-width, logical px (0 = off)
    int   m_fftDecombHz{0};         // FFT De-comb width, Hz (0 = off)

    // ── Waterfall display controls (radio-side via "display panafall set") ─
    int   m_wfColorGain{50};         // 0-100, maps intensity to color range
    int   m_wfBlackLevel{15};        // 0-125, intensity floor (below = black)
    bool  m_wfAutoBlack{true};
    // Auto-black offset (0-100). 50 → no offset (today's behaviour); <50
    // pushes the threshold above the noise floor (darker waterfall); >50
    // pulls it below (lighter).  Stored separately from m_wfBlackLevel so
    // toggling AUTO swaps between the two without losing either value.
    int   m_wfAutoBlackOffset{50};
    // Auto-black source INTENT: false = client-side noise-floor estimate
    // (default, legacy look); true = the radio's per-tile auto-black level.
    // Persisted; masked at use by m_radioSideAutoBlackAvailable below.
    bool  m_wfAutoBlackRadioSide{false};
    // Whether the attached radio computes a black level at all. Permissive
    // default, like every other capability gate: nothing is attached yet, so
    // there is nothing to be honest about. NEVER persisted — see
    // effectiveWfAutoBlackRadioSide(). (#4606)
    bool  m_radioSideAutoBlackAvailable{true};
    WfColorScheme m_wfColorScheme{WfColorScheme::Default};
    // Palette the visible RGB rows currently hold. Diverges from the live
    // token only while a stream is parked (see WaterfallStreamState) or a
    // palette refresh is deferred behind a frequency preview.
    quint64 m_wfVisiblePaletteToken{0};

    // 3DSS — perspective stacked-trace render mode. m_dss owns the rolling
    // history + cached surface image; consumed by both the CPU and GPU paths.
    SpectrumRenderMode m_spectrumRenderMode{SpectrumRenderMode::Mode2D};
    // GUI-thread only: pushRow() (updateSpectrum / updateKiwiSdrWaterfallRow) and
    // the renderGpuFrame/paint reads all run on the GUI thread, so m_dss needs no
    // lock. Do NOT call pushRow() from a worker/audio thread without adding one.
    DssRenderer   m_dss;
    // 3DSS height anchor: the measured noise floor maps this many dB below the
    // trace baseline. A few dB negative lifts the noisy floor carpet (with its
    // own colour) up off the baseline so you see floor -> peak, not just crests.
    float m_dssFloorOffsetDb{-6.0f};
    float m_flexDssFloorDepth{6.0f};
    float m_kiwiDssFloorDepth{6.0f};
    int   m_dssGain{70};   // 3DSS colour floor 0-100 (gamma of palette lookup)
    // 3DSS wedge close-in 0-100 (see setDssRowSpan). Defaults to 100 -- fully
    // ON -- by deliberate product decision, not by omission: three reviewers
    // read 0 as the safer default since it is the reference rendering. The
    // control is buried in the Display overlay's 3D VIEW section, so shipping
    // it off would mean most operators never discover the feature exists.
    // Anyone who wants the classic trapezoid has a labelled slider; anyone who
    // does not know to look gets the intended view. Do not flip this to 0
    // without also solving the discoverability side.
    int   m_dssRowSpanPct{100};
    int   m_dssTiltPct{DssRenderer::kDefaultTiltPct};
    int   m_dssHistoryPct{DssRenderer::kMinHistoryPct};
    float m_dssFloorAnchorDbm{-1000.0f};
    bool  m_dssFloorAnchorValid{false};
    DssZoomFloorSyncGate m_dssZoomFloorSync;
    // Earliest time an armed zoom sync may accept a frame. The radio needs
    // ~100-300 ms to switch bandwidth; frames before this still carry the
    // pre-zoom encoding.
    qint64 m_dssZoomFloorSyncNotBeforeMs{0};
    qint64 m_lastDssRadioHeadroomRequestMs{0};
    // The radio can briefly deliver FFT packets encoded with the old y_pixels
    // after acknowledging a new height. Keep those rows out of retained 3D
    // history; the live 2D trace and waterfall continue normally.
    qint64 m_flexDssFftScaleSettlingUntilMs{0};
    // Consumed by BOTH the GPU mesh and the CPU fallback surface, so these stay
    // outside the AETHER_GPU_SPECTRUM block below — the CPU paint path needs them
    // even when GPU spectrum rendering is disabled (older Qt / -DAETHER_GPU_SPECTRUM=OFF).
    float m_dssZCurve{0.70f};               // <1 expands the floor band (more floor)
    static constexpr int kDssMaxW = 1024;   // 3DSS surface texture/image caps
    static constexpr int kDssMaxH = 512;

    float m_autoBlackThresh{145.0f}; // client-side auto-black: tracked noise floor
    // Radio's per-tile auto-black level (raw uint16). Preferred over the client
    // estimate when non-zero; matches FlexLib's auto-level pipeline.
    float m_radioAutoBlackRaw{0.0f};
    int   m_wfLineDuration{100};     // 1..100 waterfall RATE (core/WaterfallRate.h)
    bool  m_wfRateShapedLocally{false};

    // Waterfall colour range for FFT-derived fallback (dBm).
    float m_wfMinDbm{-130.0f};
    float m_wfMaxDbm{-50.0f};

    // Scrolling waterfall image (Format_RGB32)
    int m_wfTimeMarkerSeconds{0};
    qint64 m_wfIncomingTimestampMs{0};
    QVector<WaterfallTimeRow> m_wfVisibleTimeRows;
    QImage m_wfTimeMarkerAtlas;
    QFont m_wfTimeMarkerAtlasFont;
    QVector<qint64> m_wfTimeMarkerLabels;
    bool m_wfTimeMarkerAtlasDirty{true};
    int m_wfTimeMarkerLabelHeight{0};
    QImage m_waterfall;
    // Same ring topology as m_waterfall. Native FLEX tiles are rasterized over
    // their full (wider) frequency frame here; the primary viewport row wins
    // wherever it has coverage.
    QImage m_waterfallSupplemental;
    int    m_wfWriteRow{0};  // ring buffer: next row to write (newest at top)
    // A received row appears immediately, then the viewport advances it by one
    // row over the observed row interval. This changes display position only;
    // the retained radio rows remain discrete and authoritative.
    QTimer* m_waterfallScrollTimer{nullptr};
    QElapsedTimer m_waterfallScrollClock;
    QElapsedTimer m_lastFftFrameClock;  // last ingested FFT frame (#6883)
    float m_waterfallScrollDistanceRows{1.0f};
    // Per-visible-row frequency frame, indexed by the physical waterfall ring
    // row. The GPU uses this to place each row in the current viewport without
    // flattening the entire live texture into one pan/zoom frame.
    QVector<double> m_wfVisibleRowCenterMhz;
    QVector<double> m_wfVisibleRowBwMhz;
    QVector<double> m_wfVisibleSupplementalCenterMhz;
    QVector<double> m_wfVisibleSupplementalBwMhz;
    // The 16-bit form of the visible rows, at the same ring positions. Empty
    // while scrollback is on.
    WaterfallValue::VisibleRows m_wfVisibleValues;
    mutable QVector<QRgb> m_wfValuePalette;
    mutable quint64 m_wfValuePaletteToken{0};
    WaterfallScrollback::Settings m_wfScrollback;
    WaterfallHistoryBuffer m_waterfallHistory;
    WaterfallHistoryBuffer m_waterfallSupplementalHistory;
    QTimer* m_resizeBufferSettleTimer{nullptr};
    quint64 m_resizeEventCount{0};
    quint64 m_resizeBufferCommitCount{0};
    quint64 m_resizeFrameHoldCount{0};
    quint64 m_resizePreviewFrameCount{0};
    qint64 m_resizeBufferCommitLastNs{0};
    qint64 m_resizeBufferCommitMaxNs{0};
    QSize  m_resizePresentationSize;
    QSize  m_waterfallStreamSizeHint;
    QSize  m_waterfallHistoryStreamSizeHint;
    QVector<qint64> m_wfHistoryTimestamps;
    int    m_wfHistoryWriteRow{0};
    int    m_wfHistoryRowCount{0};
    int    m_wfHistoryOffsetRows{0};
    // Rows kept to redraw the tallest waterfall this widget has had.
    mutable int m_wfRedrawRows{0};
    // Per-row frequency frame: each history row records the center/bandwidth it
    // was captured at (parallel to m_wfHistoryTimestamps). Pixel history is a
    // lazy, chunked ring rather than an eager RGB32 image: 8-bit levels with
    // scrollback on, 16-bit values (scaled by m_wfHistoryRowScales) with it off.
    // rebuildWaterfallViewport remaps and colorizes only visible rows.
    QVector<double> m_wfHistoryRowCenterMhz;
    QVector<double> m_wfHistoryRowBwMhz;
    QVector<double> m_wfHistorySupplementalCenterMhz;
    QVector<double> m_wfHistorySupplementalBwMhz;
    QVector<WaterfallValue::RowScale> m_wfHistoryRowScales;
    bool   m_wfLive{true};
    bool   m_draggingTimeScale{false};
    bool   m_draggingTimeScaleRate{false};
    int    m_timeScaleDragStartY{0};
    int    m_timeScaleDragStartOffsetRows{0};
    int    m_timeScaleDragStartRatePercent{1};

    // True while native waterfall tile data (PCC 0x8004) is arriving on the
    // expected cadence.  RX uses paced FFT-derived rows only as a stale-native
    // fallback so slow requested waterfall rates do not look falsely timed out.
    bool m_hasNativeWaterfall{false};
    WaterfallPanFilter m_wfPanFilter;
    qint64 m_lastNativeTileMs{0};    // timestamp of last native tile (for fallback)
    bool m_waterfallFallbackActive{false};
    qint64 m_nextFallbackWaterfallRowMs{0};
    // Before the first native tile, or after a rate change, hold fallback
    // briefly so fast previews do not flash FFT rows while native data catches up.
    qint64 m_nativeWaterfallFallbackHoldUntilMs{0};
    QVector<quint8> m_prevTileLevels;  // previous normalized row for interpolation

    static constexpr float SMOOTH_ALPHA    = 0.35f;
    // Fraction of the panadapter area (above freq scale) used for spectrum
    float m_spectrumFrac{0.40f};
    // Height of the frequency scale bar at the default 8 pt label size.
    // Use freqScaleH() in layout code — it grows with the user's label
    // font so larger text never clips (#3501).
    static constexpr int   FREQ_SCALE_H    = 20;
    int freqScaleH() const;
    // Height of the draggable divider between FFT and freq scale
    static constexpr int   DIVIDER_H       = 4;
    // Divider drag state
    bool m_draggingDivider{false};
    // Bandwidth drag state (freq scale bar)
    bool m_draggingBandwidth{false};
    int  m_bwDragStartX{0};
    double m_bwDragStartBw{0.0};
    double m_bwDragAnchorMhz{0.0};
    double m_bwDragAnchorFraction{0.0};
    bool m_panGeometryConfirmationRequired{false};
    bool m_frequencyRangeSettlePending{false};
    bool m_frequencyRangePendingValid{false};
    double m_frequencyRangePendingCenterMhz{0.0};
    double m_frequencyRangePendingBandwidthMhz{0.0};
    QTimer* m_frequencyRangeSettleTimer{nullptr};
    QTimer* m_frequencyRangeCommandTimer{nullptr};
    QTimer* m_dssZoomFloorSyncTimer{nullptr};
    QElapsedTimer m_frequencyRangeCommandClock;
    FrequencyRangeCommandThrottle m_frequencyRangeCommandThrottle;
    quint64 m_frequencyRangeCommandCount{0};
    bool m_frequencyPreviewActive{false};
    bool m_waterfallPaletteRefreshPending{false};
    double m_frequencyPreviewBaseCenterMhz{0.0};
    double m_frequencyPreviewBaseBandwidthMhz{0.0};
    double m_frequencyPreviewTargetCenterMhz{0.0};
    double m_frequencyPreviewTargetBandwidthMhz{0.0};
    double m_frequencyPreviewOverlayBaseCenterMhz{0.0};
    double m_frequencyPreviewOverlayBaseBandwidthMhz{0.0};
    quint64 m_frequencyPreviewUpdateCount{0};
    quint64 m_frequencyPreviewPresentCount{0};
    quint64 m_frequencyPreviewCommitCount{0};
    quint64 m_frequencyPreviewNativeVisibleRows{0};
    quint64 m_frequencyPreviewRemappedDssRows{0};
    quint64 m_frequencyPreviewSuppressedViewportRebuilds{0};
    quint64 m_frequencyPreviewOverlayTransformCount{0};
    quint64 m_frequencyPreviewOverlayCommitRefreshCount{0};
    QVector<float> m_frequencyPreviewDssScratch;
    qint64 m_frequencyPreviewCommitLastNs{0};
    qint64 m_frequencyPreviewCommitMaxNs{0};
    // Waterfall pan drag state
    bool m_draggingPan{false};
    bool m_panDragFromTouch{false};
    int  m_panDragStartX{0};
    double m_panDragStartCenter{0.0};
    double m_panDragWaterfallFrameCenterMhz{0.0};
    double m_panDragLastCommandCenterMhz{0.0};
    double m_panDragPendingCenterMhz{0.0};
    bool m_panDragPendingCenterValid{false};
    bool m_panDragDeferredUpdateScheduled{false};
    QElapsedTimer m_panDragWaterfallClock;
    QElapsedTimer m_panDragCommandClock;
    QTimer* m_panDragSettleTimer{nullptr};
    // Filter edge drag state
    enum class FilterEdge { None, Low, High };
    FilterEdge m_draggingFilter{FilterEdge::None};
    int m_filterDragStartX{0};      // pixel X at grab time (#764)
    int m_filterDragStartHz{0};     // filter edge Hz at grab time (#764)
    QElapsedTimer m_presentCoalesceClock;   // data-repaint coalescing clock
    // Coalescing window: FFT frames and waterfall rows arrive as
    // separate UDP events, so without coalescing a narrow pan schedules up to
    // ~56 window flushes/s (30 fps FFT + 26 rows/s WF) — over the display's
    // 60 Hz budget once WAVE/meters add theirs, which starves the swapchain
    // drawable pool and blocks the GUI thread in nextDrawable (#3938 class).
    // One present per 16 ms slot keeps every data frame (a trailing update
    // fires at the slot edge) while capping flushes at ~60/s.
    static constexpr int kPresentCoalesceMs = 16;
    bool m_presentPending{false};           // trailing update scheduled
    // Shared cross-pan repaint coalescer (owned by PanadapterStack). QPointer so
    // a teardown reorder can't leave a dangling scheduler here. (#4139)
    QPointer<PanadapterRenderScheduler> m_renderScheduler;
    void coalescedUpdate();                 // update(), coalesced into one present per slot
    // While FFT frames are presenting, a scroll tick, waterfall row or overlay
    // change rides the next one instead of compositing the window on its own
    // (#6883). deferPresentToFft() returns true when it deferred, and arms
    // m_fftPresentWake so the deferred state is still presented if that FFT
    // frame never arrives.
    bool presentNeededBesideFft() const;
    bool deferPresentToFft();
    QTimer* m_fftPresentWake{nullptr};
    // VFO passband drag state (#404)
    bool m_draggingVfo{false};
    int  m_vfoDragOffsetHz{0};  // Hz offset from VFO at grab point (#1120)
    // Edge auto-pan during VFO drag: while the cursor sits in the edge zone this
    // timer drives a pan *velocity* (scaled by edge depth, ramping with hold time)
    // and keeps the slice under the cursor via edgePanTuneRequested, a
    // pan-without-reveal path that doesn't fight revealFrequencyIfNeeded().
    QTimer* m_vfoDragEdgePanTimer{nullptr};
    int  m_vfoDragLastX{0};                 // last cursor X during VFO drag (px)
    int  m_vfoDragEdgeHoldTicks{0};         // ticks held in edge zone (ramp)
    qint64 m_vfoDragPanEchoHoldUntilMs{0};  // ignore stale center echoes briefly after drag

    // Authoritative pan geometry that arrived while a local gesture owned the
    // view. Flex re-echoes pan status continuously, so DROPPING one was
    // harmless — another arrives within milliseconds. A backend that emits
    // geometry only when it CHANGES (edge-triggered, e.g. the HL2's NCO) has no
    // second chance: the drop is permanent and the view stays stuck at the old
    // center while the model, the slice and the waterfall have all moved. Hold
    // the value instead and re-apply once the gesture releases — the inbound
    // half of #4142's "defer, never drop".
    bool    m_deferredRangeValid{false};
    QTimer* m_deferredRangeTimer{nullptr};
    void    cancelPanGeometryRequests();
    void    deferIncomingRange(double centerMhz, double bandwidthMhz);
    void    applyDeferredRangeIfIdle();
    bool m_vfoDragEdgePanDisabled{false};   // AETHER_NO_DRAG_EDGEPAN=1 escape hatch
    // Velocity knobs, env-tunable so the feel can be swept WITHOUT rebuilding:
    //   AETHER_DRAG_EDGEPAN_VMAX     — top speed, % of span width per second
    //   AETHER_DRAG_EDGEPAN_RAMP     — ms held to ramp from 0 → top speed
    //   AETHER_DRAG_EDGEPAN_INTERVAL — timer interval ms (~30 Hz default)
    int  m_edgePanVmaxPctBw{120};
    int  m_edgePanRampMs{600};
    int  m_edgePanIntervalMs{33};
    // Edge zone width as a fraction of widget width (matches the incremental
    // pan-follow trigger margin kIncrementalTriggerEdgeMarginFrac=0.05).
    static constexpr double kVfoDragEdgeZoneFrac = 0.05;
    void driveVfoDragTune(int mx, const char* phase);  // normal in-window tune
    bool updateVfoDragEdgePan(int mx);                 // → true if in edge zone
    void edgePanVelocityStep();                        // timer tick: velocity pan
    // dBm scale strip drag state
    static constexpr int DBM_STRIP_W = 36;  // width of the dBm scale strip
    static constexpr int DBM_ARROW_H = 14;  // height of each arrow button
    bool  m_draggingDbm{false};
    bool  m_draggingDbmRange{false};
    bool  m_draggingDssFloor{false};
    int   m_dbmDragStartY{0};
    float m_dbmDragStartRef{0.0f};
    float m_dbmDragStartRange{0.0f};
    float m_dbmDragStartBottom{0.0f};
    float m_dssFloorDragStartDepth{0.0f};
    // Off-screen slice indicator hit rects (parallel to m_sliceOverlays)
    QVector<QRect> m_offScreenRects;
    int  m_hoveringOffScreenIdx{-1};
    bool m_offScreenSliceCenterPressPending{false};

    // On-screen indicators (WNB, RF Gain)
    bool m_wnbActive{false};
    bool m_wnbUpdating{false};
    int  m_rfGainValue{0};
    QString m_rfGainUnitSuffix{QStringLiteral("dB")};
    int m_rfGainNeutralValue = 0;
    QString m_preampIndicator;
    bool m_wideActive{false};
    QString m_shownAntenna;

    // HF propagation forecast overlay
    bool m_propForecastVisible{false};
    double m_propKIndex{-1.0};
    QRect  m_propClickRect;  // bounding rect of rendered prop text for click detection
    QRect  m_indicatorStripRect;  // bounding rect of full top-right indicator strip
                                  // (prop + WNB + RF Gain + WIDE) — single-click tune
                                  // is suppressed inside this rect (#1564)
    int  m_propAIndex{-1};
    int  m_propSfi{-1};

    // MQTT device status overlay
    QMap<QString, QString> m_mqttDisplayValues;

    int     m_topInset{0};   // setTopInset()
    int     m_topRightReserve{0};   // setTopRightReserve()

    // Background image — decoded on demand at specRect size (never retained at
    // full source resolution on CPU).
    const QImage& scaledBackground(const QSize& size);
    QImage  m_bgScaled;
    QSize   m_bgScaledSize;
    QString m_bgImagePath;
    QByteArray m_bgImageData; // encoded file contents
    QImage  m_bgDragSource;   // decoded photo, held only during a divider drag
    int     m_bgOpacity{80};  // 0=full image, 100=solid dark (default 80%)
    // Solid fill colour painted BENEATH the bg image (#1741).  Default
    // matches the pre-feature compositing colour so visual is unchanged
    // until the operator picks something else via the spectrum overlay
    // menu's "Background:" colour swatch.
    QColor  m_bgFillColor{QColor(0x0a, 0x0a, 0x14)};

    // Cursor frequency label
    bool   m_showCursorFreq{false};
    QPoint m_cursorPos{-1, -1};

    // Tune guide overlay (vertical line + freq label, auto-hides after 4s)
    bool    m_showTuneGuides{false};
    bool    m_extendedFrequencyLine{false};
    bool    m_extendedPassband{false};
    bool    m_extendedTnf{false};
    bool    m_threeDSliceDepth{false};
    // AetherSDR 2027: the 3D surface is smooth and lit, without ridge outlines.
    bool    m_dssSmoothSurface{false};
    QColor  m_dssSheenColor;
    bool    m_isFloating{false};
    bool    m_tuneGuideVisible{false};
    QTimer* m_tuneGuideTimer{nullptr};
    bool    m_connectionAnimationVisible{false};
    QString m_connectionAnimationLabel;
    QTimer* m_connectionAnimationTimer{nullptr};
    QElapsedTimer m_connectionAnimationClock;

    // State change detector cache (per-instance, NOT static — multiple
    // panadapters have different values and static vars cause an infinite
    // render loop that starves the event loop)
    double m_lastDetectCenter{0};
    double m_lastDetectBw{0};
    float  m_lastDetectRef{0};
    float  m_lastDetectDyn{0};
    float  m_lastDetectFrac{0};
    bool   m_lastDetectWnb{false};
    bool   m_lastDetectWnbUpdating{false};
    int    m_lastDetectRfGain{0};
    bool   m_lastDetectWide{false};
    // 3DSS only: the dBm scale is anchored to the (drifting) noise floor, so a
    // floor change must redraw the cached overlay even when nothing else did.
    float  m_lastDetectDssFloor{-1000.0f};

    // NB Waterfall Blanker (#277)
    bool  m_wfBlankerEnabled{false};
    int   m_wfBlankerMode{0};            // 0=Fill, 1=Interpolate
    float m_wfBlankerThreshold{1.15f};   // impulse multiplier vs rolling baseline
    static constexpr int WF_BLANKER_N = 32;
    float m_wfBlankerRing[WF_BLANKER_N]{};
    int   m_wfBlankerRingIdx{0};
    int   m_wfBlankerRingCount{0};
    QVector<quint8> m_wfLastGoodLevels;
    QVector<quint8> m_wfLastGoodSupplementalLevels;
    QVector<quint16> m_wfLastGoodValues;
    QVector<quint16> m_wfLastGoodSupplementalValues;
    WaterfallValue::RowScale m_wfLastGoodScale;
    WaterfallBlankerFrameBundle m_wfLastGoodFrames;
    int  m_bandPlanFontSize{6};  // 0 = off
    bool m_bandPlanShowSpots{true};
    bool m_showKiwiDxSpots{false};
    BandPlanManager* m_bandPlanMgr{nullptr};
    bool m_singleClickTune{false};
    QPoint m_clickPressPos;        // for single-click-to-tune drag threshold
    bool   m_spotClickConsumed{false}; // suppress release-to-tune after spot click (#530)
    bool m_showTxInWaterfall{false};  // default matches radio default (off)
    bool m_hasTxSlice{false};  // true if this pan contains the TX slice
    bool m_txWaterfallSliceValid{false};
    double m_txWaterfallFreqMhz{0.0};
    int m_txWaterfallFilterLowHz{0};
    int m_txWaterfallFilterHighHz{0};
    bool m_txWaterfallXitOn{false};
    int m_txWaterfallXitFreq{0};

    bool m_txDbmRangeFrozen{false};
    float m_txFrozenMinDbm{0.0f};
    float m_txFrozenMaxDbm{0.0f};
    float m_txSourceMinDbm{0.0f};
    float m_txSourceMaxDbm{0.0f};
    bool m_txDeferredDbmRangeValid{false};
    float m_txDeferredMinDbm{0.0f};
    float m_txDeferredMaxDbm{0.0f};

    bool     m_transmitting{false};
    float    m_preTxAutoBlack{145.0f}; // auto-black threshold saved before TX
    qint64   m_txEndMs{0};             // post-TX blanking: timestamp of TX→RX transition (#2117)

    // Waterfall time scale: ms-per-row is seeded from the requested rate and
    // corrected from real appended-row timestamps once the current rate has
    // enough samples.  Per-rate measurements are cached so later drags can use
    // the observed cadence immediately without re-jittering the visible scale.
    // The visible value is locked against per-row jitter and re-locked only
    // when the estimate has settled somewhere else (WaterfallTimeScaleLock.h).
    float    m_wfMsPerRow{100.0f};
    quint32  m_wfPrevTimecode{0};      // previous tile timecode (frame counter)
    qint64   m_wfPrevTimecodeMs{0};    // wall-clock time of previous timecode
    int      m_wfCalibrationCount{0};  // tiles measured so far
    bool     m_wfTimeScaleLocked{false};
    int      m_wfTimeScaleDriftSamples{0}; // consecutive settled-elsewhere samples
    bool     m_wfHasMeasuredMsPerRow{false};
    int      m_wfLastMeasuredLineDurationMs{100};
    float    m_wfLastMeasuredMsPerRow{100.0f};
    qint64   m_wfCalibrationResumeMs{0};
    int      m_wfRowsSinceRateChange{0};
    QHash<int, float> m_wfMeasuredMsPerRowByLineDuration;
    QHash<int, int>   m_wfMeasuredSampleCountByLineDuration;


    // Lightweight diagnostics overlay toggled from View -> FPS Meters.
    bool m_showFpsMeters{false};
    QTimer* m_fpsMeterTimer{nullptr};
    QElapsedTimer m_fpsMeterWindow;
    int m_panadapterFrameCount{0};
    int m_waterfallFrameCount{0};
    int m_kiwiSdrWaterfallFrameCount{0};
    double m_panadapterFps{0.0};
    double m_waterfallFps{0.0};
    double m_kiwiSdrWaterfallFps{0.0};
    QLabel* m_panFpsMeterLabel{nullptr};
    QLabel* m_wfFpsMeterLabel{nullptr};
    QLabel* m_syncFpsMeterLabel{nullptr};
    QElapsedTimer m_syncFpsMeterUpdateTimer;
    std::function<QString()> m_fpsMeterSyncStatsProvider;
    qint64 m_lastMouseMoveNs{0};

    // ── TNF markers ────────────────────────────────────────────────────
    QVector<TnfMarker> m_tnfMarkers;
    // Permissive defaults: a disconnected session keeps the notch controls it
    // has always had rather than having them appear on connect. A connected
    // backend narrows them — see setNotchCapabilities.
    int  m_maxNotchFilters{1000};
    bool m_notchHasDepth{true};
    int  m_notchMinWidthHz{10};
    int  m_notchMaxWidthHz{12000};
    bool m_tnfGlobalEnabled{true};
    QVector<SpotMarker> m_spotMarkers;
    QVector<WsjtxMarker> m_wsjtxMarkers;
    bool m_showWsjtxFreq{false};
    QVector<SwrSweepPoint> m_swrSweepPoints;
    bool   m_swrSweepRunning{false};
    double m_swrSweepCurrentFreqMhz{-1.0};
    QString m_swrSweepSourceLabel;
    struct SpotHitRect {
        QRect rect;
        double freqMhz;
        int markerIndex;  // index into m_spotMarkers, or -1 for history
        QString callsign; // stable hover key (index can go stale on list rebuild)
    };
    QVector<SpotHitRect> m_spotClickRects;
    QString m_hoveredSpotKey;          // callsign@freqKHz, empty when no spot hovered
    bool    m_tooltipRefreshPending{false}; // guards against duplicate queued refreshes
    QRect   m_lastTooltipRect;              // suppresses showText() when hr.rect unchanged

    QVector<SpotCluster> m_spotClusters;
    bool m_showSpots{true};
    bool m_spotMarkersOnPan{true};  // per-pan gate for drawSpotMarkers() (#5711)
    bool m_showSHistory{false};
    bool m_showSHistoryQrm{false};
    bool m_sHistorySnapToStep{false};
    bool   m_smartSpotFilter{false};
    qint64 m_smartSpotFilterEnabledMs{0};
    int    m_smartSpotFilterOpacity{80};
    int    m_smartSpotFilterDelayS{30};
    int    m_smartSpotFilterMatchHz{1000};  // ±Hz to count as a spot↔S-History match (#2609)
    QTimer m_spotFilterRefresh; // next warmup or confirmation expiry
    QHash<QString, qint64> m_spotConfirmedMs; // key = callsign@freqKHz → last confirmed ms
    QSet<QString> m_spotsMatchedAtPaint; // same keys, matched by the painted S-History list
    QVector<SpotMarker> m_sHistoryMarkers;
    int  m_spotFontSize{16};
    int  m_spotMaxLevels{3};
    int  m_spotStartPct{50};      // % down from top of spectrum
    bool   m_spotOverrideColors{false};
    bool   m_spotOverrideBg{true};
    bool   m_spotShowLines{true};
    QColor m_spotColor{Qt::yellow};
    QColor m_spotBgColor{Qt::black};
    int    m_spotBgOpacity{48};
    int  m_draggingTnfId{-1};
    int  m_hoveredTnfId{-1};
    int    m_dragTnfOrigWidthHz{100};
    double m_dragTnfLastFreq{0.0};
    int    m_dragTnfLastWidthHz{100};
    QPoint m_tnfDragStartPos;
    QLabel* m_tnfHoverPopup{nullptr};

    // Floating overlay menu (child widget, anchored top-left)
    SpectrumOverlayMenu* m_overlayMenu{nullptr};
    QPointer<QAction> m_capturePlacementAction;
    // VFO info widgets (one per slice, attached to VFO markers)
    QMap<int, VfoWidget*> m_vfoWidgets;
    VfoWidget* m_vfoWidget{nullptr};  // alias to active slice widget (compat)

    // Bottom-left waterfall buttons: S(egment), B(and), −/+.
    QPushButton* m_kiwiSdrDisplaySourceBtn{nullptr};
    QPushButton* m_zoomSegBtn{nullptr};
    QPushButton* m_zoomBandBtn{nullptr};
    QPushButton* m_zoomOutBtn{nullptr};
    QPushButton* m_zoomInBtn{nullptr};
    QPushButton* m_viewLockBtn{nullptr};
    bool m_viewLocked{false};
    bool m_viewLockAvailable{true};
    QString m_viewLockUnavailableReason;
    double m_viewHoldFraction{1.0};
    // Last arguments of setBandSegmentZoomAvailable()/setSpanControlPlacement(),
    // replayed whenever Lock view changes.
    bool m_bandSegZoomAvailable{true};
    bool m_bandSegZoomNativeSpan{false};
    QString m_bandSegZoomBlockedReason;
    bool m_spanControlLive{true};
    bool m_spanControlRadioWide{false};
    bool m_spanControlFixed{false};
    QString viewLockZoomTip() const;
    void updateViewLockToolTip();
    // Lock view hold window width (PanViewLockPolicy::holdBandwidthMhz).
    double viewLockHoldBandwidthMhz() const;
    // Click-to-tune target: on-step, and kept inside a locked hold window.
    double snapClickTarget(double rawMhz) const;

    // See setPanEdgeTaperEnabled()'s own comment.
    bool m_edgeTaperEnabled{false};
    // See setClientFftSmoothingEnabled()'s own comment.
    bool m_clientFftSmoothing{true};
    bool m_kiwiSdrDisplaySourceKiwi{false};

#ifdef AETHER_GPU_SPECTRUM
    // Color-only render target wrapping QRhiWidget::colorTexture() with no
    // depth/stencil renderbuffer (setAutoRenderTarget(false)).
    QRhiTextureRenderTarget* m_colorOnlyRt{nullptr};
    QRhiRenderPassDescriptor* m_colorOnlyRpDesc{nullptr};
    QRhiTexture* m_colorOnlyRtTex{nullptr};
    QSize m_colorOnlyRtSize;
    bool ensureColorOnlyRenderTarget();

    QRhiTexture* m_wfTimeMarkerTexture{nullptr};
    QRhiShaderResourceBindings* m_wfTimeMarkerSrb{nullptr};
    QRhiBuffer* m_wfTimeMarkerVbo{nullptr};
    int m_wfTimeMarkerQuadCount{0};
    bool m_rhiInitialized{false};
    bool m_rhiFailureForcedForAutomation{false};
    SpectrumRhiFailureState m_rhiFailure;

    // Waterfall GPU resources
    QRhiGraphicsPipeline* m_wfPipeline{nullptr};
    QRhiShaderResourceBindings* m_wfSrb{nullptr};
    QRhiGraphicsPipeline* m_wfFramePipeline{nullptr};
    QRhiShaderResourceBindings* m_wfFrameSrb{nullptr};
    QRhiBuffer* m_wfVbo{nullptr};
    QRhiBuffer* m_wfUbo{nullptr};
    QRhiTexture* m_wfGpuTex{nullptr};
    QRhiTexture* m_wfSupplementalGpuTex{nullptr};
    QRhiTexture* m_wfFrameTex{nullptr}; // RGBA32F: primary center/bw + supplemental center/bw
    QRhiSampler* m_wfSampler{nullptr};
    QRhiSampler* m_wfFrameSampler{nullptr};
    int m_wfGpuTexW{0};
    int m_wfGpuTexH{0};
    bool m_wfTexFullUpload{true};  // full re-upload needed (resize/init)
    int m_wfLastUploadedRow{-1};   // last row uploaded to GPU (-1 = none)
    bool m_wfFrameTexReady{false};
    bool m_wfFrameTexDirty{true};
    WaterfallPipelineMode m_wfPipelineMode{WaterfallPipelineMode::Legacy};
    QString m_wfPipelineFallbackReason;
    double m_wfFrameReferenceCenterMhz{0.0};
    QVector<float> m_wfFrameUpload;  // RGBA32F staging, four floats per row

    // 16-bit waterfall resources, built only while scrollback is off. They
    // replace the color textures; the frame texture and UBO are shared.
    QRhiGraphicsPipeline* m_wfValuePipeline{nullptr};
    QRhiShaderResourceBindings* m_wfValueSrb{nullptr};
    QRhiTexture* m_wfValueTex{nullptr};               // R16
    QRhiTexture* m_wfSupplementalValueTex{nullptr};   // R16
    QRhiTexture* m_wfValueWindowTex{nullptr};         // RGBA32F, 1 x rows
    QRhiTexture* m_wfValuePaletteTex{nullptr};
    QRhiSampler* m_wfValuePaletteSampler{nullptr};
    QRhiTexture* m_wfValueSrbFrameTex{nullptr};  // frame texture m_wfValueSrb binds
    quint64 m_wfValuePaletteTexToken{0};
    bool m_wfValueWindowDirty{true};
    bool m_wfValuePathActive{false};
    bool m_wfValuePathFailed{false};
    QString m_wfValueFallbackReason;
    QVector<float> m_wfValueWindowUpload;

    // Overlay GPU resources (QPainter → QImage → texture). Screen-space
    // chrome and frequency-anchored markers use separate textures so only the
    // latter is remapped during a pan/zoom preview.
    QRhiGraphicsPipeline* m_ovPipeline{nullptr};
    QRhiShaderResourceBindings* m_ovSrb{nullptr};
    QRhiShaderResourceBindings* m_ovFrequencySrb{nullptr};
    QRhiTexture* m_ovFrequencyGpuTex{nullptr};
    // The frequency-overlay preview pipeline reuses the drag-start texture and
    // remaps its frequency-canvas pixels in the fragment shader. Fixed chrome
    // remains in the unmodified screen-space texture above it.
    QRhiGraphicsPipeline* m_ovPreviewPipeline{nullptr};
    QRhiShaderResourceBindings* m_ovPreviewSrb{nullptr};
    QRhiBuffer* m_ovPreviewUbo{nullptr};
    QRhiBuffer* m_ovVbo{nullptr};
    QRhiTexture* m_ovGpuTex{nullptr};
    QRhiSampler* m_ovSampler{nullptr};
    QImage m_overlayStatic;     // screen-space chrome — drawn ABOVE FFT
    QImage m_overlayFrequency;  // frequency-anchored markers — drawn ABOVE FFT
    QImage m_frequencyScalePreviewImage;  // narrow partial-upload staging strip
    // Preserve only the pre-label pixels in the SmartMTR text band. Meter
    // animation can then restore/repaint/upload this band without touching the
    // frequency overlay, background or other screen-space chrome.
    QImage m_smartMtrLabelBaseStrip;
    QRect m_smartMtrLabelStripPx;
    bool m_smartMtrLabelsDirty{false};
    bool m_dbmScaleDirty{false};
    bool m_overlayStaticDirty{true};
    bool m_overlayFrequencyDirty{true};
    bool m_overlayBgDirty{true};
    bool m_overlayNeedsUpload{true};
    bool m_overlayFrequencyNeedsUpload{true};
    bool m_frequencyScalePreviewNeedsUpload{false};

    // Background-image layer — sized to specRect only (not full widget height)
    // and rendered BELOW the FFT trace in the specRect viewport.
    QRhiShaderResourceBindings* m_bgSrb{nullptr};
    QRhiTexture* m_bgGpuTex{nullptr};
    QSize m_bgGpuTexSize;
    QImage m_overlayBg;
    bool m_overlayBgNeedsUpload{true};

    // 3DSS surface layer — lazily allocated only in Mode3D CPU fallback and
    // freed when returning to Mode2D.
    QRhiShaderResourceBindings* m_dssSrb{nullptr};
    QRhiTexture* m_dssGpuTex{nullptr};
    bool m_dssTexNeedsUpload{true};
    quint64 m_dssLastUploadedGen{~0ull};  // DssRenderer generation last uploaded
    int m_dssTexW{0};
    int m_dssTexH{0};

    // 3DSS GPU height-map mesh (preferred path), lazily allocated only when
    // Mode3D is active and released when switching back to Mode2D.
    QRhiGraphicsPipeline* m_dssMeshFillPipeline{nullptr};  // alpha-blended triangles; outlines on OpenGL
    QRhiGraphicsPipeline* m_dssMeshLinePipeline{nullptr};  // dedicated ribbon triangles; null on OpenGL
    QRhiShaderResourceBindings* m_dssMeshSrb{nullptr};
    QRhiBuffer* m_dssMeshVbo{nullptr};       // batched curtain triangles, static
    QRhiBuffer* m_dssMeshLineVbo{nullptr};   // batched ridge ribbons, static
    QRhiBuffer* m_dssMeshUbo{nullptr};       // dynamic uniforms
    // Smooth style only: the mesh drawn with 4x multisampling into its own
    // image, then placed in the main pass. Built on first use, per pane size.
    bool ensureDssSmoothTarget(const QSize& contentSize, bool resizePreview,
                               QRhiResourceUpdateBatch* batch);
    void releaseDssSmoothTarget();
    QRhiRenderBuffer* m_dssSmoothSamples{nullptr};
    QRhiTexture* m_dssSmoothTex{nullptr};
    QRhiTextureRenderTarget* m_dssSmoothRt{nullptr};
    QRhiRenderPassDescriptor* m_dssSmoothRpDesc{nullptr};
    QRhiGraphicsPipeline* m_dssSmoothPipeline{nullptr};
    QRhiShaderResourceBindings* m_dssSmoothSrb{nullptr};
    QRhiBuffer* m_dssSmoothQuadVbo{nullptr};
    QSize m_dssSmoothContentSize;  // drawn part of the image
    bool m_dssSmoothTargetFailed{false};
    // std140 UBO float count — must match dss_mesh.{vert,frag}'s U block AND the
    // ubo writer in renderGpuFrame(): 21 scalars padded out to a vec4 boundary,
    // bgFill, eight slice band descriptors, eight slice styles, shadow metadata,
    // one frequency-frame vec4 for every live-ring age, and the surface sheen.
    static constexpr int kDssMeshUboFloats =
        96 + DssRenderer::kMaxRows * 4 + 4;
    static_assert(
        DssRenderer::kMaxRows == 392 && DssRenderer::kVisibleRows == 96,
        "dss_mesh.{vert,frag} declare rowFrames[392] and space rows by 96; "
        "update both shaders with DssRenderer");
    static constexpr int kDssMeshShadowSlices = 8;
    QRhiTexture* m_dssHeightTex{nullptr};    // RGBA16F dBm + coverage ring
    QRhiTexture* m_dssPaletteTex{nullptr};   // 256x1 RGBA8 floor->peak LUT
    QRhiSampler* m_dssHeightSampler{nullptr};
    QRhiSampler* m_dssPaletteSampler{nullptr};
    bool m_dssMeshReady{false};
    bool m_dssMeshInitAttempted{false};
    bool m_dssFallbackFailed{false};
    DssOutlinePipelineMode m_dssOutlinePipelineMode{
        DssOutlinePipelineMode::DedicatedRibbonPipeline};
    int  m_dssMeshRows{DssRenderer::kVisibleRows};  // depth rows of the built mesh
    int  m_dssMeshCols{DssRenderer::kCols};  // height texture columns of the built mesh
    int  m_dssMeshHeadUploaded{-1};          // ring head last uploaded to heightTex
    quint64 m_dssMeshRowGenUploaded{~0ull};  // DssRenderer rowGeneration uploaded
    quint64 m_dssLutToken{~0ull};            // token of the palette LUT last baked
    QByteArray m_dssRowScratch;              // reused qfloat16 row buffer (mesh upload)
    QByteArray m_dssTextureScratch;          // reused qfloat16 full texture buffer
    // Smoothed dss_mesh rowSpanFactor. 1.0 keeps the classic clipped trapezoid,
    // so a backend shipping no supplemental overhang renders exactly as before.
    float m_dssRowSpanFactor{1.0f};

    bool checkDssMeshSupported() const;
    void initDssMeshPipeline();
    void ensureDssMeshPipeline(QRhiResourceUpdateBatch* batch);
    void releaseDssGpuResources();
    // Frequency span each mesh row should cover, as a multiple of the on-screen
    // bandwidth. See dss_mesh.vert's rowSpanFactor.
    float dssRowSpanTarget(double targetBandwidthMhz) const;
    void uploadDssPaletteLut(QRhiResourceUpdateBatch* batch, float floorDbm, float rangeDb);

    // Distance-faded slice/passband shadows painted across the completed DSS
    // surface. Tiny dynamic geometry rendered below the ordinary marker layer.
    static constexpr int kDssDepthMaxVertices = 16384;
    static constexpr int kDssDepthVertexFloats = 7;  // pos2 + color4 + edge
    QRhiGraphicsPipeline* m_dssDepthPipeline{nullptr};
    QRhiShaderResourceBindings* m_dssDepthSrb{nullptr};
    QRhiBuffer* m_dssDepthVbo{nullptr};
    QVector<float> m_dssDepthVertices;
    int m_dssDepthVertexCount{0};
    void initDssDepthPipeline();
    void updateDssDepthVertices(QRhiResourceUpdateBatch* batch,
                                const DssDepthGeometry& geometry,
                                const QSize& logicalSize);

    bool initWaterfallPipeline();
    void releaseWaterfallFramePipelineResources();
    void releaseWaterfallValueResources();
    bool createWaterfallValueResources();
    bool updateWaterfallValuePath();
    void uploadWaterfallValueRows(QRhiResourceUpdateBatch* batch);
    void uploadWaterfallValueMapping(QRhiResourceUpdateBatch* batch);
    void reportRhiFailure(const QString& reason);
    void clearRhiFailure();
    void initOverlayPipeline();
    void initSpectrumPipeline();
    void renderGpuFrame(QRhiCommandBuffer* cb, const QSize& logicalSize,
                        bool resizePreview);

    // FFT spectrum GPU resources — the trace is evaluated per-pixel by
    // panscope.frag from a width×1 R32F column texture (normalized amplitude
    // per device pixel column), drawn as one full-viewport quad. The CPU per
    // frame only resamples the display trace to device columns and uploads
    // ~4 bytes/column, replacing the old per-frame feather/core/fill vertex
    // bake (~1.4 MB of VBO writes per frame at a 2140 px pan).
    QRhiGraphicsPipeline* m_fftScopePipeline{nullptr};
    QRhiShaderResourceBindings* m_fftScopeSrb{nullptr};
    QRhiBuffer* m_fftScopeUbo{nullptr};
    QRhiTexture* m_fftColTex{nullptr};
    QRhiSampler* m_fftColSampler{nullptr};
    QRhiTexture::Format m_fftColFormat{QRhiTexture::R32F};
    int m_fftColTexW{0};
    QByteArray m_fftColScratch;  // reused per-frame column staging buffer
#endif

    // ── panstats: per-widget frame-cost counters (automation bridge) ─────────
    // Always-on: a handful of integer adds per frame plus one QElapsedTimer
    // read per instrumented section. Snapshot/reset via panstatsSnapshot().
    QElapsedTimer m_submissionClock;
    QVector<qint64> m_submissionIntervalsNs;
    static constexpr qsizetype kMaxSubmissionIntervals = 65536; // ~18 min at 60 fps
    struct PanStats {
        QElapsedTimer clock;              // wall interval since last reset
        quint64 updateSpectrumCalls{0};   // FFT frames ingested
        quint64 updateSpectrumUs{0};      // smoothing + floor + ingest cost
        quint64 gpuFrames{0};             // renderGpuFrame invocations
        quint64 gpuFrameUs{0};            // whole CPU-side frame prep + encode
        quint64 fftBuildUs{0};            // trace resample + vertex bake
        quint64 fftVboBytes{0};           // vertex bytes uploaded
        quint64 overlayRebuilds{0};       // static+bg QPainter repaints
        quint64 overlayRebuildUs{0};
        quint64 overlayUploadBytes{0};    // static+bg texture bytes uploaded
        quint64 overlayFrequencyRebuilds{0};  // frequency-layer-only repaints
        quint64 overlayFrequencyRebuildUs{0};
        quint64 previewOverlayTransforms{0};
        quint64 previewOverlayCommitRefreshes{0};
        quint64 previewScaleRefreshes{0};
        quint64 previewScalePaintUs{0};
        quint64 previewScaleUploadBytes{0};
        quint64 wfUploadBytes{0};         // waterfall texture bytes uploaded
        quint64 nativeWaterfallCalls{0};  // native VITA waterfall updates
        quint64 nativeWaterfallUs{0};
        quint64 nativeWaterfallHiddenCalls{0};
        quint64 kiwiWaterfallCalls{0};    // Kiwi waterfall updates
        quint64 kiwiWaterfallUs{0};
        quint64 kiwiWaterfallHiddenCalls{0};
        quint64 waterfallVisibleRows{0};
        quint64 waterfallVisibleRowUs{0};
        quint64 waterfallHistoryRows{0};
        quint64 waterfallHistoryRowUs{0};
        quint64 dssLiveRows{0};
        quint64 dssLiveUs{0};
        quint64 dssHiddenLiveRows{0};   // hidden-Flex DSS live-ring warming (#4081)
        quint64 dssHistoryRows{0};
        quint64 dssHistoryUs{0};
        quint64 paintEvents{0};           // software-path paints
        quint64 paintUs{0};
        QHash<QByteArray, quint64> dirtyCauses;  // why the overlay rebuilt
        void noteDirty(const char* cause) {
            dirtyCauses[QByteArray(cause ? cause : "other")]++;
        }
        qint64 sinceMs() {
            if (!clock.isValid())
                clock.start();
            return clock.elapsed();
        }
        void reset() {
            *this = PanStats{};
            clock.start();
        }
    } m_panStats;

    // SmartMTR value change: GPU builds restore and re-upload only the label
    // band; otherwise identical to markOverlayDirty("smartMtr").
    void invalidateSmartMtrLabels();
    // Frequency-anchored overlay change (slices, spots, TNF, WSJT-X, SWR):
    // GPU builds repaint and re-upload only the frequency layer, leaving the
    // background and screen-space chrome untouched.
    void markFrequencyOverlayDirty(const char* cause = "sliceFreqLayer");
    // Background-only overlay change (bg image, opacity, fill color, grid).
    void markBackgroundOverlayDirty(const char* cause = "background",
                                    bool scheduleUpdate = true);
    // Screen-space chrome-only change (indicators, time scale, SQL, cursor).
    void markStaticOverlayDirty(const char* cause = "staticOverlay",
                                bool scheduleUpdate = true);
    // Amplitude scale change (e.g. noise-floor auto-leveling): updates only the
    // opaque right-hand strip if grid, SQL and adaptive markers are inactive.
    void markDbmScaleDirty(const char* cause = "dbmScale");
    // Adaptive filter handles sit at the measured floor in the frequency layer.
    void refreshAdaptiveMarkersForFloor();
    // The cursor frequency readout is on screen (same condition it paints under).
    bool cursorReadoutShowing() const;
    // Union of every flag's label band, in widget coordinates.
    QRect smartMtrLabelsCoverageRect() const;

    // Mark all three overlay layers dirty and schedule a frame update.
    // In non-GPU mode this is just update(). `cause` feeds the panstats
    // dirty-cause breakdown — annotate call sites that can fire at frame rate.
    void markOverlayDirty(const char* cause = nullptr, bool scheduleUpdate = true) {
#ifdef AETHER_GPU_SPECTRUM
        // While a frequency preview is active, the drag-start overlay texture
        // is the immutable source for the GPU remap. Defer unrelated overlay
        // changes until commitFrequencyPreview() performs the exact final
        // rebuild; repainting here would change the source frame underneath
        // the transform and reintroduce the full-image interaction cost.
        if (m_frequencyPreviewActive && m_ovPreviewPipeline
            && m_ovPreviewSrb && m_ovPreviewUbo) {
            if (scheduleUpdate) {
                update();
            }
            return;
        }
        if (!m_overlayStaticDirty) {
            m_panStats.noteDirty(cause);
        }
        m_overlayStaticDirty = true;
        m_overlayFrequencyDirty = true;
        m_overlayBgDirty = true;
#else
        m_panStats.noteDirty(cause);
#endif
        if (scheduleUpdate) {
            update();
        }
    }

    void reprojectWaterfall(double oldCenterMhz, double oldBandwidthMhz,
                            double newCenterMhz, double newBandwidthMhz);
    bool reprojectSpectrum(double oldCenterMhz, double oldBandwidthMhz,
                           double newCenterMhz, double newBandwidthMhz);
    // Called wherever the displayed or requested centre/bandwidth changes, so
    // traceBinsSnapshot() refuses until the new geometry has settled frames.
    void noteTraceGeometryChange() { m_traceCapture.noteGeometryChange(); }
    // A range, centre or edge-pan request the widget sent to the radio.
    void noteTraceGeometryRequest(double centerMhz, double bandwidthMhz);
    bool traceGeometryInFlight() const;

    void scheduleAdaptiveAccessibilityUpdate();
    QTimer m_adaptiveAccessibilityTimer;
    QString m_lastAdaptiveAccessibilityValue;
};

} // namespace AetherSDR
