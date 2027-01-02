#include "SliceModel.h"
#include "models/ModeVocabulary.h"
#include <QScopeGuard>
#include "core/DigitalVoiceModeRegistry.h"
#include "core/DtcsCodes.h"
#include "core/KiwiSdrProtocol.h"
#include "core/backends/RadioCapabilities.h"
#include <QDebug>
#include <QThread>
#include <QPointer>

#include <atomic>
#include <cmath>
#include <limits>

namespace AetherSDR {

// Note: antenna-list splitting now lives in FlexSliceStatus::decodeValues
// (aetherd RFC 2.3); SliceModel receives the already-split QStringList.

// Numeric slice slots can be reused before a retired QObject is destroyed.
static quint64 nextDigitalVoiceInstance()
{
    static std::atomic<quint64> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}

SliceModel::SliceModel(int id, QObject* parent)
    : QObject(parent), m_id(id), m_digitalVoiceInstance(nextDigitalVoiceInstance())
{
    m_lockedFeedbackTimer.setSingleShot(true);
    m_lockedFeedbackTimer.setInterval(kLockedFeedbackMs);
    connect(&m_lockedFeedbackTimer, &QTimer::timeout,
            this, [this] { setLockedFeedbackActive(false); });
}

SliceModel::~SliceModel()
{
    DigitalVoiceModeRegistry::instance().releaseSlice(m_id, m_digitalVoiceInstance);
}

void SliceModel::retireDigitalVoiceClaim()
{
    // m_modeBeforeDigitalVoice stays: a slice kept across a reconnect can come
    // back in the digital voice mode and still has to return to the operator's.
    const quint64 retired = m_digitalVoiceInstance;
    m_digitalVoiceInstance = nextDigitalVoiceInstance();
    DigitalVoiceModeRegistry::instance().releaseSlice(m_id, retired);
}

void SliceModel::setLockedFeedbackActive(bool on)
{
    if (m_lockedFeedbackActive == on) return;
    m_lockedFeedbackActive = on;
    emit lockedFeedbackActiveChanged(on);
}

// ─── Setters ──────────────────────────────────────────────────────────────────


// ── Filter polarity (#3434) ─────────────────────────────────────────────
// FlexLib knows FDV only as a USB-family mode (Slice.cs:543-546), so the
// radio reports BOTH FDVU and FDVL passbands in USB form (positive lo/hi).
// Client-side, lower-sideband modes store negative offsets from the carrier
// (the overlay, hit-testing and preset math all assume it). These helpers
// hold the single mode→family mapping every polarity decision uses.
bool SliceModel::filterPolarityUsbFamily(const QString& mode)
{
    return mode == "USB" || mode == "DIGU"
        || mode == "FDV" || mode == "FDVU"   // FlexLib USB-family (FDV incl.)
        || mode == "RAD2"                    // RADE V2: DIGU underneath
        || mode == "NT";                     // NAVTEX: USB-family digital (v4.2.18)
}

bool SliceModel::filterPolarityLsbFamily(const QString& mode)
{
    return mode == "LSB" || mode == "DIGL" || mode == "FDVL";
}

// Modes whose passband must STRADDLE the carrier rather than sit to one side of
// it. These demodulate both sidebands and, for AM/SAM, need the carrier itself:
// an envelope detector fed a passband that excludes DC is detecting a
// suppressed-carrier signal, which is audible as distortion rather than as
// silence — so the failure looks like "the audio sounds off", not like a filter
// problem.
bool SliceModel::filterCarrierStraddlingFamily(const QString& mode)
{
    return isCarrierStraddlingMode(mode);
}

bool SliceModel::normalizeFilterPolarity()
{
    // Carrier-straddling modes: a one-sided passband inherited from a sideband
    // mode is widened to straddle the carrier (150..3000 -> -3000..3000).
    // Sideband modes: a wrong-side passband is mirrored preserving both edges,
    // (lo,hi) -> (-hi,-lo), so asymmetric FDVL keeps its low cut (#3092).
    // Sign-guarded and idempotent: a passband already in canonical form (or one
    // that already straddles zero) is left as the operator set it.
    if (filterCarrierStraddlingFamily(m_mode)) {
        const bool straddlesCarrier = m_filterLow < 0 && m_filterHigh > 0;
        if (straddlesCarrier)
            return false;
        const int halfWidthHz =
            std::max(std::abs(m_filterLow), std::abs(m_filterHigh));
        if (halfWidthHz <= 0)
            return false;
        m_filterLow  = -halfWidthHz;
        m_filterHigh =  halfWidthHz;
        return true;
    }

    const bool usbFam = filterPolarityUsbFamily(m_mode);
    const bool lsbFam = filterPolarityLsbFamily(m_mode);
    if ((usbFam && m_filterLow < 0 && m_filterHigh <= 0)
        || (lsbFam && m_filterLow >= 0 && m_filterHigh > 0)) {
        const int lo = m_filterLow, hi = m_filterHigh;
        m_filterLow  = -hi;
        m_filterHigh = -lo;
        return true;
    }
    return false;
}

// Setters belong to the owner thread; a worker-thread write would race the
// model, so it is refused, and logged so a lost write stays diagnosable.
bool SliceModel::refuseOffThread(const char* setter) const
{
    if (QThread::currentThread() == thread()) {
        return false;
    }
    qWarning().noquote() << "SliceModel: refused off-thread" << setter << "on slice" << m_id;
    return true;
}

void SliceModel::setCquamEnabled(bool enabled)
{
    if (m_cquamEnabled == enabled) {
        return;
    }
    m_cquamEnabled = enabled;
    emit cquamEnabledChanged(enabled);
}

void SliceModel::setCquamPilotLocked(bool locked)
{
    if (m_cquamPilotLocked == locked) {
        return;
    }
    m_cquamPilotLocked = locked;
    emit cquamPilotLockedChanged(locked);
}

void SliceModel::setFrequency(double mhz)
{
    if (refuseOffThread(__func__)) { return; }
    if (m_locked) {
        notifyTuneBlockedByLock();
        return;
    }
    if (confirmsControls()) {
        // Even the observed value is an intent: it can cancel a pending tune.
        const QPointer<SliceModel> alive(this);
        const quint64 revision = ++m_tuneIntentRevision;
        emit frequencyCommandIssued(mhz);
        if (!alive || revision != m_tuneIntentRevision) { return; }
        emit receiveTuneRequested({mhz * 1.0e6, SliceTuneRequest::PanIntent::PreservePan});
        return;
    }
    if (qFuzzyCompare(m_frequency, mhz)) return;
    const QPointer<SliceModel> alive(this);
    const quint64 revision = ++m_tuneIntentRevision;
    m_frequency = mhz;
    emit frequencyChanged(mhz);
    if (!alive || revision != m_tuneIntentRevision) {
        return;
    }
    emit frequencyCommandIssued(mhz);
    if (!alive || revision != m_tuneIntentRevision) {
        return;
    }
    emit receiveTuneRequested({mhz * 1.0e6, SliceTuneRequest::PanIntent::PreservePan});
}

void SliceModel::tuneAndRecenter(double mhz)
{
    if (refuseOffThread(__func__)) { return; }
    if (m_locked) {
        notifyTuneBlockedByLock();
        return;
    }
    if (confirmsControls()) {
        // Even the observed value is an intent: it can cancel a pending tune.
        const QPointer<SliceModel> alive(this);
        const quint64 revision = ++m_tuneIntentRevision;
        emit frequencyCommandIssued(mhz);
        if (!alive || revision != m_tuneIntentRevision) { return; }
        emit receiveTuneRequested({mhz * 1.0e6, SliceTuneRequest::PanIntent::AllowRecenter});
        return;
    }
    if (qFuzzyCompare(m_frequency, mhz)) return;
    const QPointer<SliceModel> alive(this);
    const quint64 revision = ++m_tuneIntentRevision;
    m_frequency = mhz;
    emit frequencyChanged(mhz);
    if (!alive || revision != m_tuneIntentRevision) {
        return;
    }
    emit frequencyCommandIssued(mhz);
    if (!alive || revision != m_tuneIntentRevision) {
        return;
    }
    emit receiveTuneRequested({mhz * 1.0e6, SliceTuneRequest::PanIntent::AllowRecenter});
}

void SliceModel::setMode(const QString& mode)
{
#ifndef AETHER_ENABLE_RADE_V2
    if (mode == QLatin1String("RAD2")) { return; }
#endif
    if (refuseOffThread(__func__)) { return; }
    if (confirmsControls()) {
        emit modeChangeRequested(mode);
        return;
    }
    const std::optional<DigitalVoiceModeId> requestedMode =
        DigitalVoiceModeRegistry::modeForRadioMode(mode);
    if (m_mode == mode) {
        if (requestedMode.has_value()) {
            const DigitalVoiceModeDescriptor& descriptor =
                DigitalVoiceModeRegistry::descriptor(requestedMode.value());
            const QString previousMode = m_modeBeforeDigitalVoice.isEmpty()
                ? descriptor.underlyingMode
                : m_modeBeforeDigitalVoice;
            QString error;
            if (!DigitalVoiceModeRegistry::instance().claimSlice(
                    requestedMode.value(), m_id, previousMode, &error, m_digitalVoiceInstance)) {
                qWarning().noquote()
                    << "SliceModel: restored digital-voice mode rejected:" << error;
            }
        }
        return;
    }

    if (requestedMode.has_value()) {
        const QString previousMode =
            DigitalVoiceModeRegistry::modeForRadioMode(m_mode).has_value()
            ? DigitalVoiceModeRegistry::descriptor(requestedMode.value()).underlyingMode
            : m_mode;
        std::optional<DigitalVoiceSliceClaim> displaced;
        QString error;
        if (!DigitalVoiceModeRegistry::instance().transferSlice(
                requestedMode.value(), m_id, previousMode, &displaced, &error, m_digitalVoiceInstance)) {
            qWarning().noquote() << "SliceModel: digital-voice mode rejected:" << error;
            return;
        }
        if (displaced.has_value()) {
            emit digitalVoiceSliceDisplaced(
                displaced->sliceId, displaced->previousMode, displaced->instance);
        }
        m_modeBeforeDigitalVoice = previousMode;
    } else if (DigitalVoiceModeRegistry::modeForRadioMode(m_mode).has_value()) {
        DigitalVoiceModeRegistry::instance().releaseSlice(m_id, m_digitalVoiceInstance);
        m_modeBeforeDigitalVoice.clear();
    }

    m_mode = mode;
    m_squelchRecoveryAwaitingModeReport = true;
    const QPointer<SliceModel> alive(this);
    const quint64 modeRevision = ++m_modeIntentRevision;
    // aetherd RFC 2.3: express intent; FlexBackend builds "slice set N mode=…"
    // and routes it through the TX-inhibit-guarded slice sink.
    emit modeChangeRequested(mode);
    if (!alive || modeRevision != m_modeIntentRevision) {
        return;
    }
    emit modeChanged(m_mode);
    if (!alive || modeRevision != m_modeIntentRevision) {
        return;
    }

    // Normalize the desktop passband with explicit origin. Host DSP applies
    // the repair; Flex keeps its radio-owned per-mode filter memory. This
    // does not advance the adaptive engine's operator epoch.
    if (normalizeFilterPolarity()) {
        notifyReceiveFilterIntent(SliceFilterRequest::Origin::ModeNormalization);
    }
}

void SliceModel::setFilterWidth(int low, int high)
{
    if (refuseOffThread(__func__)) { return; }
    if (confirmsControls()) {
        ++m_userFilterEpoch;
        const QPointer<SliceModel> alive(this);
        const quint64 revision = ++m_filterIntentRevision;
        emit filterCommandIssued(low, high);
        if (!alive || revision != m_filterIntentRevision) { return; }
        emit receiveFilterRequested({low, high, SliceFilterRequest::Origin::Operator});
        return;
    }
    m_filterLow  = low;
    m_filterHigh = high;
    // Boundary defense (#3434): client-side callers can replay values captured
    // under the pre-mirror convention (band-stack bookmarks, band snapshots,
    // FilterPresets_* in AppSettings, net presets stored positive for FDVL) or
    // pass audio-domain positives (EQ cutoff drag). Normalizing here keeps the
    // model canonical even when the radio's filter already matches and no
    // status echo will arrive to heal it. Sign-guarded: canonical input is
    // untouched.
    normalizeFilterPolarity();
    // Operator-driven filter change (preset/drag): bump the user epoch so the
    // adaptive engine adopts this as its new baseline. applyAdaptiveFilter()
    // deliberately does NOT bump it. RFC #3878.
    ++m_userFilterEpoch;
    notifyReceiveFilterIntent(SliceFilterRequest::Origin::Operator);
}

// ── Adaptive RX filter (RFC #3878) ──────────────────────────────────────
// Client-side only: the radio does not store these toggles/bounds, so they
// send no command (cf. setQsk). The engine drives the actual passband via
// applyAdaptiveFilter(); the filter edges themselves remain radio-authoritative.

void SliceModel::setRxFilterControl(const RxFilterControl& control)
{
    const bool passbandChanged = m_rttyCarrierLowCutHz != control.rttyCarrierLowCutHz;
    const bool available = control.presets.isEmpty();
    if (!passbandChanged && m_adaptiveFilterAvailable == available) {
        return;
    }
    m_rttyCarrierLowCutHz = control.rttyCarrierLowCutHz;
    const QPointer<SliceModel> alive(this);
    if (m_adaptiveFilterAvailable != available) {
        m_adaptiveFilterAvailable = available;
        if (!available) {
            setAdaptiveFilterEnabled(false);
            if (!alive) { return; }
        }
        emit adaptiveFilterAvailabilityChanged();
    }
    // A capability change does not confirm a mode, filter or tone value.
    if (alive && passbandChanged && m_rttyCarrierLowCutHz == control.rttyCarrierLowCutHz) {
        emit rttyPassbandChanged();
    }
}

void SliceModel::setAdaptiveFilterEnabled(bool on)
{
    if ((on && !m_adaptiveFilterAvailable) || m_adaptiveFilterEnabled == on) {
        return;
    }
    m_adaptiveFilterEnabled = on;
    // Disabling drops any live-fit indication; the engine restores the
    // operator's selected filter separately.
    if (!on) setAdaptiveActive(false);
    emit adaptiveFilterEnabledChanged(on);
}

void SliceModel::setAdaptiveMinLowCut(int hz)
{
    if (m_adaptiveMinLowCut == hz) return;
    m_adaptiveMinLowCut = hz;
    emit adaptiveMinLowCutChanged(hz);
}

void SliceModel::setAdaptiveMaxHighCut(int hz)
{
    if (m_adaptiveMaxHighCut == hz) return;
    m_adaptiveMaxHighCut = hz;
    emit adaptiveMaxHighCutChanged(hz);
}

void SliceModel::setAdaptiveMinSnr(int level)
{
    level = std::clamp(level, 0, 2);
    if (m_adaptiveMinSnr == level) return;
    m_adaptiveMinSnr = level;
    emit adaptiveMinSnrChanged(level);
}

void SliceModel::setAdaptiveResponse(int level)
{
    level = std::clamp(level, 0, 2);
    if (m_adaptiveResponse == level) return;
    m_adaptiveResponse = level;
    emit adaptiveResponseChanged(level);
}

void SliceModel::setAdaptiveSplatter(int level)
{
    level = std::clamp(level, 0, 2);
    if (m_adaptiveSplatter == level) return;
    m_adaptiveSplatter = level;
    emit adaptiveSplatterChanged(level);
}

void SliceModel::setAdaptiveHetReject(bool on)
{
    if (m_adaptiveHetReject == on) return;
    m_adaptiveHetReject = on;
    emit adaptiveHetRejectChanged(on);
}

void SliceModel::setAdaptiveActive(bool on)
{
    if (m_adaptiveActive == on) return;
    m_adaptiveActive = on;
    emit adaptiveActiveChanged(on);
}

void SliceModel::applyAdaptiveFilter(int low, int high)
{
    if (refuseOffThread(__func__) || !m_adaptiveFilterAvailable) { return; }
    if (confirmsControls()) {
        const QPointer<SliceModel> alive(this);
        const quint64 revision = ++m_filterIntentRevision;
        emit filterCommandIssued(low, high);
        if (!alive || revision != m_filterIntentRevision) { return; }
        emit receiveFilterRequested({low, high, SliceFilterRequest::Origin::Adaptive});
        return;
    }
    // Identical wire effect to setFilterWidth() — the radio stays
    // authoritative and we never persist the edges. Kept as a separate entry
    // point so the engine can distinguish its own writes from a user's
    // preset/drag for baseline tracking.
    m_filterLow  = low;
    m_filterHigh = high;
    notifyReceiveFilterIntent(SliceFilterRequest::Origin::Adaptive);
}

void SliceModel::notifyReceiveFilterIntent(SliceFilterRequest::Origin origin)
{
    const QPointer<SliceModel> alive(this);
    const quint64 revision = ++m_filterIntentRevision;
    const SliceFilterRequest request{m_filterLow, m_filterHigh, origin};
    emit filterChanged(request.lowHz, request.highHz);
    if (!alive || revision != m_filterIntentRevision) {
        return;
    }
    emit filterCommandIssued(request.lowHz, request.highHz);
    if (!alive || revision != m_filterIntentRevision) {
        return;
    }
    emit receiveFilterRequested(request);
}

void SliceModel::setRxAntenna(const QString& ant)
{
    if (m_rxAntenna == ant) { return; }
    const QString previous = m_rxAntenna;
    m_rxAntenna = ant;
    publishReceiveIntent(m_rxAntennaIntentRevision,
                         [this, ant] { emit rxAntennaChanged(ant); },
                         [this, ant, previous] { emit receiveRxAntennaRequested(ant, previous); });
}

void SliceModel::setTxAntenna(const QString& ant)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::TxAntenna;
    if (m_txAntenna == ant) { return; }
    const auto current = captureControlIntent(field);
    m_txAntenna = ant;
    emit controlRequested({field, ant});
    if (!current() || m_txAntenna != ant) { return; }
    emit txAntennaChanged(ant);
}

void SliceModel::setLocked(bool locked)
{
    m_locked = locked;
    const QPointer<SliceModel> alive(this);
    const quint64 revision = ++m_lockIntentRevision;
    if (!locked) {
        m_lockedFeedbackTimer.stop();
        setLockedFeedbackActive(false);
    }
    if (!alive || revision != m_lockIntentRevision) {
        return;
    }
    emit lockedChanged(locked);
    if (alive && revision == m_lockIntentRevision) {
        emit receiveLockRequested(locked);
    }
}

void SliceModel::notifyTuneBlockedByLock()
{
    if (!m_locked) return;
    emit tuneBlockedByLock();
    // Sustained 500ms gate so every consumer (VFO, RX applet, future
    // status-bar / spectrum / hardware LED) repaints from one source.
    setLockedFeedbackActive(true);
    m_lockedFeedbackTimer.start();
}

void SliceModel::setQsk(bool on)
{
    // QSK is read-only on the slice — controlled via CW applet break_in.
    // This setter exists for model consistency but sends no command.
    if (m_qsk == on) return;
    m_qsk = on;
    emit qskChanged(on);
}

SliceDspRequest SliceModel::currentDspRequest(SliceDspRequest::Feature feature,
                                              SliceDspRequest::Field field) const
{
    SliceDspRequest request{feature, field, false, 0};
    switch (feature) {
    case SliceDspRequest::Feature::Nb:
        request.enabled = nbOn(); request.level = m_nbLevel;
        request.kind = m_nbKind; request.fill = m_nbFill; break;
    case SliceDspRequest::Feature::Nr:
        request.enabled = m_nr; request.level = m_nrLevel; break;
    case SliceDspRequest::Feature::Anf:
        request.enabled = m_anf; request.level = m_anfLevel; break;
    case SliceDspRequest::Feature::Mn:
        request.enabled = m_mn; request.level = m_mnLevel; break;
    case SliceDspRequest::Feature::Apf:
        request.enabled = m_apf; request.level = m_apfLevel; break;
    case SliceDspRequest::Feature::Nrl:
        request.enabled = m_nrl; request.level = m_nrlLevel; break;
    case SliceDspRequest::Feature::Nrs:
        request.enabled = m_nrs; request.level = m_nrsLevel; break;
    case SliceDspRequest::Feature::Rnn:
        request.enabled = m_rnn; break;
    case SliceDspRequest::Feature::Nrf:
        request.enabled = m_nrf; request.level = m_nrfLevel; break;
    case SliceDspRequest::Feature::Anfl:
        request.enabled = m_anfl; request.level = m_anflLevel; break;
    case SliceDspRequest::Feature::Anft:
        request.enabled = m_anft; break;
    }
    return request;
}

void SliceModel::setNb(bool on)
{
    if (refuseOffThread(__func__)) { return; }
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Nb, SliceDspRequest::Field::Enabled);
        request.enabled = on;
        request.kind = on ? NoiseBlankerKind::Impulse : NoiseBlankerKind::Off;
        emit receiveDspRequested(request);
        return;
    }
    m_nbKind = on ? AetherSDR::NoiseBlankerKind::Impulse
                  : AetherSDR::NoiseBlankerKind::Off;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Nb, SliceDspRequest::Field::Enabled,
                           [this, on] {
        emit nbChanged(on);
        emit nbKindChanged(m_nbKind);
    });
}

void SliceModel::setNbKind(AetherSDR::NoiseBlankerKind kind)
{
    if (refuseOffThread(__func__)) { return; }
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Nb, SliceDspRequest::Field::Enabled);
        request.enabled = kind != NoiseBlankerKind::Off;
        request.kind = kind;
        emit receiveDspRequested(request);
        return;
    }
    m_nbKind = kind;
    // Off is not a separate verb: the kind carries it, and nbOn() follows.
    notifyReceiveDspIntent(SliceDspRequest::Feature::Nb, SliceDspRequest::Field::Enabled,
                           [this, kind] {
        emit nbChanged(kind != AetherSDR::NoiseBlankerKind::Off);
        emit nbKindChanged(kind);
    });
}

void SliceModel::setNbFill(AetherSDR::NoiseBlankerFill fill)
{
    if (refuseOffThread(__func__)) { return; }
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Nb, SliceDspRequest::Field::Fill);
        request.fill = fill;
        emit receiveDspRequested(request);
        return;
    }
    if (m_nbFill == fill) return;
    m_nbFill = fill;
    // No wire text: there is no Flex command for it. This is a parameter of a
    // blanker that only exists on this host.
    notifyReceiveDspIntent(SliceDspRequest::Feature::Nb, SliceDspRequest::Field::Fill,
                           [this, fill] { emit nbFillChanged(fill); });
}

void SliceModel::setNr(bool on)
{
    if (refuseOffThread(__func__)) { return; }
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Nr, SliceDspRequest::Field::Enabled);
        request.enabled = on;
        emit receiveDspRequested(request);
        return;
    }
    m_nr = on;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Nr, SliceDspRequest::Field::Enabled,
                           [this, on] { emit nrChanged(on); });
}

void SliceModel::setAnf(bool on)
{
    if (refuseOffThread(__func__)) { return; }
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Anf, SliceDspRequest::Field::Enabled);
        request.enabled = on;
        emit receiveDspRequested(request);
        return;
    }
    m_anf = on;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Anf, SliceDspRequest::Field::Enabled,
                           [this, on] { emit anfChanged(on); });
}

// NO sendCommand(). There is no Flex wire text for this — a Flex notches with
// TNFs, which are a different instrument (see RadioCapabilities::hasManualNotch)
// — so the intent goes to the seam and nowhere else. Inventing a `slice set
// <id> mn=` verb would send a command no radio answers and make the control
// look wired on a family that does not have it.
void SliceModel::setMn(bool on)
{
    if (refuseOffThread(__func__)) { return; }
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Mn, SliceDspRequest::Field::Enabled);
        request.enabled = on;
        emit receiveDspRequested(request);
        return;
    }
    if (m_mn == on) return;
    m_mn = on;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Mn, SliceDspRequest::Field::Enabled,
                           [this, on] { emit mnChanged(on); });
}

// v4 DSP toggles — command keys differ from status keys (FlexLib Slice.cs)
void SliceModel::setNrl(bool on)
{
    if (refuseOffThread(__func__)) { return; }
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Nrl, SliceDspRequest::Field::Enabled);
        request.enabled = on;
        emit receiveDspRequested(request);
        return;
    }
    m_nrl = on;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Nrl, SliceDspRequest::Field::Enabled,
                           [this, on] { emit nrlChanged(on); });
}

void SliceModel::setNrs(bool on)
{
    if (refuseOffThread(__func__)) { return; }
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Nrs, SliceDspRequest::Field::Enabled);
        request.enabled = on;
        emit receiveDspRequested(request);
        return;
    }
    m_nrs = on;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Nrs, SliceDspRequest::Field::Enabled,
                           [this, on] { emit nrsChanged(on); });
}

void SliceModel::setRnn(bool on)
{
    if (refuseOffThread(__func__)) { return; }
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Rnn, SliceDspRequest::Field::Enabled);
        request.enabled = on;
        emit receiveDspRequested(request);
        return;
    }
    m_rnn = on;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Rnn, SliceDspRequest::Field::Enabled,
                           [this, on] { emit rnnChanged(on); });
}

void SliceModel::setNrf(bool on)
{
    if (refuseOffThread(__func__)) { return; }
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Nrf, SliceDspRequest::Field::Enabled);
        request.enabled = on;
        emit receiveDspRequested(request);
        return;
    }
    m_nrf = on;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Nrf, SliceDspRequest::Field::Enabled,
                           [this, on] { emit nrfChanged(on); });
}

void SliceModel::setAnfl(bool on)
{
    if (refuseOffThread(__func__)) { return; }
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Anfl, SliceDspRequest::Field::Enabled);
        request.enabled = on;
        emit receiveDspRequested(request);
        return;
    }
    m_anfl = on;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Anfl, SliceDspRequest::Field::Enabled,
                           [this, on] { emit anflChanged(on); });
}

void SliceModel::setAnft(bool on)
{
    if (refuseOffThread(__func__)) { return; }
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Anft, SliceDspRequest::Field::Enabled);
        request.enabled = on;
        emit receiveDspRequested(request);
        return;
    }
    m_anft = on;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Anft, SliceDspRequest::Field::Enabled,
                           [this, on] { emit anftChanged(on); });
}

void SliceModel::setApf(bool on)
{
    if (refuseOffThread(__func__)) { return; }
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Apf, SliceDspRequest::Field::Enabled);
        request.enabled = on;
        emit receiveDspRequested(request);
        return;
    }
    m_apf = on;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Apf, SliceDspRequest::Field::Enabled,
                           [this, on] { emit apfChanged(on); });
}

void SliceModel::setApfLevel(int v)
{
    if (refuseOffThread(__func__)) { return; }
    v = std::clamp(v, 0, 100);
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Apf, SliceDspRequest::Field::Level);
        request.level = v;
        emit receiveDspRequested(request);
        return;
    }
    if (m_apfLevel == v) return;
    m_apfLevel = v;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Apf, SliceDspRequest::Field::Level,
                           [this, v] { emit apfLevelChanged(v); });
}

void SliceModel::setNbLevel(int v)
{
    if (refuseOffThread(__func__)) { return; }
    v = std::clamp(v, 0, 100);
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Nb, SliceDspRequest::Field::Level);
        request.level = v;
        emit receiveDspRequested(request);
        return;
    }
    if (m_nbLevel == v) return;
    m_nbLevel = v;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Nb, SliceDspRequest::Field::Level,
                           [this, v] { emit nbLevelChanged(v); });
}

void SliceModel::setNrLevel(int v)
{
    if (refuseOffThread(__func__)) { return; }
    v = std::clamp(v, 0, 100);
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Nr, SliceDspRequest::Field::Level);
        request.level = v;
        emit receiveDspRequested(request);
        return;
    }
    if (m_nrLevel == v) return;
    m_nrLevel = v;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Nr, SliceDspRequest::Field::Level,
                           [this, v] { emit nrLevelChanged(v); });
}

void SliceModel::setAnfLevel(int v)
{
    if (refuseOffThread(__func__)) { return; }
    v = std::clamp(v, 0, 100);
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Anf, SliceDspRequest::Field::Level);
        request.level = v;
        emit receiveDspRequested(request);
        return;
    }
    if (m_anfLevel == v) return;
    m_anfLevel = v;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Anf, SliceDspRequest::Field::Level,
                           [this, v] { emit anfLevelChanged(v); });
}

// Position, not depth — 0 is one edge of the passband and 100 the other.
// Re-emits the enable alongside it so a drag while the notch is off still
// records where it will land, and the seam never has to remember a position it
// was not given.
void SliceModel::setMnLevel(int v)
{
    if (refuseOffThread(__func__)) { return; }
    v = std::clamp(v, 0, 100);
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Mn, SliceDspRequest::Field::Level);
        request.level = v;
        emit receiveDspRequested(request);
        return;
    }
    if (m_mnLevel == v) return;
    m_mnLevel = v;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Mn, SliceDspRequest::Field::Level,
                           [this, v] { emit mnLevelChanged(v); });
}

void SliceModel::setNrlLevel(int v)
{
    if (refuseOffThread(__func__)) { return; }
    v = std::clamp(v, 0, 100);
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Nrl, SliceDspRequest::Field::Level);
        request.level = v;
        emit receiveDspRequested(request);
        return;
    }
    if (m_nrlLevel == v) return;
    m_nrlLevel = v;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Nrl, SliceDspRequest::Field::Level,
                           [this, v] { emit nrlLevelChanged(v); });
}

void SliceModel::setNrsLevelMaximum(int maximum)
{
    if (m_nrsLevelMaximum == maximum) {
        return;
    }
    m_nrsLevelMaximum = maximum;
    // A request limit never changes radio-authoritative readback or sends intent.
    emit nrsLevelMaximumChanged(maximum);
}

void SliceModel::setNrsLevel(int v)
{
    if (refuseOffThread(__func__)) { return; }
    v = std::clamp(v, 0, m_nrsLevelMaximum);
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Nrs, SliceDspRequest::Field::Level);
        request.level = v;
        emit receiveDspRequested(request);
        return;
    }
    if (m_nrsLevel == v) return;
    m_nrsLevel = v;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Nrs, SliceDspRequest::Field::Level,
                           [this, v] { emit nrsLevelChanged(v); });
}

void SliceModel::setNrfLevel(int v)
{
    if (refuseOffThread(__func__)) { return; }
    v = std::clamp(v, 0, 100);
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Nrf, SliceDspRequest::Field::Level);
        request.level = v;
        emit receiveDspRequested(request);
        return;
    }
    if (m_nrfLevel == v) return;
    m_nrfLevel = v;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Nrf, SliceDspRequest::Field::Level,
                           [this, v] { emit nrfLevelChanged(v); });
}

void SliceModel::setAnflLevel(int v)
{
    if (refuseOffThread(__func__)) { return; }
    v = std::clamp(v, 0, 100);
    if (confirmsControls()) {
        auto request = currentDspRequest(SliceDspRequest::Feature::Anfl, SliceDspRequest::Field::Level);
        request.level = v;
        emit receiveDspRequested(request);
        return;
    }
    if (m_anflLevel == v) return;
    m_anflLevel = v;
    notifyReceiveDspIntent(SliceDspRequest::Feature::Anfl, SliceDspRequest::Field::Level,
                           [this, v] { emit anflLevelChanged(v); });
}

void SliceModel::setAgcMode(const QString& mode)
{
    applyAgcMode(mode, SliceAgcRequest::Origin::Operator);
}

void SliceModel::recallAgcMode(const QString& mode)
{
    if (!m_agcModeInReserve.isEmpty() && !m_externalReceiveAudioReplacement) {
        m_agcModeInReserve = mode;
        return;
    }
    applyAgcMode(mode, SliceAgcRequest::Origin::Recall);
}

void SliceModel::applyAgcMode(const QString& mode, SliceAgcRequest::Origin origin)
{
    if (refuseOffThread(__func__)) { return; }
    if (m_externalReceiveAudioReplacement) {
        if (m_externalReceiveAgcMode == mode) {
            return;
        }
        m_externalReceiveAgcMode = mode;
        emit externalReceiveAgcModeChanged(m_externalReceiveAgcMode);
        return;
    }

    if (confirmsControls()) {
        emit receiveAgcRequested({SliceAgcRequest::Field::Mode, mode,
            m_agcThreshold, m_agcOffLevel, origin});
        return;
    }
    if (m_agcMode == mode) {
        return;
    }
    m_agcMode = mode;
    const QPointer<SliceModel> alive(this);
    const quint64 revision = ++m_agcModeIntentRevision;
    emit agcModeChanged(mode);
    if (!alive || revision != m_agcModeIntentRevision) {
        return;
    }
    emit agcCommandIssued(m_agcMode, m_agcThreshold);
    if (!alive || revision != m_agcModeIntentRevision) {
        return;
    }
    emit receiveAgcRequested({SliceAgcRequest::Field::Mode, mode,
                              m_agcThreshold, m_agcOffLevel, origin});
}

int SliceModel::receiveAgcThresholdMinimum() const
{
    return m_externalReceiveAudioReplacement ? KiwiSdrProtocol::kAgcThresholdMinDb : 0;
}

int SliceModel::receiveAgcThresholdMaximum() const
{
    return m_externalReceiveAudioReplacement ? KiwiSdrProtocol::kAgcThresholdMaxDb : 100;
}

bool SliceModel::agcTKnobUsesOffLevel() const
{
    return receiveAgcMode() == QStringLiteral("off");
}

int SliceModel::agcTKnobMinimum() const
{
    return agcTKnobUsesOffLevel() ? 0 : receiveAgcThresholdMinimum();
}

int SliceModel::agcTKnobMaximum() const
{
    return agcTKnobUsesOffLevel() ? 100 : receiveAgcThresholdMaximum();
}

int SliceModel::agcTKnobLevel() const
{
    return agcTKnobUsesOffLevel() ? receiveAgcOffLevel() : receiveAgcThreshold();
}

// The setters clamp and de-duplicate; nothing is re-asserted here.
void SliceModel::setAgcTKnobLevel(int value)
{
    if (agcTKnobUsesOffLevel()) {
        setAgcOffLevel(value);
    } else {
        setAgcThreshold(value);
    }
}

bool SliceModel::automaticAgcThresholdActiveOrPending() const
{
    return m_automaticAgcThresholdPending
        || m_agcThresholdMode == AgcThresholdMode::Automatic;
}

bool SliceModel::agcCalibrationAllowed() const
{
    return !m_externalReceiveAudioReplacement && !automaticAgcThresholdActiveOrPending()
        && (!m_autoAgcThresholdSupported || m_agcThresholdMode.has_value())
        && (!m_agcCalibrationAuthority || m_agcCalibrationAuthority());
}

void SliceModel::recallAgcThreshold(int value)
{
    if (agcCalibrationAllowed()) {
        setAgcThreshold(value);
    }
}

void SliceModel::setAgcThresholdFromCalibration(int value)
{
    if (agcCalibrationAllowed()) {
        setAgcThreshold(value);
    }
}

void SliceModel::requestAgcThresholdMode(AgcThresholdMode mode)
{
    if (refuseOffThread("requestAgcThresholdMode")
        || (mode != AgcThresholdMode::Manual && mode != AgcThresholdMode::Automatic)) {
        return;
    }
    emit receiveAgcThresholdModeRequested(mode);
}

void SliceModel::setAutomaticAgcThresholdPending(bool pending)
{
    if (m_automaticAgcThresholdPending != pending) {
        m_automaticAgcThresholdPending = pending;
        emit agcThresholdModeChanged();
    }
}

void SliceModel::setAgcThreshold(int value)
{
    if (refuseOffThread(__func__)) { return; }
    if (m_externalReceiveAudioReplacement) {
        value = qBound(KiwiSdrProtocol::kAgcThresholdMinDb, value,
                       KiwiSdrProtocol::kAgcThresholdMaxDb);
        if (m_externalReceiveAgcThreshold == value) {
            return;
        }
        m_externalReceiveAgcThreshold = value;
        emit externalReceiveAgcThresholdChanged(m_externalReceiveAgcThreshold);
        return;
    }

    value = qBound(0, value, 100);
    const bool manualOverride = automaticAgcThresholdActiveOrPending();
    if (!confirmsControls() && m_agcThreshold == value && !manualOverride) {
        return;
    }
    const QPointer<SliceModel> alive(this);
    const quint64 revision = ++m_agcThresholdIntentRevision;
    setAutomaticAgcThresholdPending(false);
    if (!alive || revision != m_agcThresholdIntentRevision) {
        return;
    }
    if (confirmsControls()) {
        emit receiveAgcRequested({SliceAgcRequest::Field::Threshold, m_agcMode,
            value, m_agcOffLevel, SliceAgcRequest::Origin::Operator});
        return;
    }
    m_agcThreshold = value;
    emit agcThresholdChanged(value);
    if (!alive || revision != m_agcThresholdIntentRevision) {
        return;
    }
    emit agcCommandIssued(m_agcMode, m_agcThreshold);
    if (!alive || revision != m_agcThresholdIntentRevision) {
        return;
    }
    emit receiveAgcRequested({SliceAgcRequest::Field::Threshold, m_agcMode,
                              value, m_agcOffLevel,
                              SliceAgcRequest::Origin::Operator});
}

void SliceModel::setAgcOffLevel(int value)
{
    if (refuseOffThread(__func__)) { return; }
    value = qBound(0, value, 100);
    if (m_externalReceiveAudioReplacement) {
        if (m_externalReceiveAgcOffLevel == value) {
            return;
        }
        m_externalReceiveAgcOffLevel = value;
        emit externalReceiveAgcOffLevelChanged(m_externalReceiveAgcOffLevel);
        return;
    }

    if (confirmsControls()) {
        emit receiveAgcRequested({SliceAgcRequest::Field::OffLevel, m_agcMode,
            m_agcThreshold, value, SliceAgcRequest::Origin::Operator});
        return;
    }
    if (m_agcOffLevel == value) {
        return;
    }
    m_agcOffLevel = value;
    const QPointer<SliceModel> alive(this);
    const quint64 revision = ++m_agcOffLevelIntentRevision;
    emit agcOffLevelChanged(value);
    if (!alive || revision != m_agcOffLevelIntentRevision) {
        return;
    }
    emit receiveAgcRequested({SliceAgcRequest::Field::OffLevel, m_agcMode,
                              m_agcThreshold, value,
                              SliceAgcRequest::Origin::Operator});
}

void SliceModel::setWfmForceMono(bool forceMono)
{
    // Selection is intent until the prepared decoder revision is accepted.
    emit wfmForceMonoRequested(forceMono);
}

void SliceModel::setWfmDeemphasis(int microseconds)
{
    if (microseconds != 50 && microseconds != 75) { return; }
    // Requests never update observed state, even on optimistic legacy slices.
    emit wfmDeemphasisRequested(microseconds);
}

void SliceModel::setRestoreManualSquelchAfterMode(bool restore)
{
    if (refuseOffThread(__func__)) { return; }
    if (restore == m_restoreManualSquelchAfterMode
        && (!restore || m_manualSquelchRestoreMode.isEmpty()
            || m_manualSquelchRestoreMode == m_mode)) { return; }
    m_restoreManualSquelchAfterMode = restore;
    m_manualSquelchRestoreSent = false;
    m_manualSquelchRestoreMode.clear();
    if (restore) { m_squelchEchoIsManual = false; }
}

void SliceModel::suspendSquelchForDataMode()
{
    if (refuseOffThread(__func__)) { return; }
    // A shared threshold needs its manual setting back after our own Off.
    // A receiver with per-mode memory will report the returning mode's SQL.
    if (!m_perModeSquelchMemory && !externalReceiveReplacementActive() && m_squelchOn) {
        setRestoreManualSquelchAfterMode(true);
    }
    setSquelch(false, receiveSquelchLevel());
}

void SliceModel::restoreManualSquelchAfterModeChange()
{
    if (refuseOffThread(__func__) || !m_restoreManualSquelchAfterMode
        || externalReceiveReplacementActive()) { return; }
    if (m_manualSquelchRestoreSent) { return; }
    m_manualSquelchRestoreMode = m_mode;
    // The mode setter can be optimistic. Restore only after radio mode
    // readback; retained Auto levels remain non-manual until recovery echoes.
    if (m_squelchRecoveryAwaitingModeReport || m_receiveObservation.mode != m_mode) { return; }
    if (m_perModeSquelchMemory && m_squelchOnReportedForMode && m_squelchOnKnown && !m_squelchOn) {
        // The radio reported SQL Off for this returning mode; honor it rather
        // than writing squelch=1 over a different mode's stored state.
        setRestoreManualSquelchAfterMode(false);
        return;
    }
    m_manualSquelchRestoreSent = true;
    // A previous mode's snapshot must not suppress either recovery field.
    m_squelchOnKnown = false;
    m_squelchLevelKnown = false;
    if (!confirmsControls()) {
        m_squelchEnableIntentPending = true;
        m_squelchLevelIntentPending = true;
    }
    setSquelch(true, m_manualSquelchLevel);
}

void SliceModel::setDisplayAutoSquelch(bool enabled)
{
    if (refuseOffThread(__func__)) { return; }
    if (m_displayAutoSquelch == enabled) { return; }
    m_displayAutoSquelch = enabled;
    m_displayAutoSquelchLevel.reset();
    if (enabled) {
        setRestoreManualSquelchAfterMode(false);
        m_squelchEchoIsManual = false;
    }
    emit displayAutoSquelchChanged();
}

void SliceModel::setDisplayAutoSquelchMarginDb(int marginDb)
{
    if (refuseOffThread(__func__)) { return; }
    marginDb = qBound(5, marginDb, 20);
    if (m_displayAutoSquelchMarginDb == marginDb) { return; }
    m_displayAutoSquelchMarginDb = marginDb;
    m_displayAutoSquelchLevel.reset();
    emit displayAutoSquelchChanged();
}

void SliceModel::applyDisplayAutoSquelchLevel(int level)
{
    if (refuseOffThread(__func__)) { return; }
    if (!m_displayAutoSquelch) { return; }
    level = qBound(1, level, 100);
    if (m_displayAutoSquelchLevel == level) { return; }
    m_displayAutoSquelchLevel = level;
    setSquelch(true, level);
}

void SliceModel::setSquelch(bool on, int level)
{
    if (refuseOffThread(__func__)) { return; }
    if (m_externalReceiveAudioReplacement) {
        level = qBound(0, level, 99);
        const bool onChanged = (m_externalReceiveSquelchOn != on);
        const bool levelChanged = (m_externalReceiveSquelchLevel != level);
        if (!onChanged && !levelChanged) {
            return;
        }
        m_externalReceiveSquelchOn = on;
        m_externalReceiveSquelchLevel = level;
        emit externalReceiveSquelchChanged(on, level);
        return;
    }

    level = qBound(0, level, 100);
    if (confirmsControls()) {
        ++m_squelchIntentRevision;
        emit receiveSquelchRequested({on, level, true, true});
        return;
    }
    const bool onChanged = (m_squelchOn != on);
    const bool levelChanged = (m_squelchLevel != level);

    // Optimistic local changes are not fresh readback for a later reattach.
    if (onChanged) {
        m_squelchOnKnown = false;
    }
    if (levelChanged) {
        m_squelchLevelKnown = false;
    }

    m_squelchOn    = on;
    m_squelchLevel = level;
    // A nested level edit must not cancel an outer enable write. Carry the
    // pending field mask into the newest paired intent before retiring it.
    m_squelchEnableIntentPending |= onChanged;
    m_squelchLevelIntentPending |= levelChanged;

    publishReceiveIntent(m_squelchIntentRevision,
                         [this, on, level] { emit squelchChanged(on, level); },
                         [this] {
        const SliceSquelchRequest request{m_squelchOn, m_squelchLevel,
            m_squelchEnableIntentPending, m_squelchLevelIntentPending};
        m_squelchEnableIntentPending = false;
        m_squelchLevelIntentPending = false;
        emit receiveSquelchRequested(request);
    });
}

void SliceModel::setAutomaticSquelch(bool enabled, int marginDb)
{
    if (refuseOffThread(__func__) || marginDb < 5 || marginDb > 20
        || externalReceiveReplacementActive()) { return; }
    emit receiveSquelchRequested({enabled, m_squelchLevel, false, false,
        SliceSquelchRequest::Kind::Automatic, marginDb});
}

void SliceModel::setManualSquelch(bool on, int level)
{
    setRestoreManualSquelchAfterMode(false);
    const QPointer<SliceModel> alive(this);
    const quint64 expectedRevision = m_squelchIntentRevision + 1;
    setSquelch(on, level);
    // Kiwi/external-receive slices already track their own level via
    // m_externalReceiveSquelchLevel (setSquelch's early-return branch
    // above) — nothing else to record here.
    if (alive && !m_externalReceiveAudioReplacement && m_squelchIntentRevision == expectedRevision)
        setManualSquelchLevel(level);
}

void SliceModel::setExternalReceiveAutoSquelch(bool on)
{
    if (m_externalReceiveAutoSquelch == on) {
        return;
    }
    m_externalReceiveAutoSquelch = on;
    emit externalReceiveAutoSquelchChanged(on);
}

void SliceModel::setRit(bool on, int hz)
{
    if (refuseOffThread(__func__)) { return; }
    if (confirmsControls()) {
        emit ritCommandIssued(on, hz);
        return;
    }
    const auto field = SliceControlRequest::Field::Rit;
    hz = std::clamp(hz, -kIncrementalTuningMaxHz, kIncrementalTuningMaxHz);
    const auto current = captureControlIntent(field);
    m_ritOn   = on;
    m_ritFreq = hz;
    m_ritCommandInFlight = true;
    const auto resetInFlight = qScopeGuard([alive = QPointer<SliceModel>(this)] {
        if (alive) { alive->m_ritCommandInFlight = false; }
    });
    emit controlRequested({field, IncrementalTuning{on, hz}});
    if (!current()) { return; }
    emit ritCommandIssued(on, hz);
    if (!current()) { return; }
    m_ritCommandInFlight = false;
    // The members, not the arguments: a backend that answers synchronously
    // (HL2's clamp) has already corrected them.
    emit ritChanged(m_ritOn, m_ritFreq);
}

void SliceModel::setXit(bool on, int hz)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::Xit;
    hz = std::clamp(hz, -kIncrementalTuningMaxHz, kIncrementalTuningMaxHz);
    const auto current = captureControlIntent(field);
    m_xitOn   = on;
    m_xitFreq = hz;
    m_xitCommandInFlight = true;
    const auto resetInFlight = qScopeGuard([alive = QPointer<SliceModel>(this)] {
        if (alive) { alive->m_xitCommandInFlight = false; }
    });
    emit controlRequested({field, IncrementalTuning{on, hz}});
    if (!current()) { return; }
    emit xitCommandIssued(on, hz);
    if (!current()) { return; }
    m_xitCommandInFlight = false;
    emit xitChanged(m_xitOn, m_xitFreq);
}

void SliceModel::setDaxChannel(int ch)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::DaxChannel;
    ch = std::clamp(ch, 0, 8);
    if (m_daxChannel == ch) { return; }
    const auto current = captureControlIntent(field);
    m_daxChannel = ch;
    emit controlRequested({field, ch});
    if (!current()) { return; }
    emit daxChannelChanged(ch);
}

void SliceModel::setRttyMark(int hz)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::RttyMark;
    if (m_rttyMark == hz) { return; }
    const auto current = captureControlIntent(field);
    // Track explicit user override so applyChanges() won't fight an intentional
    // choice of 2125 when rtty_mark_default is non-standard.
    m_rttyMarkUserOverride = (hz == 2125 && m_rttyMarkDefault != 2125);
    m_rttyMark = hz;
    emit controlRequested({field, hz});
    if (!current()) { return; }
    emit rttyMarkChanged(hz);
}

void SliceModel::setRttyShift(int hz)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::RttyShift;
    if (m_rttyShift == hz) { return; }
    const auto current = captureControlIntent(field);
    m_rttyShift = hz;
    emit controlRequested({field, hz});
    if (!current()) { return; }
    emit rttyShiftChanged(hz);
}

void SliceModel::setDiglOffset(int hz)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::DiglOffset;
    if (m_diglOffset == hz) { return; }
    const auto current = captureControlIntent(field);
    m_diglOffset = hz;
    emit controlRequested({field, hz});
    if (!current()) { return; }
    emit diglOffsetChanged(hz);
}

void SliceModel::setDiguOffset(int hz)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::DiguOffset;
    if (m_diguOffset == hz) { return; }
    const auto current = captureControlIntent(field);
    m_diguOffset = hz;
    emit controlRequested({field, hz});
    if (!current()) { return; }
    emit diguOffsetChanged(hz);
}

void SliceModel::setTxSlice(bool on)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::TxSlice;
    const auto current = captureControlIntent(field);
    emit controlRequested({field, on});
    if (!current()) { return; }
    // Only the REQUEST to take transmit is forwarded. There is no "stop being
    // the TX slice" on a radio with one transmitter — transmit always lives
    // somewhere — so a backend is told which slice should own it, never that
    // one should stop. Clearing is what the operator does by choosing another.
    if (on) {
        emit txSliceCommandIssued();
        if (!current()) { return; }
    }
}

void SliceModel::setActive(bool on)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::ActiveSlice;
    if (confirmsControls()) {
        // Confirmed selection follows live-object admission before any UI edge;
        // a retired model must not select a reused numeric slot optimistically.
        if (on) {
            const auto current = captureControlIntent(field);
            emit controlRequested({field, true});
            if (!current()) { return; }
            emit activeSliceCommandIssued();
        }
        return;
    }
    if (on) {
        const auto current = captureControlIntent(field);
        // Optimistic (#3854 review): activeSlice() prefers the radio's active
        // flag, so waiting for the echo leaves a one-round-trip window where
        // the PREVIOUS slice still reads active and the first wheel/MIDI/
        // shortcut inputs land on it (worst over SmartLink latency). The echo
        // remains authoritative — a rejected select is corrected by status.
        if (!m_active) {
            m_active = true;
            emit activeChanged(true);
            if (!current()) { return; }
        }
        emit controlRequested({field, true});
        if (!current()) { return; }
        // Compatibility notification for test observers. Backend selection
        // (including clearing the previous slice) uses controlRequested above.
        emit activeSliceCommandIssued();
        if (!current()) { return; }
    }
}

// ─── Record/playback ────────────────────────────────────────────────────────

void SliceModel::setRecordOn(bool on)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::Record;
    captureControlIntent(field);
    emit controlRequested({field, on});
}

void SliceModel::setPlayOn(bool on)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::Play;
    captureControlIntent(field);
    emit controlRequested({field, on});
}

// ─── FM duplex/repeater setters ──────────────────────────────────────────────

void SliceModel::setFmToneMode(const QString& mode)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::FmToneMode;
    if (m_fmToneMode == mode) { return; }
    const auto current = captureControlIntent(field);
    m_fmToneMode = mode;
    emit controlRequested({field, mode});
    if (!current()) { return; }
    emit fmToneModeCommandIssued(mode);
    if (!current()) { return; }
    emit fmToneModeChanged(mode);
}

void SliceModel::setFmToneValue(const QString& value)
{
    if (refuseOffThread(__func__)) { return; }
    bool parsed = false;
    const double hz = value.toDouble(&parsed);
    if (!parsed || !std::isfinite(hz)) { return; }
    const auto field = SliceControlRequest::Field::FmToneValue;
    if (m_fmToneValue == value) { return; }
    const auto current = captureControlIntent(field);
    m_fmToneValue = value;
    emit controlRequested({field, hz});
    if (!current()) { return; }
    emit fmToneValueCommandIssued(hz);
    if (!current()) { return; }
    emit fmToneValueChanged(value);
}

void SliceModel::setFmToneRxValue(const QString& value)
{
    if (refuseOffThread(__func__)) { return; }
    bool parsed = false;
    const double hz = value.toDouble(&parsed);
    if (!parsed || !std::isfinite(hz)) { return; }
    const auto field = SliceControlRequest::Field::FmRxToneValue;
    if (m_fmToneRxValue == value) {
        return;
    }
    const auto current = captureControlIntent(field);
    m_fmToneRxValue = value;
    emit controlRequested({field, hz});
    if (!current()) { return; }
    emit fmToneRxValueCommandIssued(hz);
    if (!current()) { return; }
    emit fmToneRxValueChanged(value);
}

void SliceModel::setFmDtcs(int code, bool txReverse, bool rxReverse)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::FmDtcs;
    if (!isCanonicalDtcsCode(code)) {
        return;
    }
    const auto current = captureControlIntent(field);
    // Operator intent is not radio state. The IC-9700 echoes 1B 02, and only
    // that reply reaches applyChanges() and fmDtcsChanged().
    emit controlRequested({field, DtcsSetting{code, txReverse, rxReverse}});
    if (!current()) { return; }
    emit fmDtcsCommandIssued(code, txReverse, rxReverse);
}

void SliceModel::setRepeaterOffsetDir(const QString& dir)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::RepeaterDirection;
    if (m_repeaterOffsetDir == dir) { return; }
    const auto current = captureControlIntent(field);
    m_repeaterOffsetDir = dir;
    emit controlRequested({field, dir});
    if (!current()) { return; }
    emit repeaterOffsetDirCommandIssued(dir);
    if (!current()) { return; }
    emit repeaterOffsetDirChanged(dir);
}

void SliceModel::setFmRepeaterOffsetFreq(double mhz)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::RepeaterOffset;
    if (qFuzzyCompare(m_fmRepeaterOffsetFreq, mhz)) { return; }
    const auto current = captureControlIntent(field);
    m_fmRepeaterOffsetFreq = mhz;
    emit controlRequested({field, mhz * 1.0e6});
    if (!current()) { return; }
    emit fmRepeaterOffsetCommandIssued(mhz * 1.0e6);
    if (!current()) { return; }
    emit fmRepeaterOffsetFreqChanged(mhz);
}

void SliceModel::applyRecalledFmRepeater(const QString& direction, double offsetMhz,
                                         const QString& toneMode, double toneHz)
{
    if (refuseOffThread(__func__)) { return; }
    const QPointer<SliceModel> alive(this);
    constexpr auto field = SliceControlRequest::Field::RepeaterRecall;
    const quint64 revision = ++m_controlIntentRevisions[static_cast<size_t>(field)];
    const auto current = [alive, revision] {
        return alive && alive->m_controlIntentRevisions[static_cast<size_t>(field)] == revision;
    };
    // Local-memory radios have no vendor memory command to decode back through
    // the model.  Apply the requested snapshot locally as one unit, then emit a
    // grouped backend intent rather than four individual control requests.
    // RadioModel calls it only for the local-memory path.
    applyRecalledFmRepeaterState(
        direction, offsetMhz, toneMode, toneHz, 0.0);
    if (!current()) { return; }
    emit controlRequested({field, RepeaterSetting{direction, offsetMhz * 1.0e6, toneMode, toneHz},
                           SliceControlRequest::Origin::RadioDefaultRestore});
    if (!current()) { return; }
    emit fmRepeaterRecallCommandIssued(direction, offsetMhz * 1.0e6,
                                       toneMode, toneHz);
    if (!current()) { return; }
}

void SliceModel::applyRecalledFmRepeaterState(
    const QString& direction, double offsetMhz,
    const QString& toneMode, double toneValue, double rxToneValue,
    int dtcsCode, bool dtcsTxReverse, bool dtcsRxReverse)
{
    if (m_repeaterOffsetDir != direction) {
        m_repeaterOffsetDir = direction;
        emit repeaterOffsetDirChanged(direction);
    }
    if (!qFuzzyCompare(m_fmRepeaterOffsetFreq, offsetMhz)) {
        m_fmRepeaterOffsetFreq = offsetMhz;
        emit fmRepeaterOffsetFreqChanged(offsetMhz);
    }
    const QString toneText = QString::number(toneValue, 'f', 1);
    if (m_fmToneValue != toneText) {
        m_fmToneValue = toneText;
        emit fmToneValueChanged(m_fmToneValue);
    }
    const QString rxToneText = QString::number(rxToneValue, 'f', 1);
    if (rxToneValue > 0.0 && m_fmToneRxValue != rxToneText) {
        m_fmToneRxValue = rxToneText;
        emit fmToneRxValueChanged(m_fmToneRxValue);
    }
    if (dtcsCode >= 0 && (m_fmDtcsCode != dtcsCode
        || m_fmDtcsTxReverse != dtcsTxReverse
        || m_fmDtcsRxReverse != dtcsRxReverse)) {
        m_fmDtcsCode = dtcsCode;
        m_fmDtcsTxReverse = dtcsTxReverse;
        m_fmDtcsRxReverse = dtcsRxReverse;
        emit fmDtcsChanged(dtcsCode, dtcsTxReverse, dtcsRxReverse);
    }
    if (m_fmToneMode != toneMode) {
        m_fmToneMode = toneMode;
        emit fmToneModeChanged(toneMode);
    }
}

double SliceModel::txOffsetForDirection(const QString& dir, double magnitudeMhz)
{
    const double magnitude = std::abs(magnitudeMhz);
    if (dir == QLatin1String("up"))   return  magnitude;
    if (dir == QLatin1String("down")) return -magnitude;
    return 0.0;   // simplex, and anything not a duplex direction
}

double SliceModel::effectiveTxOffsetMhz(const QString& mode, const QString& repeaterDir,
                                        double txOffsetMhz, bool duplexAppliesInAllModes)
{
    if (mode == QLatin1String("FM") || mode == QLatin1String("NFM")) {
        return txOffsetMhz;
    }
    if (!duplexAppliesInAllModes
        || (repeaterDir != QLatin1String("up") && repeaterDir != QLatin1String("down"))) {
        return 0.0;
    }
    // Direction arrives before the signed offset in a radio update.
    return txOffsetForDirection(repeaterDir, txOffsetMhz);
}

void SliceModel::setTxOffsetFreq(double mhz)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::TxOffset;
    if (qFuzzyCompare(m_txOffsetFreq, mhz)) { return; }
    const auto current = captureControlIntent(field);
    m_txOffsetFreq = mhz;
    emit controlRequested({field, mhz * 1.0e6});
    if (!current()) { return; }
    emit txOffsetFreqChanged(mhz);
}

void SliceModel::setFmDeviation(int hz)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::FmDeviation;
    if (m_fmDeviation == hz) { return; }
    const auto current = captureControlIntent(field);
    m_fmDeviation = hz;
    emit controlRequested({field, hz});
    if (!current()) { return; }
    emit fmDeviationChanged(hz);
}

void SliceModel::setAudioGain(float gain)
{
    if (refuseOffThread(__func__)) { return; }
    if (!std::isfinite(gain)) { return; }
    gain = qBound(0.0f, gain, 100.0f);
    if (m_externalReceiveAudioReplacement) {
        if (m_externalReceiveAudioGain == gain) {
            return;
        }
        m_externalReceiveAudioGain = gain;
        emit audioGainChanged(m_externalReceiveAudioGain);
        return;
    }

    if (confirmsControls()) {
        ++m_audioIntentRevisions[0];
        emit receiveAudioRequested({SliceAudioRequest::Field::Gain, static_cast<int>(gain)});
        return;
    }
    if (m_audioGain == gain) return;
    m_audioGain = gain;
    publishReceiveIntent(m_audioIntentRevisions[0],
                         [this, gain] { emit audioGainChanged(gain); },
                         [this, gain] {
        emit receiveAudioRequested({SliceAudioRequest::Field::Gain, static_cast<int>(gain)});
    });
}

void SliceModel::setRfGain(float gain)
{
    if (refuseOffThread(__func__)) { return; }
    if (!std::isfinite(gain) || double(gain) < std::numeric_limits<int>::min()
        || double(gain) > std::numeric_limits<int>::max()) { return; }
    const auto field = SliceControlRequest::Field::RfGain;
    captureControlIntent(field);
    m_rfGain = gain;
    emit controlRequested({field, static_cast<int>(gain)});
}

void SliceModel::setAudioMute(bool mute)
{
    if (refuseOffThread(__func__)) { return; }
    const bool previousVisibleMute = audioMute();
    if (m_externalReceiveAudioReplacement) {
        if (m_externalReceiveAudioMute == mute) {
            return;
        }
        m_externalReceiveAudioMute = mute;
        if (audioMute() != previousVisibleMute) {
            emit audioMuteChanged(audioMute());
        }
        return;
    }
    if (m_decodedAudioReplacement) {
        if (m_decodedAudioMute != mute) {
            m_decodedAudioMute = mute;
            emit audioMuteChanged(mute);
        }
        return;
    }

    if (confirmsControls()) {
        ++m_audioIntentRevisions[1];
        emit receiveAudioRequested({SliceAudioRequest::Field::Mute, int(mute)});
        return;
    }
    if (m_audioMute == mute) return;
    m_audioMute = mute;
    publishReceiveIntent(m_audioIntentRevisions[1],
                         [this, previousVisibleMute] {
        if (audioMute() != previousVisibleMute) {
            emit audioMuteChanged(audioMute());
        }
    }, [this, mute] { emit receiveAudioRequested({SliceAudioRequest::Field::Mute, int(mute)}); });
}

void SliceModel::setDecodedAudioReplacement(bool active)
{
    if (refuseOffThread(__func__) || active == m_decodedAudioReplacement) { return; }
    m_decodedAudioReplacement = active;
    if (active) {
        m_decodedAudioMute = m_audioMute;
        if (!m_audioMute) {
            m_audioMute = true;
            emit receiveAudioRequested({SliceAudioRequest::Field::Mute, 1,
                                        SliceAudioRequest::Origin::ExternalReceiveSuppression});
        }
        return;
    }
    // An external receiver keeps the radio muted and restores it itself.
    if (!m_externalReceiveAudioReplacement && m_audioMute != m_decodedAudioMute) {
        m_audioMute = m_decodedAudioMute;
        emit receiveAudioRequested({SliceAudioRequest::Field::Mute, int(m_audioMute)});
    }
}

void SliceModel::setExternalReceiveAudioReplacementMute(bool active,
                                                        bool restoreMute)
{
    const QPointer<SliceModel> alive(this);
    const bool previousReplacement = m_externalReceiveAudioReplacement;
    const bool previousVisibleMute = audioMute();
    const float previousVisibleGain = audioGain();
    const int previousVisiblePan = audioPan();
    const QString previousReceiveAgcMode = receiveAgcMode();
    const int previousReceiveAgcThreshold = receiveAgcThreshold();
    const int previousReceiveAgcOffLevel = receiveAgcOffLevel();
    const bool previousReceiveSquelchOn = receiveSquelchOn();
    const int previousReceiveSquelchLevel = receiveSquelchLevel();
    const bool previousExternalAutoSquelch = m_externalReceiveAutoSquelch;
    if (active) {
        // Only snapshot the Flex gain/pan on the false→true transition. Calling
        // this again while replacement is already active (e.g. switching from
        // one Kiwi RX source to another) must not clobber the external volume
        // the user has since adjusted — see #4300.
        if (!m_externalReceiveAudioReplacement) {
            m_externalReceiveAudioGain = m_audioGain;
            m_externalReceiveAudioPan = m_audioPan;
            m_externalReceiveAudioMute = false;
            m_externalReceiveAudioReplacement = true;
        }
        m_externalReceiveFlexAudioSuppressed = true;
        if (!m_audioMute) {
            m_audioMute = true;
            emit receiveAudioRequested({SliceAudioRequest::Field::Mute, 1,
                                        SliceAudioRequest::Origin::ExternalReceiveSuppression});
            if (!alive) {
                return;
            }
        }
    } else {
        m_externalReceiveAudioReplacement = false;
        m_externalReceiveFlexAudioSuppressed = false;
        m_externalReceiveAutoSquelch = false;
        if (m_audioMute != restoreMute) {
            m_audioMute = restoreMute;
            emit receiveAudioRequested({SliceAudioRequest::Field::Mute, int(restoreMute),
                                        SliceAudioRequest::Origin::ExternalReceiveSuppression});
            if (!alive) {
                return;
            }
        }
    }
    if (audioMute() != previousVisibleMute) {
        emit audioMuteChanged(audioMute());
    }
    if (audioGain() != previousVisibleGain) {
        emit audioGainChanged(audioGain());
    }
    if (audioPan() != previousVisiblePan) {
        emit audioPanChanged(audioPan());
    }
    if (receiveAgcMode() != previousReceiveAgcMode) {
        if (m_externalReceiveAudioReplacement) {
            emit externalReceiveAgcModeChanged(receiveAgcMode());
        } else {
            emit agcModeChanged(agcMode());
        }
    }
    if (receiveAgcThreshold() != previousReceiveAgcThreshold) {
        if (m_externalReceiveAudioReplacement) {
            emit externalReceiveAgcThresholdChanged(receiveAgcThreshold());
        } else {
            emit agcThresholdChanged(agcThreshold());
        }
    }
    if (receiveAgcOffLevel() != previousReceiveAgcOffLevel) {
        if (m_externalReceiveAudioReplacement) {
            emit externalReceiveAgcOffLevelChanged(receiveAgcOffLevel());
        } else {
            emit agcOffLevelChanged(agcOffLevel());
        }
    }
    if (receiveSquelchOn() != previousReceiveSquelchOn
        || receiveSquelchLevel() != previousReceiveSquelchLevel) {
        if (m_externalReceiveAudioReplacement) {
            emit externalReceiveSquelchChanged(receiveSquelchOn(),
                                               receiveSquelchLevel());
        } else {
            emit squelchChanged(squelchOn(), squelchLevel());
        }
    }
    if (m_externalReceiveAutoSquelch != previousExternalAutoSquelch) {
        emit externalReceiveAutoSquelchChanged(m_externalReceiveAutoSquelch);
    }
    if (m_externalReceiveAudioReplacement != previousReplacement) {
        emit externalReceiveReplacementChanged(m_externalReceiveAudioReplacement);
    }
}

void SliceModel::prepareExternalReceiveAudioReplacementBandRecall(
    bool restoreMute)
{
    if (!m_externalReceiveAudioReplacement) {
        return;
    }

    // Keep the KiwiSDR-facing gain/pan/mute presentation active, but suspend
    // the radio-mute reassertion until MainWindow observes the recalled slice
    // state and re-arms the replacement. FLEX persists audio_mute in the
    // outgoing band-stack entry, so this command must precede band=<key>.
    m_externalReceiveFlexAudioSuppressed = false;
    if (m_audioMute == restoreMute) {
        return;
    }
    m_audioMute = restoreMute;
    emit receiveAudioRequested({SliceAudioRequest::Field::Mute, int(restoreMute),
                                SliceAudioRequest::Origin::ExternalReceiveSuppression});
}

void SliceModel::setDiversity(bool on)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::Diversity;
    if (m_diversity == on) { return; }
    const auto current = captureControlIntent(field);
    m_diversity = on;
    emit controlRequested({field, on});
    if (!current()) { return; }
    emit diversityChanged(on);
}

void SliceModel::setEscEnabled(bool on)
{
    if (refuseOffThread(__func__)) { return; }
    const auto field = SliceControlRequest::Field::EscEnabled;
    if (m_escEnabled == on) { return; }
    const auto current = captureControlIntent(field);
    m_escEnabled = on;
    // FlexLib: only diversity parent sends ESC commands (Slice.cs:3367)
    // SmartSDR pcap: uses "on"/"off" not "1"/"0"
    if (!m_diversityChild) {
        emit controlRequested({field, on});
        if (!current()) { return; }
    }
    emit escEnabledChanged(on);
}

void SliceModel::setEscGain(float gain, bool always)
{
    if (refuseOffThread(__func__)) { return; }
    if (!std::isfinite(gain)) { return; }
    const auto field = SliceControlRequest::Field::EscGain;
    gain = std::clamp(gain, 0.0f, 2.0f);
    if (!always && qFuzzyCompare(m_escGain, gain)) { return; }
    const auto current = captureControlIntent(field);
    m_escGain = gain;
    if (!m_diversityChild) {
        emit controlRequested({field, double(gain)});
        if (!current()) { return; }
    }
    emit escGainChanged(gain);
}

void SliceModel::setEscPhaseShift(float deg, bool always)
{
    if (refuseOffThread(__func__)) { return; }
    if (!std::isfinite(deg)) { return; }
    const auto field = SliceControlRequest::Field::EscPhase;
    if (!always && qFuzzyCompare(m_escPhaseShift, deg)) { return; }
    const auto current = captureControlIntent(field);
    m_escPhaseShift = deg;
    if (!m_diversityChild) {
        emit controlRequested({field, double(deg)});
        if (!current()) { return; }
    }
    emit escPhaseShiftChanged(deg);
}

void SliceModel::setAudioPan(int pan)
{
    if (refuseOffThread(__func__)) { return; }
    pan = qBound(0, pan, 100);
    if (m_externalReceiveAudioReplacement) {
        if (m_externalReceiveAudioPan == pan) {
            return;
        }
        ++m_audioIntentRevisions[2];
        m_externalReceiveAudioPan = pan;
        emit audioPanChanged(m_externalReceiveAudioPan);
        return;
    }

    if (confirmsControls()) {
        ++m_audioIntentRevisions[2];
        emit receiveAudioRequested({SliceAudioRequest::Field::Pan, pan});
        return;
    }
    if (m_audioPan == pan) return;
    m_audioPan = pan;
    publishReceiveIntent(m_audioIntentRevisions[2],
                         [this, pan] { emit audioPanChanged(pan); },
                         [this, pan] { emit receiveAudioRequested({SliceAudioRequest::Field::Pan, pan}); });
}

void SliceModel::centerAudioPan()
{
    constexpr int kCenter = 50;
    if (refuseOffThread(__func__)) { return; }
    const QPointer<SliceModel> alive(this);
    setAudioPan(kCenter);
    if (!alive || !m_externalReceiveAudioReplacement || m_audioPan == kCenter) { return; }
    m_audioPan = kCenter;
    emit receiveAudioRequested({SliceAudioRequest::Field::Pan, kCenter});
}

// ─── Status updates from radio ────────────────────────────────────────────────

void SliceModel::emitLetterRefresh()
{
    emit letterChanged(letter());
}

void SliceModel::applyChanges(const SliceDelta& d)
{
    const QPointer<SliceModel> alive(this);
    const bool chainChanged = d.chainMode && m_chainMode != *d.chainMode;
    if (chainChanged) {
        m_chainMode = *d.chainMode;
    }
    if (d.hardwareDataMode && *d.hardwareDataMode >= 0) {
        m_hardwareDataMode = *d.hardwareDataMode;
    }
    const ReceiveObservation previousObservation = m_receiveObservation;
    bool dspParametersReported = false;
    for (auto it = d.dspParameters.cbegin(); it != d.dspParameters.cend(); ++it) {
        if (validDspParameterValue(it.key(), it.value())) {
            m_dspParameters.insert(it.key(), it.value());
            m_dspParameterRevisions.insert(it.key(), m_dspParametersRevision + 1);
            dspParametersReported = true;
        }
    }
    if (dspParametersReported) {
        ++m_dspParametersRevision;
    }
    using Report = SliceDelta::ModeFilterReport;
    const bool freshMode = d.modeFilterReport == Report::AsPublished || d.modeFilterReport == Report::ModeOnly;
    const bool freshWidth = d.modeFilterReport == Report::AsPublished || d.modeFilterReport == Report::WidthOnly;
    const bool settlingSquelch = d.mode && m_squelchRecoveryAwaitingModeReport;
    if (d.mode) {
        if (freshMode) { ++m_receiveReportCounts.mode; }
        // The IF width can arrive later than the VFO mode. A width from
        // before this report cannot confirm the new mode's passband.
        if (freshMode || m_receiveObservation.mode != d.mode) {
            m_receiveReportCounts.lowReportedForMode = false;
            m_receiveReportCounts.highReportedForMode = false;
            m_receiveReportCounts.squelchOnForMode.reset();
        }
        m_squelchRecoveryAwaitingModeReport = false;
        // A mode change invalidates the old mode's passband. Partial filter
        // reports may restore each edge independently, never from UI state.
        if (m_receiveObservation.mode != d.mode) {
            m_receiveObservation.filterLowHz.reset();
            m_receiveObservation.filterHighHz.reset();
            // A mode poll does not invalidate current-session SQL on reattach.
            // Only the recovery decision needs mode-specific provenance.
            m_squelchOnReportedForMode = false;
            if (m_manualSquelchRestoreSent && !m_manualSquelchRestoreMode.isEmpty()
                && *d.mode != m_manualSquelchRestoreMode) {
                setRestoreManualSquelchAfterMode(false);
            }
        }
        m_receiveObservation.mode = d.mode->isEmpty() || d.mode->size() > 32
            ? std::nullopt : d.mode;
    }
    if (d.filterLow) {
        if (freshWidth) { ++m_receiveReportCounts.filterLow; }
        if (freshWidth || d.filterLow != m_receiveObservation.filterLowHz) {
            m_receiveReportCounts.lowReportedForMode = freshWidth;
        }
        m_receiveObservation.filterLowHz = d.filterLow;
    }
    if (d.filterHigh) {
        if (freshWidth) { ++m_receiveReportCounts.filterHigh; }
        if (freshWidth || d.filterHigh != m_receiveObservation.filterHighHz) {
            m_receiveReportCounts.highReportedForMode = freshWidth;
        }
        m_receiveObservation.filterHighHz = d.filterHigh;
    }
    if (d.squelchOn && d.modeFilterReport != Report::Snapshot && !m_squelchRecoveryAwaitingModeReport) {
        m_receiveReportCounts.squelchOnForMode = d.squelchOn;
    }
    if (d.audioGain) {
        const double gain = *d.audioGain;
        m_receiveObservation.gain = std::isfinite(gain) && gain >= 0 && gain <= 100
                && std::floor(gain) == gain
            ? std::optional<int>(static_cast<int>(gain)) : std::nullopt;
    }
    if (d.audioMute) {
        m_receiveObservation.muted = d.audioMute;
    }
    if (d.agcThreshold) {
        m_receiveObservation.agcThreshold = *d.agcThreshold >= 0 && *d.agcThreshold <= 100
            ? d.agcThreshold : std::nullopt;
    }
    if (d.nb) {
        m_receiveObservation.noiseBlanker = d.nb;
    }
    if (d.nr) {
        m_receiveObservation.noiseReduction = d.nr;
    }
    if (d.ritOn) {
        m_receiveObservation.ritEnabled = d.ritOn;
    }
    if (d.ritFreq) {
        m_receiveObservation.ritOffsetHz = d.ritFreq;
    }
    // aetherd RFC 2.3: the Flex slice-status wire decode moved to
    // FlexSliceStatus::decodeValues, carried in the typed slice observation
    // with normalized, canonically-named typed values. This applies those
    // canonical keys — no SmartSDR key names or "1"/string parsing remain here;
    // only the model's business logic (filter-polarity normalization, the
    // override re-pushes, change-gating, emit ordering) stays. Present-only:
    // each key is applied iff the wire reported it.
    bool freqChanged   = false;
    bool modeChanged_  = false;
    bool filterChanged_= false;

    // Panadapter assignment
    if (d.panId.has_value()) {
        const QString p = *d.panId;
        if (m_panId != p) {
            m_panId = p;
            emit panIdChanged(m_panId);
        }
    }

    // Per-client display letter (Multi-Flex assigns independently of sliceId).
    if (d.letter.has_value()) {
        const QString newLetter = *d.letter;
        if (newLetter != m_letter) {
            m_letter = newLetter;
            emit letterChanged(letter());
        }
    }

    if (d.frequency.has_value()) {
        const double f = *d.frequency;
        m_frequencyReportedKnown = std::isfinite(f)
            && f > 0.0 && f <= kMaximumReportedFrequencyMhz;
        m_reportedFrequency = m_frequencyReportedKnown ? f : 0.0;
        // qFuzzyCompare fails when either value is 0.0 — use explicit epsilon
        if (std::abs(m_frequency - f) > 1e-9) {
            m_frequency = f;
            freqChanged = true;
            // Band change clears any user override so rtty_mark_default is
            // restored if the radio resets the mark in the same status update.
            m_rttyMarkUserOverride = false;
        }
    }
    if (d.mode.has_value()) {
        const QString m = *d.mode;
        const std::optional<DigitalVoiceModeId> previousMode =
            DigitalVoiceModeRegistry::modeForRadioMode(m_mode);
        const std::optional<DigitalVoiceModeId> incomingMode =
            DigitalVoiceModeRegistry::modeForRadioMode(m);
        bool acceptIncomingMode = true;
        if (incomingMode.has_value()) {
            const DigitalVoiceModeDescriptor& descriptor =
                DigitalVoiceModeRegistry::descriptor(incomingMode.value());
            const QString restoreMode = !m_modeBeforeDigitalVoice.isEmpty()
                ? m_modeBeforeDigitalVoice
                : (previousMode.has_value() ? descriptor.underlyingMode : m_mode);
            DigitalVoiceModeRegistry& registry = DigitalVoiceModeRegistry::instance();
            QString error;
            if (!descriptor.requiresLocalHelper
                && !registry.isModeActive(incomingMode.value())) {
                // Not ours yet (a slice restored while our registration is still
                // unanswered), or another client's. The mode is the radio's to
                // report, so it stands. Whoever activates the mode applies this
                // report again to claim the slice.
                registry.releaseSlice(m_id, m_digitalVoiceInstance);
                if (!previousMode.has_value()) { m_modeBeforeDigitalVoice = restoreMode; }
            } else if (!registry.claimSlice(
                    incomingMode.value(), m_id, restoreMode, &error, m_digitalVoiceInstance)) {
                qWarning().noquote()
                    << "SliceModel: radio reported conflicting digital-voice slice:"
                    << error;
                acceptIncomingMode = false;
                const QString correctedMode = previousMode.has_value()
                    ? restoreMode
                    : m_mode;
                if (m_mode != correctedMode) {
                    m_mode = correctedMode;
                    modeChanged_ = true;
                }
                m_modeBeforeDigitalVoice.clear();
                emit modeChangeRequested(correctedMode);
            } else if (!previousMode.has_value()) {
                m_modeBeforeDigitalVoice = restoreMode;
            }
        } else if (previousMode.has_value()) {
            DigitalVoiceModeRegistry::instance().releaseSlice(m_id, m_digitalVoiceInstance);
            m_modeBeforeDigitalVoice.clear();
        }

        if (acceptIncomingMode && m_mode != m) {
            m_mode = m;
            modeChanged_ = true;
        }
    }
    if (d.filterLow.has_value() && d.filterHigh.has_value()) {
        // Full pair: adopt the wire values, then normalize polarity. The radio
        // sometimes reports wrong-polarity offsets after session restore
        // (negative for USB/DIGU), and it ALWAYS reports FDVL in USB form
        // (positive — FlexLib Slice.cs:543-546 knows FDV only as USB-family)
        // while the client stores lower-sideband modes negative (overlay,
        // hit-testing and preset math: lo=-widthHz, hi=-95). #3092 excluded
        // FDV because the old anchored flip discarded one asymmetric edge;
        // normalizeFilterPolarity()'s mirror preserves both edges (#3434).
        m_filterLow  = *d.filterLow;
        m_filterHigh = *d.filterHigh;
        if (!confirmsControls()) { normalizeFilterPolarity(); }
        filterChanged_ = true;
    } else if (d.filterLow.has_value() || d.filterHigh.has_value()) {
        // One edge without the other. The stored form can legitimately differ
        // from the wire form (FDVL: stored negative, wire positive), and under
        // the mirror a single wire edge maps to the OPPOSITE stored edge
        // (wire filter_hi=3000 for FDVL means stored filterLow=-3000). Merging
        // a wrong-form edge directly would build a carrier-straddling passband
        // that neither pair guard can fix (#3434 review). Sign-gate per edge:
        // wrong-form → crosswise with negation; canonical-form → direct.
        // Applying this rule to both edges of a pair reproduces the pair
        // mirror exactly, so it is a strict generalization.
        const bool haveLo = d.filterLow.has_value();
        const int v = haveLo ? *d.filterLow : *d.filterHigh;
        const bool wrongForm = !confirmsControls()
            && ((filterPolarityLsbFamily(m_mode) && v > 0)
                || (filterPolarityUsbFamily(m_mode) && v < 0));
        if (wrongForm) {
            if (haveLo) {
                m_filterHigh = -v;
            } else {
                m_filterLow = -v;
            }
        } else {
            if (haveLo) {
                m_filterLow = v;
            } else {
                m_filterHigh = v;
            }
        }
        filterChanged_ = true;
    } else if (modeChanged_ && !confirmsControls()) {
        // Mode changed with NO filter keys in the same delta (a second client
        // flipping FDVU→FDVL mid-session — the reporter's MultiFlex setup).
        // The stored polarity may now be wrong for the new mode; the mirror is
        // sign-guarded and idempotent, so re-running it is safe and fixes the
        // stale-side overlay without waiting for the next filter echo (#3434).
        if (normalizeFilterPolarity()) {
            filterChanged_ = true;
        }
    }
    if (d.modeList.has_value()) {
        const QStringList modes = *d.modeList;
        if (modes != m_modeList) {
            m_modeList = modes;
            emit modeListChanged(modes);
        }
    }
    if (d.active.has_value()) {
        bool a = *d.active;
        if (a != m_active) {
            m_active = a;
            emit activeChanged(a);
        }
    }
    if (d.inCapture.has_value() && *d.inCapture != m_inCapture) {
        m_inCapture = *d.inCapture;
        emit inCaptureChanged(m_inCapture);
    }
    if (d.txSlice.has_value()) {
        bool tx = *d.txSlice;
        if (tx != m_txSlice) {
            m_txSlice = tx;
            emit txSliceChanged(tx);
        }
    }
    if (d.rfGain.has_value()) {
        float g = float(*d.rfGain);
        if (m_rfGain != g) { m_rfGain = g; emit rfGainChanged(g); }
    }
    if (d.audioGain.has_value()) {
        float g = float(*d.audioGain);
        if (m_audioGain != g) {
            const float previousVisibleGain = audioGain();
            m_audioGain = g;
            if (audioGain() != previousVisibleGain) {
                emit audioGainChanged(audioGain());
            }
        }
    }
    if (d.audioPan.has_value()) {
        const int previousVisiblePan = audioPan();
        m_audioPan = *d.audioPan;
        if (audioPan() != previousVisiblePan) {
            emit audioPanChanged(audioPan());
        }
    }
    if (d.audioMute.has_value()) {
        bool mute = *d.audioMute;
        if (mute != m_audioMute) {
            const bool previousVisibleMute = audioMute();
            m_audioMute = mute;
            if (((m_externalReceiveAudioReplacement && m_externalReceiveFlexAudioSuppressed)
                 || m_decodedAudioReplacement) && !m_audioMute) {
                m_audioMute = true;
                emit receiveAudioRequested({SliceAudioRequest::Field::Mute, 1,
                                            SliceAudioRequest::Origin::ExternalReceiveSuppression});
                if (!alive) {
                    return;
                }
            }
            if (audioMute() != previousVisibleMute) {
                emit audioMuteChanged(audioMute());
            }
        }
    } else if (d.inUse.value_or(false) && m_audioMute) {
        // Full status w/o audio_mute key → radio reset to default (0)
        // on (re)connect. Resync so UI doesn't show a stale 🔇 while
        // audio is actually playing. FLEX may persist audio_mute in a band-
        // stack entry; the handoff path above prevents our Kiwi-only mute from
        // becoming that persisted value (#4209).
        if ((m_externalReceiveAudioReplacement && m_externalReceiveFlexAudioSuppressed)
            || m_decodedAudioReplacement) {
            emit receiveAudioRequested({SliceAudioRequest::Field::Mute, 1,
                                        SliceAudioRequest::Origin::ExternalReceiveSuppression});
            if (!alive) {
                return;
            }
        } else {
            const bool previousVisibleMute = audioMute();
            m_audioMute = false;
            if (audioMute() != previousVisibleMute) {
                emit audioMuteChanged(audioMute());
            }
        }
    }
    // Parse child/parent flags before emitting diversityChanged so handlers
    // can check isDiversityChild() to gate ESC panel visibility.
    const bool previousDiversityChild = m_diversityChild;
    const bool previousDiversityParent = m_diversityParent;
    const bool previousDiversity = m_diversity;
    const int previousDiversityIndex = m_diversityIndex;
    if (d.diversityChild.has_value()) {
        m_diversityChild = *d.diversityChild;
    }
    if (d.diversityParent.has_value()) {
        m_diversityParent = *d.diversityParent;
    }
    if (d.diversity.has_value()) {
        m_diversity = *d.diversity;
    }
    if (d.diversityIndex.has_value()) {
        m_diversityIndex = *d.diversityIndex;
    }
    if (m_diversityChild != previousDiversityChild
        || m_diversityParent != previousDiversityParent
        || m_diversity != previousDiversity
        || m_diversityIndex != previousDiversityIndex) {
        emit diversityChanged(m_diversity);
    }

    // ESC (Enhanced Signal Clarity) — diversity beamforming ("1"/"on" → bool
    // is normalized in the backend decode).
    if (d.esc.has_value()) {
        bool on = *d.esc;
        if (on != m_escEnabled) { m_escEnabled = on; emit escEnabledChanged(on); }
    }
    if (d.escGain.has_value()) {
        float g = float(*d.escGain);
        if (!qFuzzyCompare(m_escGain, g)) { m_escGain = g; emit escGainChanged(g); }
    }
    if (d.escPhaseShift.has_value()) {
        float p = float(*d.escPhaseShift);
        if (!qFuzzyCompare(m_escPhaseShift, p)) { m_escPhaseShift = p; emit escPhaseShiftChanged(p); }
    }
    if (d.escGain || d.escPhaseShift) { emit escReported(d.escPhaseShift, d.escGain); }

    // Slice control state (antenna lists are split+trimmed in the backend)
    if (d.rxAntennaList.has_value()) {
        const QStringList ants = *d.rxAntennaList;
        if (ants != m_rxAntennaList) {
            m_rxAntennaList = ants;
            emit rxAntennaListChanged(m_rxAntennaList);
        }
    }
    if (d.txAntennaList.has_value()) {
        const QStringList ants = *d.txAntennaList;
        if (ants != m_txAntennaList) {
            m_txAntennaList = ants;
            emit txAntennaListChanged(m_txAntennaList);
        }
    }
    if (d.rxAntenna.has_value()) {
        m_rxAntenna = *d.rxAntenna;
        emit rxAntennaChanged(m_rxAntenna);
    }
    if (d.txAntenna.has_value()) {
        m_txAntenna = *d.txAntenna;
        emit txAntennaChanged(m_txAntenna);
    }
    if (d.locked.has_value()) {
        m_locked = *d.locked;
        if (!m_locked) {
            m_lockedFeedbackTimer.stop();
            setLockedFeedbackActive(false);
        }
        emit lockedChanged(m_locked);
    }
    if (d.qsk.has_value()) {
        m_qsk = *d.qsk;
        emit qskChanged(m_qsk);
    }
    // The blanker signals fire on a real change only, as nbLevel does, so a
    // backend may echo its blanker state freely.
    if (d.nbFill.has_value() && m_nbFill != *d.nbFill) {
        m_nbFill = *d.nbFill;
        emit nbFillChanged(m_nbFill);
    }
    if (d.nbKind.has_value() || d.nb.has_value()) {
        const AetherSDR::NoiseBlankerKind oldKind = m_nbKind;
        const bool wasOn = nbOn();
        // The KIND wins where a backend sent one: it knows which blanker is
        // running. A bare `nb` is a radio's echo, and a bool is all a radio-side
        // blanker has to say — so it must not clobber a host kind with a
        // downgrade. "Blanker on" is still true of a slice running Advanced, so
        // only the Off<->on transitions are taken from it.
        if (d.nbKind.has_value()) {
            m_nbKind = *d.nbKind;
        } else if (!*d.nb) {
            m_nbKind = AetherSDR::NoiseBlankerKind::Off;
        } else if (m_nbKind == AetherSDR::NoiseBlankerKind::Off) {
            m_nbKind = AetherSDR::NoiseBlankerKind::Impulse;
        }
        if (nbOn() != wasOn) { emit nbChanged(nbOn()); }
        if (m_nbKind != oldKind) { emit nbKindChanged(m_nbKind); }
    }
    if (d.nr.has_value()) {
        m_nr = *d.nr;
        emit nrChanged(m_nr);
    }
    if (d.anf.has_value()) {
        m_anf = *d.anf;
        emit anfChanged(m_anf);
    }
    if (d.nrl.has_value()) {
        m_nrl = *d.nrl;
        emit nrlChanged(m_nrl);
    }
    if (d.nrs.has_value()) {
        m_nrs = *d.nrs;
        emit nrsChanged(m_nrs);
    }
    if (d.rnn.has_value()) {
        m_rnn = *d.rnn;
        emit rnnChanged(m_rnn);
    }
    if (d.nrf.has_value()) {
        m_nrf = *d.nrf;
        emit nrfChanged(m_nrf);
    }
    if (d.anfl.has_value()) {
        m_anfl = *d.anfl;
        emit anflChanged(m_anfl);
    }
    if (d.anft.has_value()) {
        m_anft = *d.anft;
        emit anftChanged(m_anft);
    }
    if (d.mn.has_value()) {
        m_mn = *d.mn;
        emit mnChanged(m_mn);
    }
    if (d.apf.has_value()) {
        bool v = *d.apf;
        if (m_apf != v) { m_apf = v; emit apfChanged(v); }
    }
    if (d.apfLevel.has_value()) {
        int v = *d.apfLevel;
        if (m_apfLevel != v) { m_apfLevel = v; emit apfLevelChanged(v); }
    }
    // DSP levels
    if (d.nbLevel.has_value()) {
        int v = *d.nbLevel;
        if (m_nbLevel != v) { m_nbLevel = v; emit nbLevelChanged(v); }
    }
    if (d.nrLevel.has_value()) {
        int v = *d.nrLevel;
        if (m_nrLevel != v) { m_nrLevel = v; emit nrLevelChanged(v); }
    }
    if (d.anfLevel.has_value()) {
        int v = *d.anfLevel;
        if (m_anfLevel != v) { m_anfLevel = v; emit anfLevelChanged(v); }
    }
    if (d.nrlLevel.has_value()) {
        int v = *d.nrlLevel;
        if (m_nrlLevel != v) { m_nrlLevel = v; emit nrlLevelChanged(v); }
    }
    if (d.nrsLevel.has_value()) {
        int v = *d.nrsLevel;
        if (m_nrsLevel != v) { m_nrsLevel = v; emit nrsLevelChanged(v); }
    }
    if (d.nrfLevel.has_value()) {
        int v = *d.nrfLevel;
        if (m_nrfLevel != v) { m_nrfLevel = v; emit nrfLevelChanged(v); }
    }
    if (d.anflLevel.has_value()) {
        int v = *d.anflLevel;
        if (m_anflLevel != v) { m_anflLevel = v; emit anflLevelChanged(v); }
    }
    if (d.mnLevel.has_value()) {
        int v = *d.mnLevel;
        if (m_mnLevel != v) { m_mnLevel = v; emit mnLevelChanged(v); }
    }
    // Equality-guarded like the levels above: HL2 publishes the AGC pair on every
    // emitSliceState(), and an unchanged-value agcThresholdChanged drives
    // AgcTCalibrator::onValueChanged, whose settle timer would overwrite a
    // calibration point with a mid-tune RMS reading.
    if (d.agcThresholdMode.has_value()
        && (*d.agcThresholdMode == AgcThresholdMode::Manual
            || *d.agcThresholdMode == AgcThresholdMode::Automatic)) {
        const bool clearsPending = *d.agcThresholdMode == AgcThresholdMode::Automatic;
        const bool changed = m_agcThresholdMode != d.agcThresholdMode
            || (clearsPending && m_automaticAgcThresholdPending);
        m_agcThresholdMode = d.agcThresholdMode;
        if (clearsPending) {
            m_automaticAgcThresholdPending = false;
        }
        if (changed) {
            emit agcThresholdModeChanged();
        }
    }
    if (d.agcMode.has_value()) {
        const QString v = *d.agcMode;
        if (m_agcMode != v) { m_agcMode = v; emit agcModeChanged(v); }
    }
    if (d.agcThreshold.has_value()) {
        const int v = *d.agcThreshold;
        if (m_agcThreshold != v) { m_agcThreshold = v; emit agcThresholdChanged(v); }
    }
    // Guarded for the same reason as the pair above: HL2 now publishes the
    // off-level on every emitSliceState() too, and AgcCalibrationDialog wires
    // agcOffLevelChanged to the calibrator exactly as it wires the threshold.
    if (d.agcOffLevel.has_value()) {
        const int v = *d.agcOffLevel;
        if (m_agcOffLevel != v) { m_agcOffLevel = v; emit agcOffLevelChanged(v); }
    }
    if (d.wfmDeemphasisUs && (*d.wfmDeemphasisUs == 50 || *d.wfmDeemphasisUs == 75)
        && m_wfmDeemphasisUs != *d.wfmDeemphasisUs) {
        m_wfmDeemphasisUs = *d.wfmDeemphasisUs;
        emit wfmDeemphasisChanged(m_wfmDeemphasisUs);
    }
    if (d.wfmForceMono && m_wfmForceMono != *d.wfmForceMono) {
        m_wfmForceMono = *d.wfmForceMono;
        emit wfmForceMonoChanged(m_wfmForceMono);
    }
    if (d.wfmStereoStatus) {
        const WfmStereoStatus status = *d.wfmStereoStatus;
        switch (status) {
        case WfmStereoStatus::Unavailable:
        case WfmStereoStatus::Acquiring:
        case WfmStereoStatus::Mono:
        case WfmStereoStatus::Stereo:
            if (m_wfmStereoStatus != status) {
                m_wfmStereoStatus = status;
                emit wfmStereoStatusChanged(status);
            }
            break;
        }
    }
    if (d.squelchGate) {
        const SquelchGateState gate = *d.squelchGate;
        switch (gate) {
        case SquelchGateState::Unavailable:
        case SquelchGateState::Closed:
        case SquelchGateState::Open:
            if (m_squelchGate != gate) {
                m_squelchGate = gate;
                emit squelchGateChanged(gate);
            }
            break;
        }
    }
    if (d.wfmReceptionDiagnostics) {
        WfmReceptionDiagnostics value = *d.wfmReceptionDiagnostics;
        if (!value.valid || !std::isfinite(value.pilotMagnitude)
            || value.pilotMagnitude < 0.0
            || !std::isfinite(value.pilotEngageThreshold) || !std::isfinite(value.pilotReleaseThreshold)
            || value.pilotReleaseThreshold < 0.0
            || value.pilotEngageThreshold <= value.pilotReleaseThreshold
            || value.engageBlocks == 0 || value.releaseBlocks == 0
            || value.stableDurationMs > 5000
            || value.lockDurationMs > value.observationDurationMs
            || value.stableDurationMs > value.observationDurationMs
            || (!value.pilotLocked && value.lockDurationMs != 0)) { value = {}; }
        if (m_wfmReceptionDiagnostics != value) {
            m_wfmReceptionDiagnostics = value;
            emit wfmReceptionDiagnosticsChanged(value);
        }
    }
    if (d.automaticSquelch) { m_automaticSquelch = *d.automaticSquelch; }
    if (d.automaticSquelchMarginDb && *d.automaticSquelchMarginDb >= 5
        && *d.automaticSquelchMarginDb <= 20) {
        m_automaticSquelchMarginDb = *d.automaticSquelchMarginDb;
    }
    if (d.squelchOn.has_value() || d.squelchLevel.has_value()
        || d.automaticSquelch || d.automaticSquelchMarginDb) {
        m_squelchOnKnown |= d.squelchOn.has_value();
        m_squelchLevelKnown |= d.squelchLevel.has_value();
        if (d.squelchOn.has_value()) {
            m_squelchOn = *d.squelchOn;
            m_squelchOnReportedForMode = !m_squelchRecoveryAwaitingModeReport;
            if (!m_squelchOn) {
                if (m_perModeSquelchMemory && m_manualSquelchRestoreSent
                    && m_receiveObservation.mode == m_manualSquelchRestoreMode) {
                    setRestoreManualSquelchAfterMode(false);
                }
                setDisplayAutoSquelch(false);
            }
        }
        if (d.squelchLevel.has_value()) {
            m_squelchLevel = *d.squelchLevel;
            // Adopt the echoed level as the operator's manual choice only
            // when the surface owning this slice's SQL mode says it is one
            // (see setSquelchEchoIsManual) — an Auto-computed level, or the
            // level carried by an Off-mode push, would otherwise silently
            // overwrite the threshold the operator actually chose (#4592).
            // External-receive (Kiwi) slices keep their level in
            // m_externalReceiveSquelchLevel and never read the Flex manual
            // memory, so exclude them here exactly as setManualSquelch does.
            // Engine-owned Auto publishes its retained manual threshold,
            // not a computed Auto level. Restore that memory even if the
            // attached applet already marked its echo surface Off/Auto.
            if ((m_squelchEchoIsManual || d.automaticSquelch.has_value())
                && !m_restoreManualSquelchAfterMode && !m_externalReceiveAudioReplacement) {
                setManualSquelchLevel(*d.squelchLevel);
            }
        }
        if (m_manualSquelchRestoreSent && m_squelchOnKnown && m_squelchLevelKnown
            && m_squelchOn && m_receiveObservation.mode == m_manualSquelchRestoreMode
            && m_squelchLevel == m_manualSquelchLevel) {
            setRestoreManualSquelchAfterMode(false);
            m_squelchEchoIsManual = true;
        }
        emit squelchChanged(m_squelchOn, m_squelchLevel);
    }
    // Guarded like the AGC pair: HL2 publishes RIT/XIT on every emitSliceState().
    // Inside setRit()/setXit() the value is adopted and announced there, once.
    if (d.ritOn.has_value() || d.ritFreq.has_value()) {
        const bool on = d.ritOn.value_or(m_ritOn);
        const int hz = d.ritFreq.value_or(m_ritFreq);
        if (on != m_ritOn || hz != m_ritFreq) {
            m_ritOn = on;
            m_ritFreq = hz;
            if (!m_ritCommandInFlight) emit ritChanged(m_ritOn, m_ritFreq);
        }
    }
    if (d.xitOn.has_value() || d.xitFreq.has_value()) {
        const bool on = d.xitOn.value_or(m_xitOn);
        const int hz = d.xitFreq.value_or(m_xitFreq);
        if (on != m_xitOn || hz != m_xitFreq) {
            m_xitOn = on;
            m_xitFreq = hz;
            if (!m_xitCommandInFlight) emit xitChanged(m_xitOn, m_xitFreq);
        }
    }
    if (d.daxChannel.has_value()) {
        int ch = *d.daxChannel;
        if (m_daxChannel != ch) { m_daxChannel = ch; emit daxChannelChanged(ch); }
    }
    if (d.rttyMark.has_value()) {
        int v = *d.rttyMark;
        // The radio resets rtty_mark to 2125 on band changes regardless of the
        // configured rtty_mark_default. If we know the default differs and the
        // user has not explicitly chosen 2125, push the default back.
        if (v == 2125 && m_rttyMarkDefault != 2125 && !m_rttyMarkUserOverride) {
            v = m_rttyMarkDefault;
            emit controlRequested({SliceControlRequest::Field::RttyMark, v,
                                   SliceControlRequest::Origin::RadioDefaultRestore});
        }
        if (m_rttyMark != v) { m_rttyMark = v; emit rttyMarkChanged(v); }
    }
    if (d.rttyShift.has_value()) {
        int v = *d.rttyShift;
        if (m_rttyShift != v) { m_rttyShift = v; emit rttyShiftChanged(v); }
    }
    if (d.diglOffset.has_value()) {
        int v = *d.diglOffset;
        if (m_diglOffset != v) { m_diglOffset = v; emit diglOffsetChanged(v); }
    }
    if (d.diguOffset.has_value()) {
        int v = *d.diguOffset;
        if (m_diguOffset != v) { m_diguOffset = v; emit diguOffsetChanged(v); }
    }

    // Record/playback status
    if (d.recordOn.has_value()) {
        bool on = *d.recordOn;
        if (m_recordOn != on) { m_recordOn = on; emit recordOnChanged(on); }
    }
    if (d.play.has_value()) {
        const QString v = *d.play;
        if (v == "disabled") {
            if (m_playEnabled) { m_playEnabled = false; emit playEnabledChanged(false); }
            if (m_playOn) { m_playOn = false; emit playOnChanged(false); }
        } else {
            if (!m_playEnabled) { m_playEnabled = true; emit playEnabledChanged(true); }
            bool on = (v == "1");
            if (m_playOn != on) { m_playOn = on; emit playOnChanged(on); }
        }
    }

    // FM duplex/repeater status (lowercase normalization done in the backend)
    if (d.fmToneMode.has_value()) {
        m_fmToneMode = *d.fmToneMode;
        emit fmToneModeChanged(m_fmToneMode);
    }
    if (d.fmToneValue.has_value()) {
        double v = *d.fmToneValue;
        m_fmToneValue = QString::number(v, 'f', 1);
        emit fmToneValueChanged(m_fmToneValue);
    }
    if (d.fmToneRxValue.has_value()) {
        const double v = *d.fmToneRxValue;
        m_fmToneRxValue = QString::number(v, 'f', 1);
        emit fmToneRxValueChanged(m_fmToneRxValue);
    }
    if (d.fmDtcsCode.has_value() || d.fmDtcsTxReverse.has_value()
        || d.fmDtcsRxReverse.has_value()) {
        const int code = d.fmDtcsCode.value_or(m_fmDtcsCode);
        const bool txReverse = d.fmDtcsTxReverse.value_or(m_fmDtcsTxReverse);
        const bool rxReverse = d.fmDtcsRxReverse.value_or(m_fmDtcsRxReverse);
        if (code != m_fmDtcsCode || txReverse != m_fmDtcsTxReverse
            || rxReverse != m_fmDtcsRxReverse) {
            m_fmDtcsCode = code;
            m_fmDtcsTxReverse = txReverse;
            m_fmDtcsRxReverse = rxReverse;
            emit fmDtcsChanged(m_fmDtcsCode, m_fmDtcsTxReverse,
                               m_fmDtcsRxReverse);
        }
    }
    if (d.repeaterOffsetDir.has_value()) {
        m_repeaterOffsetDir = *d.repeaterOffsetDir;
        emit repeaterOffsetDirChanged(m_repeaterOffsetDir);
    }
    if (d.fmRepeaterOffsetFreq.has_value()) {
        m_fmRepeaterOffsetFreq = *d.fmRepeaterOffsetFreq;
        emit fmRepeaterOffsetFreqChanged(m_fmRepeaterOffsetFreq);
    }
    if (d.txOffsetFreq.has_value()) {
        m_txOffsetFreq = *d.txOffsetFreq;
        emit txOffsetFreqChanged(m_txOffsetFreq);
    }
    if (d.fmDeviation.has_value()) {
        m_fmDeviation = *d.fmDeviation;
        emit fmDeviationChanged(m_fmDeviation);
    }

    // (applyRecalledStepHz is defined next to the status decode on purpose: the
    // two are the only writers of m_stepHz, and a future edit to one should see
    // the other.)
    if (d.step.has_value() || d.stepList.has_value()) {
        bool changed = false;
        if (d.step.has_value()) {
            int s = *d.step;
            if (s != m_stepHz) { m_stepHz = s; changed = true; }
        }
        if (d.stepList.has_value()) {
            QVector<int> list;
            for (const auto& v : (*d.stepList).split(QLatin1Char(','))) {
                if (v.isEmpty()) continue;
                // Fail closed on a malformed step token: skip it rather than
                // admit a bogus 0-Hz step into the tuning-step list (#4068 review).
                bool ok = false;
                const int n = v.toInt(&ok);
                if (ok) list.append(n);
            }
            if (list != m_stepList) { m_stepList = list; changed = true; }
        }
        if (changed) emit stepChanged(m_stepHz, m_stepList);
    }

    if (d.frequency.has_value() && !freqChanged) {
        // Also report a same-value echo following an optimistic desktop tune.
        // A changed value already notifies observation consumers below.
        emit frequencyReported();
    }
    if (freqChanged)
        emit frequencyChanged(m_frequency);
    if (d.frequency.has_value() && m_frequencyReportedKnown) {
        emit frequencyStatusReported(m_reportedFrequency);
    }
    if (modeChanged_)   emit modeChanged(m_mode);
    if (!alive) { return; }
    if (m_restoreManualSquelchAfterMode && !m_manualSquelchRestoreMode.isEmpty()
        && m_manualSquelchRestoreMode == m_mode) {
        restoreManualSquelchAfterModeChange();
        if (!alive) { return; }
    }
    if (filterChanged_) emit filterChanged(m_filterLow, m_filterHigh);
    if (previousObservation != m_receiveObservation) {
        emit receiveObservationChanged();
    }
    if (!alive) { return; }
    if (d.repeaterOffsetDir) {
        emit repeaterOffsetDirReported(*d.repeaterOffsetDir);
        if (!alive) { return; }
    }
    if (d.mode) {
        emit receiveModeReported();
        if (alive && settlingSquelch && !m_squelchRecoveryAwaitingModeReport) {
            emit squelchModeReportSettled();
        }
    }
    if (!alive) { return; }
    // Publish after the matching mode/filter state; a newer nested report
    // supersedes this notification just as it supersedes the observation.
    if (chainChanged && m_chainMode == *d.chainMode) {
        emit chainModeChanged(m_chainMode);
    }
    if (alive && dspParametersReported) {
        emit dspParametersChanged();
    }
}

void SliceModel::invalidateFrequencyObservation()
{
    const QPointer<SliceModel> alive(this);
    ++m_receiveSessionGeneration;
    retireDigitalVoiceClaim();
    if (!alive) { return; }
    m_hardwareDataMode.reset();
    m_receiveReportCounts.lowReportedForMode = false;
    m_receiveReportCounts.highReportedForMode = false;
    m_rttyCarrierLowCutHz.reset();
    m_receiveReportCounts.squelchOnForMode.reset();
    m_dspParameters.clear();
    m_dspParameterRevisions.clear();
    ++m_dspParametersRevision;
    m_agcThresholdMode.reset();
    m_automaticAgcThresholdPending = false;
    emit agcThresholdModeChanged();
    if (!alive) { return; }
    for (auto& feature : m_dspIntentRevisions) {
        for (quint64& revision : feature) {
            ++revision;
        }
    }
    for (quint64& revision : m_audioIntentRevisions) {
        ++revision;
    }
    ++m_squelchIntentRevision;
    m_squelchEnableIntentPending = false;
    m_squelchLevelIntentPending = false;
    ++m_rxAntennaIntentRevision;
    ++m_lockIntentRevision;
    ++m_tuneIntentRevision;
    ++m_modeIntentRevision;
    ++m_filterIntentRevision;
    ++m_agcModeIntentRevision;
    ++m_agcThresholdIntentRevision;
    ++m_agcOffLevelIntentRevision;
    if (m_receiveObservation != ReceiveObservation{}) {
        m_receiveObservation = {};
        emit receiveObservationChanged();
        if (!alive) { return; }
    }
    if (m_frequencyReportedKnown) {
        m_frequencyReportedKnown = false;
        m_reportedFrequency = 0.0;
        emit frequencyReported();
        if (!alive) { return; }
    }
    emit dspParametersChanged();
}

void SliceModel::applyRecalledStepHz(int hz)
{
    // Host-bank recall only — see the header for why this is the one sanctioned
    // client-side write of a radio-authoritative field.
    //
    // No command is emitted: there is no wire to send it over on a backend
    // without a command plane, which is exactly why the recalled step was being
    // lost. stepChanged() is what the tuning-step control and the tuning wheel
    // listen to, so the value takes effect in the UI just as a radio-sourced one
    // would, and a later status update from a radio that does own the field
    // still wins by overwriting it.
    if (hz <= 0 || hz == m_stepHz)
        return;
    m_stepHz = hz;
    emit stepChanged(m_stepHz, m_stepList);
}

QStringList SliceModel::drainPendingCommands()
{
    QStringList cmds;
    cmds.swap(m_pendingCommands);
    return cmds;
}

} // namespace AetherSDR
