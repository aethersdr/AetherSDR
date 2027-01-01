#include "TransmitModel.h"
#include "ModeVocabulary.h"
#include "core/ClientQuindarTone.h"
#include "core/LogManager.h"
#include "core/TxOffDelaySettings.h"
#include <QDebug>
#include <QTimer>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <utility>

namespace AetherSDR {

TransmitModel::TransmitModel(QObject* parent)
    : QObject(parent), m_introFlash(new QTimer(this)), m_tuneAnswer(new QTimer(this))
{
    m_introFlash->setSingleShot(true);
    connect(m_introFlash, &QTimer::timeout, this, [this] { setQuindarActive(false); });
    m_tuneAnswer->setSingleShot(true);
    m_tuneAnswer->setInterval(1000);
    connect(m_tuneAnswer, &QTimer::timeout, this, [this] {
        if (std::exchange(m_tuneOffHeld, false) && m_tune) {
            m_tune = false;
            emit tuneChanged(false);
            emit stateChanged();
        }
    });
}

TransmitModel::~TransmitModel()
{
    invalidatePttRelease();
}

bool TransmitModel::refuseControlOffThread() const
{
    if (QThread::currentThread() == thread()) { return false; }
    qCWarning(lcTransmit) << "Refusing off-thread transmit setting";
    return true;
}

void TransmitModel::resetDaxSessionState()
{
    // Observations and unanswered requests belong to one session. Keep ticket
    // numbers monotonic so queued old answers cannot consume new requests.
    // Retirement emits no control intent or model notification.
    m_pendingDaxAnswers.clear();
    m_daxRequested = false;
    m_daxOn = false;
    m_reportedDax.reset();
}

void TransmitModel::resetState()
{
    m_confirmReceiveCwPitch = false;
    m_reportedCwPitch.reset();
    for (quint64& revision : m_controlIntentRevisions) { ++revision; }
    // A request of the ending session is answered, if at all, by a dead link.
    m_pendingVoxAnswers.clear();
    resetDaxSessionState();
    ++m_txReqPolarityRevision;
    m_voxUnconfirmed = true;   // the next radio has not said yet
    cancelPttRelease();
    m_apdEnabled = false;
    m_confirmPredistortion = false;
    m_apdConfigurable = false;
    m_apdEqActive = false;
    // The next radio may not report a lifecycle at all.
    m_apdLifecycle.reset();
    m_apdSamplers.clear();
    m_rfPower = 100;
    // 100 is a default again, not a reported value (#5518): clearing provenance
    // stops MQTT republishing a dead session's drive as live. No rfPowerChanged:
    // it drives a TCI `drive:` broadcast and the TX meter scale. Shared with
    // RadioModel::teardownBackend() so both paths agree on "unreported" (#5733).
    resetPowerProvenance();
    m_tunePower = 10;
    m_tune = false;
    m_tuneAnswer->stop();
    m_tuneOffHeld = false;
    m_mox = false;
    m_transmitting = false;
    m_maxPowerLevel = 100;
    m_driveCeilingPercent.reset();
    m_driveCeilingWatts = 0.0;
    m_atuEnabled = false;
    m_atuStatus = ATUStatus::None;
    m_userAbortedAtu = false;
    m_memoriesEnabled = false;
    m_usingMemory = false;
    m_showTxInWaterfall = false;
    resetPttMicOverrideReport();
    m_txSliceMode.clear();
    setTuneAvailable(true);
    setAtuAvailable(true);

    // The held break-in delay belonged to the ending session; drop it so
    // setCwSpeed() never re-asserts it in the next one (#5288). Runs on every
    // disconnect, including a transient reconnect. m_holdBreakInDelay is a client
    // preference and survives; the applet renders on-but-unarmed distinctly.
    // Clear before emitting: the slot reads holdBreakInDelayArmed() synchronously.
    const bool wasArmed = (m_cwDelayHeld > 0);
    m_cwDelayHeld = -1;   // also covers the 0 (deliberate QSK) case
    if (wasArmed) {
        emit holdBreakInDelayArmedChanged(false);
    }

    emit apdStateChanged();
    emit transmittingChanged(false);
    emit moxChanged(false);
    emit tuneChanged(false);
    emit micStateChanged();
}

// ── Status parsing ──────────────────────────────────────────────────────────

// aetherd RFC 2.3: the five Flex transmit-family status decoders
// (applyTransmitStatus/Interlock/Atu/Apd/ApdSampler) moved to
// FlexBackend::decode*Status, which translate the SmartSDR wire into a typed
// TransmitDelta and emit transmitChanged. This applies the present fields —
// no wire key names or "1"/clamp parsing remain here; only the model's business
// logic (compander/dexp aliasing, the grouped emits, the ATU enum parse, the
// per-antenna sampler map + selected-fallback) stays. Present-only: each field
// is applied iff its optional is engaged.
namespace {
// Present-only change-apply: writes *src into dst iff engaged AND different,
// returning whether it changed. Collapses the ~50 field-apply lines and names
// the emit-flag exactly once per call site (#4071 review). The compander/dexp
// alias, ATU parse, and sampler map stay bespoke below.
template <class T>
bool assign(const std::optional<T>& src, T& dst)
{
    if (src && dst != *src) { dst = *src; return true; }
    return false;
}
}  // namespace

void TransmitModel::applyChanges(const TransmitDelta& d)
{
    bool changed = false;
    bool tuneChanged_ = false;
    bool micChanged = false;
    bool phoneChanged = false;
    bool filterCutoffChanged = false;
    bool cwPitchChanged_ = false;
    bool cwSpeedChanged_ = false;

    // ── Core transmit ──
    // rf_power / tune_power emit inline (like max_power_level below): the
    // radio restores per-band power on QSY, and TCI clients need that edge
    // distinctly, not folded into the catch-all stateChanged() (#4161).
    // Latch on PRESENCE, not on change (#5518): a radio that reports 100% into a
    // model already sitting at the 100 default makes assign() return false, and a
    // latch keyed on that would never fire for exactly the value it most needs to
    // confirm. The same case is why provenance gets its own signal below — the
    // latch flipping IS the edge a mirror needs, and no value changed to carry it.
    bool provenanceMoved = false;
    if (d.rfPower) {
        if (!m_haveTransmitStatus || !m_rfPowerFromRadio) provenanceMoved = true;
        m_haveTransmitStatus = true;
        m_rfPowerFromRadio = true;   // the radio said it, so it is confirmed now
    }
    if (d.maxPowerLevel && !m_haveMaxPowerLevel) {
        m_haveMaxPowerLevel = true;
        provenanceMoved = true;
    }
    if (assign(d.rfPower, m_rfPower))   { changed = true; emit rfPowerChanged(m_rfPower); }
    if (assign(d.tunePower, m_tunePower)) { changed = true; emit tunePowerChanged(m_tunePower); }
    if (d.tune && !*d.tune && m_tune && m_tuneAnswer->isActive()) {
        m_tuneOffHeld = true;
    } else {
        if (d.tune) {
            m_tuneAnswer->stop();
            m_tuneOffHeld = false;
        }
        if (assign(d.tune, m_tune)) { changed = true; tuneChanged_ = true; }
    }
    // Backend MOX is observed radio state, not this client's transmit intent.
    // RadioModel publishes it on radioTransmittingChanged for presentation
    // consumers.  Routing it through setTransmitting() would emit moxChanged
    // and could open this client's mic/DAX/serial-PTT paths when hardware PTT
    // or another network client keys the radio.
    changed |= assign(d.mox, m_mox);
    changed |= assign(d.transmitFreq, m_transmitFreq);

    // ── Mic / monitor / processor ──
    micChanged |= assign(d.micSelection, m_micSelection);
    micChanged |= assign(d.micLevel, m_micLevel);
    micChanged |= assign(d.micAcc, m_micAcc);
    micChanged |= assign(d.speechProcEnable, m_speechProcEnable);
    if (d.speechProcLevel) {
        const int level = qBound(0, *d.speechProcLevel, m_speechProcLevelMaximum);
        if (m_speechProcLevel != level) {
            m_speechProcLevel = level;
            micChanged = true;
        }
    }
    // compander/dexp are aliased: one wire value drives BOTH member pairs (the
    // compander → mic side and the dexp → phone side). Bespoke — one optional,
    // two members, two flags.
    if (d.compander) {
        const bool v = *d.compander;
        if (m_companderOn != v) { m_companderOn = v; micChanged = true; }
        if (m_dexpOn != v)      { m_dexpOn = v;      phoneChanged = true; }
    }
    if (d.companderLevel) {
        const int v = *d.companderLevel;
        if (m_companderLevel != v) { m_companderLevel = v; micChanged = true; }
        if (m_dexpLevel != v)      { m_dexpLevel = v;      phoneChanged = true; }
    }
    if (d.dax.has_value()) {
        m_reportedDax = d.dax;
    }
    micChanged |= assign(d.dax, m_daxOn);
    micChanged |= assign(d.sbMonitor, m_sbMonitor);
    micChanged |= assign(d.monGainSb, m_monGainSb);

    // ── VOX / phone ──
    // The radio said what VOX is, so the state no longer rests on a request.
    if (d.voxEnable) { m_voxUnconfirmed = false; }
    phoneChanged |= assign(d.voxEnable, m_voxEnable);
    phoneChanged |= assign(d.voxLevel, m_voxLevel);
    phoneChanged |= assign(d.voxDelay, m_voxDelay);
    phoneChanged |= assign(d.micBoost, m_micBoost);
    phoneChanged |= assign(d.micBias, m_micBias);
    changed      |= assign(d.metInRx, m_metInRx);   // met_in_rx → stateChanged, not phone
    phoneChanged |= assign(d.syncCwx, m_syncCwx);
    phoneChanged |= assign(d.amCarrierLevel, m_amCarrierLevel);
    if (assign(d.txFilterLow, m_txFilterLow))   { phoneChanged = true; filterCutoffChanged = true; }
    if (assign(d.txFilterHigh, m_txFilterHigh)) { phoneChanged = true; filterCutoffChanged = true; }

    // ── CW ──
    if (assign(d.cwSpeed, m_cwSpeed)) { phoneChanged = true; cwSpeedChanged_ = true; }
    if (assign(d.cwPitch, m_cwPitch)) { phoneChanged = true; cwPitchChanged_ = true; }
    if (d.cwPitch) { m_reportedCwPitch = m_cwPitch; }
    phoneChanged |= assign(d.cwBreakIn, m_cwBreakIn);
    // Radio status is authoritative on the live break-in delay: adopt it, full
    // stop. The "hold" protection against SmartSDR's speed-linked QSK-floor
    // walk lives on the operator-intent path (setCwSpeed), never here — a
    // command issued from this status-apply path is the feedback loop
    // Principle II forbids (#5288 review).
    phoneChanged |= assign(d.cwDelay, m_cwDelay);
    phoneChanged |= assign(d.cwSidetone, m_cwSidetone);
    phoneChanged |= assign(d.cwIambic, m_cwIambic);
    phoneChanged |= assign(d.cwIambicMode, m_cwIambicMode);
    phoneChanged |= assign(d.cwSwapPaddles, m_cwSwapPaddles);
    phoneChanged |= assign(d.cwlEnabled, m_cwlEnabled);
    phoneChanged |= assign(d.monGainCw, m_monGainCw);
    phoneChanged |= assign(d.monPanCw, m_monPanCw);

    // ── Misc TX (max_power_level / tx_slice_mode emit inline, like the old code) ──
    if (assign(d.maxPowerLevel, m_maxPowerLevel)) { changed = true; emit maxPowerLevelChanged(m_maxPowerLevel); }
    if (d.driveCeilingPercent || d.driveCeilingWatts) {
        std::optional<int> percent = m_driveCeilingPercent;
        if (d.driveCeilingPercent) {
            percent = *d.driveCeilingPercent < 0 ? std::nullopt
                                                 : std::optional<int>(*d.driveCeilingPercent);
        }
        const double watts = d.driveCeilingWatts.value_or(m_driveCeilingWatts);
        if (percent != m_driveCeilingPercent || watts != m_driveCeilingWatts) {
            m_driveCeilingPercent = percent;
            m_driveCeilingWatts = watts;
            emit driveCeilingChanged();
        }
    }
    // After both power assigns: m_haveMaxPowerLevel latches earlier but
    // m_maxPowerLevel is written on the line above, so an earlier emit would show a
    // synchronous consumer the compiled-in 100 as confirmed (#5733). Emitted even
    // alongside rfPower/maxPowerLevelChanged; the consumer coalesces, so provenance
    // moves are always announced.
    if (provenanceMoved) emit powerProvenanceChanged();
    changed |= assign(d.tuneMode, m_tuneMode);
    changed |= assign(d.showTxInWaterfall, m_showTxInWaterfall);
    // Latch on presence: pre-4.3 firmware never sends the key, and a 4.3 radio
    // reporting the 0 default leaves the value unchanged.
    if (d.pttMicOverride && !m_havePttMicOverride) {
        m_havePttMicOverride = true;
        changed = true;
    }
    changed |= assign(d.pttMicOverride, m_pttMicOverride);
    if (assign(d.txSliceMode, m_txSliceMode)) { changed = true; emit txSliceModeChanged(m_txSliceMode); }

    // ── Interlock (no emit — plain state, matching applyInterlockStatus) ──
    if (d.accTxDelay)       m_accTxDelay       = *d.accTxDelay;
    if (d.tx1Delay)         m_tx1Delay         = *d.tx1Delay;
    if (d.tx2Delay)         m_tx2Delay         = *d.tx2Delay;
    if (d.tx3Delay)         m_tx3Delay         = *d.tx3Delay;
    if (d.txDelay)          m_txDelay          = *d.txDelay;
    if (d.interlockTimeout) m_interlockTimeout = *d.interlockTimeout;
    if (d.accTxReqPolarity || d.rcaTxReqPolarity) { ++m_txReqPolarityRevision; }
    const bool accPolarityChanged = assign(d.accTxReqPolarity, m_accTxReqPolarity);
    const bool rcaPolarityChanged = assign(d.rcaTxReqPolarity, m_rcaTxReqPolarity);

    if (accPolarityChanged || rcaPolarityChanged) emit txReqPolarityChanged();

    // Core/mic/phone emits (same order the old applyTransmitStatus used).
    if (changed) emit stateChanged();
    if (tuneChanged_) emit tuneChanged(m_tune);
    if (micChanged) emit micStateChanged();
    if (phoneChanged) emit phoneStateChanged();
    if (filterCutoffChanged) emit txFilterCutoffChanged(m_txFilterLow, m_txFilterHigh);
    if (d.cwPitch) emit cwPitchReported(m_cwPitch);
    if (cwPitchChanged_) emit cwPitchChanged(m_cwPitch);
    if (cwSpeedChanged_) emit cwSpeedChanged(m_cwSpeed);

    // ── ATU (own emit; model owns the enum parse) ──
    {
        bool atuChanged = false;
        const bool startRefused = d.atuStartRefused.value_or(false);
        if (d.atuStatusRaw) {
            const ATUStatus prevStatus = m_atuStatus;
            const ATUStatus s = parseAtuTuneStatus(*d.atuStatusRaw);
            if (m_atuStatus != s) {
                m_atuStatus = s;
                atuChanged = true;
                if (prevStatus == ATUStatus::InProgress && !m_userAbortedAtu && !startRefused) {
                    if (s == ATUStatus::FailBypass) {
                        emit atuTuneFailed(s, tr("ATU tune failed — tuner was bypassed."));
                    } else if (s == ATUStatus::Fail) {
                        emit atuTuneFailed(s, tr("ATU tune failed to find a match."));
                    }
                }
                if (s != ATUStatus::InProgress) {
                    m_userAbortedAtu = false;
                }
            }
        }
        if (startRefused) {
            atuChanged = true;
            emit atuTuneFailed(m_atuStatus, tr("The radio refused to start the tuner."));
        }
        atuChanged |= assign(d.atuEnabled, m_atuEnabled);
        atuChanged |= assign(d.memoriesEnabled, m_memoriesEnabled);
        atuChanged |= assign(d.usingMemory, m_usingMemory);
        if (atuChanged) emit atuStateChanged();
    }

    // ── APD (own emit) ──
    {
        bool apdChanged = false;
        apdChanged |= assign(d.apdEnabled, m_apdEnabled);
        apdChanged |= assign(d.apdConfigurable, m_apdConfigurable);
        if (d.apdLifecycle && m_apdLifecycle != d.apdLifecycle) {
            m_apdLifecycle = d.apdLifecycle;
            apdChanged = true;
        }
        // FlexLib APD.cs: an equalizer status describes one TX antenna,
        // frequency and power, and applies only to a matching transmit slice.
        // Once the radio reports a lifecycle, equalizer_active is no longer
        // trusted (any deployed table sets it): a correction is on air only in
        // ACTIVE or HOLD. A status with no scope is older firmware's global form.
        const bool scoped = d.apdEqAntenna || d.apdEqFrequencyMhz;
        std::optional<bool> eqActive = d.apdEqActive;
        if (m_apdLifecycle) {
            eqActive.reset();
            if (scoped) {
                eqActive = *m_apdLifecycle == ApdLifecycleState::Active
                        || *m_apdLifecycle == ApdLifecycleState::Hold;
            }
        }
        if (eqActive && (!scoped || apdStatusMatchesTxSlice(d))) {
            apdChanged |= assign(eqActive, m_apdEqActive);
        }
        // Bare equalizer_reset flag: clear active + emit the reset signal.
        if (d.apdEqualizerReset) {
            if (m_apdEqActive) { m_apdEqActive = false; apdChanged = true; }
            emit apdEqualizerResetReceived();
        }
        if (apdChanged) emit apdStateChanged();
    }

    // ── APD sampler (per-TX-antenna map + selected fallback) ──
    if (d.apdSamplerTxAnt) {
        const QString txAnt = *d.apdSamplerTxAnt;
        ApdSampler s = m_apdSamplers.value(txAnt);
        bool samplerChanged = false;
        if (d.apdSamplerAvailable && s.available != *d.apdSamplerAvailable) {
            s.available = *d.apdSamplerAvailable;
            samplerChanged = true;
        }
        if (d.apdSamplerSelected) {
            QString sel = *d.apdSamplerSelected;
            // Fall back to INTERNAL if the selected port isn't available (FlexLib).
            if (!s.available.contains(sel)) sel = QStringLiteral("INTERNAL");
            if (s.selected != sel) { s.selected = sel; samplerChanged = true; }
        }
        if (samplerChanged) {
            m_apdSamplers.insert(txAnt, s);
            emit apdSamplerChanged(txAnt);
        }
    }
}

bool TransmitModel::apdStatusMatchesTxSlice(const TransmitDelta& d) const
{
    if (!d.apdEqAntenna || !d.apdEqFrequencyMhz || !m_apdTxSliceResolver) {
        return false;
    }
    const std::optional<ApdTxSlice> slice = m_apdTxSliceResolver();
    if (!slice
        || d.apdEqAntenna->compare(slice->txAntenna, Qt::CaseInsensitive) != 0) {
        return false;
    }
    // The radio reports the frequency to the Hz; the slice may carry sub-Hz.
    if (std::llround(*d.apdEqFrequencyMhz * 1e6) != std::llround(slice->frequencyMhz * 1e6)) {
        return false;
    }
    // Tune power while tuning (SMART-12625). Firmware that omits rfpower is
    // matched on antenna and frequency alone.
    return !d.apdEqRfPower || *d.apdEqRfPower == (m_tune ? m_tunePower : m_rfPower);
}

QString TransmitModel::apdLifecycleStateName(ApdLifecycleState state)
{
    switch (state) {
    case ApdLifecycleState::Off:      return QStringLiteral("off");
    case ApdLifecycleState::Idle:     return QStringLiteral("idle");
    case ApdLifecycleState::Training: return QStringLiteral("training");
    case ApdLifecycleState::Active:   return QStringLiteral("active");
    case ApdLifecycleState::Hold:     return QStringLiteral("hold");
    case ApdLifecycleState::Fault:    return QStringLiteral("fault");
    }
    return {};
}

void TransmitModel::setApdEnabled(bool on)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::ApdEnabled;
    const auto current = captureControlIntent(field);
    if (m_confirmPredistortion) {
        emit controlRequested({field, on});
        // Keep UI aligned to the last radio-confirmed state until readback arrives.
        emit apdStateChanged();
        return;
    }
    if (m_apdEnabled != on) {
        m_apdEnabled = on;
        emit apdStateChanged();
        if (!current()) { return; }
    }
    emit controlRequested({field, on});
}

void TransmitModel::setApdSamplerPort(const QString& txAnt, const QString& port)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::ApdSampler;
    if (txAnt.isEmpty() || port.isEmpty()) { return; }
    captureControlIntent(field);
    emit controlRequested({field, ApdSamplerSetting{txAnt.toUpper(), port.toUpper()}});
}

void TransmitModel::resetApdEqualizer()
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::ApdReset;
    captureControlIntent(field);
    emit controlRequested({field, true});
}

void TransmitModel::setProfileList(const QStringList& profiles)
{
    if (m_profileList != profiles) {
        m_profileList = profiles;
        emit profileListChanged();
    }
}

void TransmitModel::setActiveProfile(const QString& profile)
{
    if (m_activeProfile != profile) {
        m_activeProfile = profile;
        emit stateChanged();
    }
}

// ── Commands ────────────────────────────────────────────────────────────────

void TransmitModel::setHostModulation(bool on)
{
    if (m_hostModulation == on)
        return;
    m_hostModulation = on;
    if (on) {
        // PC is the only source that exists on a host-modulating backend, so it
        // is asserted rather than defaulted — a stale "MIC" carried over from a
        // Flex session would otherwise sit there transmitting silence.
        m_micInputList = QStringList{QStringLiteral("PC")};
        if (m_micSelection != QLatin1String("PC")) {
            m_micSelection = QStringLiteral("PC");
            emit phoneStateChanged();
        }
        emit micInputListChanged();
    }
    emit hostModulationChanged(on);
}

void TransmitModel::setHasTuner(bool present)
{
    if (m_hasTuner == present)
        return;
    m_hasTuner = present;
    emit hasTunerChanged(present);
}

void TransmitModel::setHasTunerMemories(bool present)
{
    if (m_hasTunerMemories == present) {
        return;
    }
    m_hasTunerMemories = present;
    emit hasTunerMemoriesChanged(present);
}

void TransmitModel::setRfPower(int power)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::RfPower;
    const auto current = captureControlIntent(field);
    power = qBound(0, power, 100);
    // This is a REQUEST until the radio echoes it back (#5733 review). Recorded
    // before the emit so any listener that reads rfPowerIsFromRadio() off
    // rfPowerChanged sees the request, not the previous confirmed answer.
    const bool wasFromRadio = m_rfPowerFromRadio;
    m_rfPowerFromRadio = false;
    if (m_rfPower != power) {
        m_rfPower = power;
        emit rfPowerChanged(power);
        if (!current()) { return; }
        emit stateChanged();
        if (!current()) { return; }
    }
    // UNCONDITIONAL on the value moving (#5733 review). A confirmed->request
    // demotion is a provenance move whether or not the number changed, and
    // powerProvenanceChanged is documented as THE provenance edge; gating it on
    // the comparison meant an operator dragging 60->40 on a Flex demoted the
    // value while a consumer subscribed to this signal alone never heard.
    if (wasFromRadio) {
        emit powerProvenanceChanged();
        if (!current()) { return; }
    }
    emit controlRequested({field, power});
    if (!current()) { return; }
    emit rfPowerCommandIssued(power);
}

void TransmitModel::setTunePower(int power)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::TunePower;
    const auto current = captureControlIntent(field);
    power = qBound(0, power, 100);
    if (m_tunePower != power) {
        m_tunePower = power;
        emit tunePowerChanged(power);
        if (!current()) { return; }
        emit stateChanged();
        if (!current()) { return; }
    }
    emit controlRequested({field, power});
    if (!current()) { return; }
    emit tunePowerCommandIssued(power);
}

void TransmitModel::setTuneMode(const QString& mode)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::TuneMode;
    if (mode != "single_tone" && mode != "two_tone") {
        qWarning() << "TransmitModel: ignoring invalid tune mode:" << mode;
        return;
    }
    captureControlIntent(field);
    emit controlRequested({field, mode});
}

void TransmitModel::setTuneAvailable(bool available)
{
    if (m_tuneAvailable == available) {
        return;
    }
    m_tuneAvailable = available;
    emit tuneAvailabilityChanged(available);
}

void TransmitModel::setAtuAvailable(bool available)
{
    if (m_atuAvailable == available) {
        return;
    }
    m_atuAvailable = available;
    emit atuAvailabilityChanged(available);
}

void TransmitModel::startTune(PttSource source)
{
    requestTune(source, false, {});
}

void TransmitModel::startTwoToneTune(PttSource source)
{
    requestTune(source, true, {});
}

void TransmitModel::requestTune(PttSource source, bool twoTone, const KeyingRoute& route)
{
    if (!m_tuneAvailable) {
        return;
    }
    finishVoiceTail();  // the carrier starts from an unkeyed radio
    if (!runPttPreflight(source, false)) {
        return;
    }
    if (!tuneAdmitted()) {
        return;
    }
    const KeyingPermit permit = route.admit ? route.admit(true)
        : m_keyingAdmission ? m_keyingAdmission(KeyingIntent::Tune, true) : KeyingPermit{};
    if ((route.admit || m_keyingAdmission) && (!permit || !permit())) {
        return;
    }
    const quint64 intentEpoch = ++m_tuneIntentEpoch;

    // Tag the initiating source so the status-bar operator TX timer can exclude
    // local TUNE carriers as well as TCI/DAX-initiated tune (the radio reports
    // every software path as source=SW). Without this, tune inherits the stale
    // Mox tag and wrongly runs the operator-only timer. (#4131 review)
    m_activePttSource = source;
    if (twoTone) {
        setTuneMode(QStringLiteral("two_tone"));
        if (intentEpoch != m_tuneIntentEpoch || (permit && !permit())) {
            return;
        }
    }

    // Optimistic tune state, exactly as setMox() does for m_transmitting.
    //
    // m_tune was previously set ONLY from a radio status delta. Flex reports
    // tune=1 back; a Hermes-Lite 2 reports nothing, so isTuning() stayed false
    // forever and TxApplet's toggle — "if (isTuning()) stopTune() else
    // startTune()" — could never take the stop branch. TUNE latched on and the
    // only way out was keying MOX twice. Radio status still reconciles this on
    // backends that send it.
    if (!m_tune) {
        m_tune = true;
        if (twoTone) {
            m_tuneOffHeld = false;
            m_tuneAnswer->start();
        }
        emit tuneChanged(true);
    }
    if (intentEpoch == m_tuneIntentEpoch && (!permit || permit())) {
        if (route.dispatch) {
            route.dispatch(true);
        } else {
            emit tuneCommandIssued(true);
        }
    }
}

void TransmitModel::toggleTwoToneTune()
{
    if (isTuning()) {
        stopTune();
        // Revert to single_tone after a two-tone shortcut session so the
        // next regular Tune press isn't surprised by sticky two-tone state
        // on the radio.  Tune mode is no longer persisted; selecting "Two
        // Tone" is now a transient one-shot via the TUNE button's right-
        // click menu in TxApplet.
        setTuneMode(QStringLiteral("single_tone"));
    } else {
        startTwoToneTune();
    }
}

void TransmitModel::stopTune()
{
    stopTune({});
}

void TransmitModel::stopTune(const KeyingRoute& route)
{
    const KeyingPermit permit = route.admit ? route.admit(false)
        : m_keyingAdmission ? m_keyingAdmission(KeyingIntent::Tune, false) : KeyingPermit{};
    if (route.admit && (!permit || !permit())) {
        return;
    }
    const quint64 intentEpoch = ++m_tuneIntentEpoch;
    m_tuneAnswer->stop();
    m_tuneOffHeld = false;
    if (m_tune) {
        m_tune = false;
        emit tuneChanged(false);
    }
    if (intentEpoch == m_tuneIntentEpoch && (!permit || permit())) {
        if (route.dispatch) {
            route.dispatch(false);
        } else {
            emit tuneCommandIssued(false);
        }
    }
}

void TransmitModel::setMox(bool on)
{
    if (on && !runPttPreflight(m_activePttSource)) {
        return;
    }
    const KeyingPermit permit = m_keyingAdmission ? m_keyingAdmission(KeyingIntent::Mox, on) : KeyingPermit{};
    if (on && m_keyingAdmission && (!permit || !permit())) {
        return;
    }
    const quint64 intentEpoch = ++m_moxIntentEpoch;
    invalidatePttRelease();
    // Optimistic MOX edge gating keeps UI/audio aligned with user intent.
    // Interlock status from the radio will still reconcile final state.
    if (m_transmitting != on) {
        m_transmitting = on;
        emit transmittingChanged(on);
        if (intentEpoch != m_moxIntentEpoch || m_transmitting != on || (permit && !permit())) {
            return;
        }
        emit moxChanged(on);
    }
    if (intentEpoch == m_moxIntentEpoch && (!permit || permit())) {
        emit moxCommandIssued(on);
    }
}

void TransmitModel::setTransmitting(bool tx)
{
    if (tx == m_transmitting) return;
    m_transmitting = tx;
    emit transmittingChanged(tx);
    if (m_transmitting != tx) {
        return;
    }
    // Keep moxChanged for backward compat — CW decoder gate and QSO recorder
    // currently gate on this signal and need interlock-driven TX edges too.
    emit moxChanged(tx);
}

void TransmitModel::atuStart()
{
    requestAtu(true, {});
}

void TransmitModel::atuBypass()
{
    requestAtu(false, {});
}

void TransmitModel::requestAtu(bool start, const KeyingRoute& route)
{
    if (start && !m_atuAvailable) {
        return;
    }
    if (start) {
        finishVoiceTail();  // the carrier starts from an unkeyed radio
    }
    const KeyingPermit permit = route.admit ? route.admit(start)
        : start && m_keyingAdmission ? m_keyingAdmission(KeyingIntent::Atu, true) : KeyingPermit{};
    if ((route.admit || (start && m_keyingAdmission)) && (!permit || !permit())) {
        return;
    }
    // Admission can notify synchronous consumers that change the TX path.
    if (start && !m_atuAvailable) {
        requestAtu(false, route);
        return;
    }
    // Track a deliberate operator bypass of a running tune so applyChanges
    // does not report "ATU tune failed" for an abort the operator asked for.
    // Set after admission, on whichever route carries the command: a refused
    // request never reached the ATU, so it must not claim an abort either.
    if (start) {
        m_userAbortedAtu = false;
    } else if (m_atuStatus == ATUStatus::InProgress) {
        m_userAbortedAtu = true;
    }
    if (route.dispatch) {
        route.dispatch(start);
    } else {
        emit atuCommandIssued(start);
    }
}

void TransmitModel::setAtuMemories(bool on)
{
    if (refuseControlOffThread()) { return; }
    if (!m_atuAvailable) { return; }
    const auto field = TransmitControlRequest::Field::AtuMemories;
    captureControlIntent(field);
    emit controlRequested({field, on});
}

void TransmitModel::atuClearMemories()
{
    if (refuseControlOffThread()) { return; }
    if (!m_atuAvailable) { return; }
    const auto field = TransmitControlRequest::Field::AtuClear;
    captureControlIntent(field);
    // FlexLib Radio.cs:11055-11060 confirms "atu clear" wipes the entire
    // ATU memory database. There is no per-band variant and no status echo;
    // the only visible side effect is that subsequent using_mem=1 flags
    // stop appearing on previously-stored frequencies. (#2624)
    emit controlRequested({field, true});
}

void TransmitModel::loadProfile(const QString& name)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::TxProfile;
    captureControlIntent(field);
    emit controlRequested({field, name});
}

// ── Mic profile setters (called from RadioModel) ────────────────────────────

void TransmitModel::setMicProfileList(const QStringList& profiles)
{
    if (m_micProfileList != profiles) {
        m_micProfileList = profiles;
        emit micProfileListChanged();
    }
}

void TransmitModel::setActiveMicProfile(const QString& profile)
{
    if (m_activeMicProfile != profile) {
        m_activeMicProfile = profile;
        emit micStateChanged();
    }
}

void TransmitModel::setCwProfileList(const QStringList& profiles)
{
    if (m_cwProfileList != profiles) {
        m_cwProfileList = profiles;
        emit cwProfilesChanged();
    }
}

void TransmitModel::setActiveCwProfile(const QString& profile)
{
    if (m_activeCwProfile != profile) {
        m_activeCwProfile = profile;
        emit cwProfilesChanged();
    }
}

void TransmitModel::setCwProfileUnsaved(bool unsaved)
{
    if (m_cwProfileUnsaved != unsaved) {
        m_cwProfileUnsaved = unsaved;
        emit cwProfileUnsavedChanged(unsaved);
    }
}

void TransmitModel::setMicInputList(const QStringList& inputs)
{
    if (m_micInputList != inputs) {
        m_micInputList = inputs;
        emit micInputListChanged();
    }
}

// ── Mic / monitor / processor commands ──────────────────────────────────────

void TransmitModel::setMicSelection(const QString& input)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::MicInput;
    const auto current = captureControlIntent(field);
    const QString normalized = input.toUpper();
    if (m_micSelection != normalized) {
        m_micSelection = normalized;
        emit micStateChanged();
        if (!current()) { return; }
    }
    emit controlRequested({field, normalized});
}

void TransmitModel::setMicLevel(int level)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::MicGain;
    const auto current = captureControlIntent(field);
    level = qBound(0, level, 100);
    if (m_micLevel != level) {
        m_micLevel = level;
        emit micStateChanged();  // PhoneCwApplet's mic slider binds to this
        if (!current()) { return; }
    }
    // Unconditional, like controlRequested below and deliberately NOT inside the
    // changed test: a host-modulating backend is the authority on its own gain
    // and may have been reset (reconnect, radio swap) while m_micLevel stood
    // still. Re-asserting a value the seam already holds is free; failing to
    // re-assert one it has lost leaves the operator's slider lying.
    emit micLevelCommandIssued(level);
    if (!current()) { return; }
    emit controlRequested({field, level});
}

void TransmitModel::setMicAcc(bool on)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::MicAccessory;
    captureControlIntent(field);
    emit controlRequested({field, on});
}

void TransmitModel::setSpeechProcessorEnable(bool on)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::ProcessorEnabled;
    const auto current = captureControlIntent(field);
    // Pcap confirmed: SmartSDR uses speech_processor_enable (not compander).
    // Optimistic update: radio does not echo speech_processor_enable in
    // incremental status — only in the initial full dump on connect.
    m_speechProcEnable = on;
    emit micStateChanged();
    if (!current()) { return; }
    emit speechProcessorCommandIssued(m_speechProcEnable, m_speechProcLevel);
    if (!current()) { return; }
    emit controlRequested({field, ProcessorSetting{m_speechProcEnable, m_speechProcLevel}});
}

void TransmitModel::setSpeechProcessorLevel(int level)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::ProcessorLevel;
    const auto current = captureControlIntent(field);
    // Flex uses NOR=0, DX=1, DX+=2 (pcap confirmed:
    // speech_processor_level, not compander_level). A backend capability may
    // widen the normalized domain for an evidenced continuous control.
    // Optimistic update: Flex does not echo in incremental status.
    level = qBound(0, level, m_speechProcLevelMaximum);
    m_speechProcLevel = level;
    emit micStateChanged();
    if (!current()) { return; }
    emit speechProcessorCommandIssued(m_speechProcEnable, m_speechProcLevel);
    if (!current()) { return; }
    emit controlRequested({field, ProcessorSetting{m_speechProcEnable, m_speechProcLevel}});
}

void TransmitModel::setSpeechProcessorLevelMaximum(int maximum)
{
    maximum = qBound(2, maximum, 100);
    if (m_speechProcLevelMaximum == maximum) {
        return;
    }
    m_speechProcLevelMaximum = maximum;
    const int bounded = qBound(0, m_speechProcLevel, maximum);
    if (bounded != m_speechProcLevel) {
        m_speechProcLevel = bounded;
        emit micStateChanged();
    }
}

bool TransmitModel::applySpeechProcessorState(bool on, int level)
{
    level = qBound(0, level, m_speechProcLevelMaximum);
    if (m_speechProcEnable == on && m_speechProcLevel == level) {
        return false;
    }
    m_speechProcEnable = on;
    m_speechProcLevel = level;
    emit micStateChanged();
    return true;
}

bool TransmitModel::applyMicSelectionState(const QString& input)
{
    if (input.isEmpty() || m_micSelection == input) {
        return false;
    }
    m_micSelection = input;
    emit micStateChanged();
    return true;
}

void TransmitModel::setDax(bool on)
{
    if (refuseControlOffThread()) { return; }
    ++m_daxWrites;
    const auto field = TransmitControlRequest::Field::Dax;
    const auto current = captureControlIntent(field);
    // Optimistic local update mirroring the sibling mic setters; the radio's
    // dax= status echo (parsed above, under the micChanged path) supersedes.
    if (m_daxOn != on) {
        m_daxOn = on;
        emit micStateChanged();  // PhoneCwApplet's DAX button binds to this
        if (!current()) { return; }
    }
    // Every dax command is tracked until answered, so a holder deciding
    // whether the radio is already on can tell a settled flag from a stale
    // status overtaking this request (#6593 review).
    TransmitControlRequest request{field, on};
    request.answerTicket = ++m_lastAnswerTicket;
    m_pendingDaxAnswers.insert(request.answerTicket);
    m_daxRequested = on;
    emit controlRequested(request);
}

void TransmitModel::setSbMonitor(bool on)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::MonitorEnabled;
    const auto current = captureControlIntent(field);
    // Optimistic update — radio status echo (sb_monitor) supersedes. micStateChanged
    // is the signal the MON button's model->widget sync (syncPhoneFromModel) binds to,
    // matching the sibling setMonGainSb; the sync is guarded by m_updatingFromModel so
    // the optimistic setChecked cannot re-emit the command.
    if (m_sbMonitor != on) {
        m_sbMonitor = on;
        emit micStateChanged();
        if (!current()) { return; }
    }
    emit controlRequested({field, MonitorSetting{m_sbMonitor, m_monGainSb}});
    if (!current()) { return; }
    emit monitorCommandIssued(m_sbMonitor, m_monGainSb);
}

void TransmitModel::setMonGainSb(int gain)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::MonitorLevel;
    const auto current = captureControlIntent(field);
    gain = qBound(0, gain, 100);
    m_monGainSb = gain;
    emit micStateChanged();
    if (!current()) { return; }
    emit controlRequested({field, MonitorSetting{m_sbMonitor, m_monGainSb}});
    if (!current()) { return; }
    emit monitorCommandIssued(m_sbMonitor, m_monGainSb);
}

void TransmitModel::loadMicProfile(const QString& name)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::MicProfile;
    captureControlIntent(field);
    emit controlRequested({field, name});
}

// ── VOX commands ────────────────────────────────────────────────────────────

QString TransmitModel::voxOnRefusal() const
{
    return m_voxAdmission ? m_voxAdmission().trimmed() : QString();
}

void TransmitModel::setVoxEnable(bool on)
{
    if (refuseControlOffThread()) { return; }
    if (on) {
        if (const QString refusal = voxOnRefusal(); !refusal.isEmpty()) {
            emit phoneStateChanged();  // a pressed toggle follows the unchanged state
            emit voxEnableRefused(refusal);
            return;
        }
    }
    const auto field = TransmitControlRequest::Field::VoxEnabled;
    const auto current = captureControlIntent(field);
    m_voxEnable = on;  // optimistic update — radio may not echo
    // ...so until the radio confirms it, the model says what was ASKED for.
    m_voxUnconfirmed = true;
    emit phoneStateChanged();
    if (!current()) { return; }
    emit controlRequested({field, VoxSetting{m_voxEnable, m_voxLevel, m_voxDelay}});
    if (!current()) { return; }
    emit voxCommandIssued(on, m_voxLevel, m_voxDelay);
}

quint64 TransmitModel::requestVoxEnable(bool on)
{
    if (refuseControlOffThread()) { return 0; }
    if (on) {
        if (const QString refusal = voxOnRefusal(); !refusal.isEmpty()) {
            emit voxEnableRefused(refusal);
            return 0;   // no ticket: no answer will come
        }
    }
    const auto field = TransmitControlRequest::Field::VoxEnabled;
    // A VOX intent like an operator click, so a click after it supersedes it.
    captureControlIntent(field);
    const quint64 ticket = ++m_lastAnswerTicket;
    m_pendingVoxAnswers.insert(ticket, {on, m_controlIntentRevisions[static_cast<size_t>(field)]});
    TransmitControlRequest request{field, VoxSetting{on, m_voxLevel, m_voxDelay}};
    request.answerTicket = ticket;
    emit controlRequested(request);
    return ticket;
}

void TransmitModel::handleControlAnswer(quint64 ticket, bool applied)
{
    if (m_pendingDaxAnswers.remove(ticket)) { return; }
    const auto it = m_pendingVoxAnswers.constFind(ticket);
    if (it == m_pendingVoxAnswers.constEnd()) { return; }
    const PendingVoxAnswer pending = it.value();
    m_pendingVoxAnswers.erase(it);
    const bool current = m_controlIntentRevisions[static_cast<size_t>(
        TransmitControlRequest::Field::VoxEnabled)] == pending.revision;
    // Only the latest intent may write the model: an answer to a superseded
    // request describes a VOX state the radio has since been asked to leave.
    if (applied && current) {
        m_voxUnconfirmed = false;
        if (m_voxEnable != pending.on) {
            m_voxEnable = pending.on;
            emit phoneStateChanged();
        }
    }
    emit voxEnableAnswered(ticket, pending.on, applied, current);
}

void TransmitModel::setVoxLevel(int level)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::VoxLevel;
    const auto current = captureControlIntent(field);
    level = qBound(0, level, 100);
    m_voxLevel = level;
    emit phoneStateChanged();
    if (!current()) { return; }
    emit controlRequested({field, VoxSetting{m_voxEnable, m_voxLevel, m_voxDelay}});
    if (!current()) { return; }
    emit voxCommandIssued(m_voxEnable, m_voxLevel, m_voxDelay);
}

void TransmitModel::setVoxDelay(int delay)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::VoxDelay;
    const auto current = captureControlIntent(field);
    delay = qBound(0, delay, 100);
    m_voxDelay = delay;
    emit phoneStateChanged();
    if (!current()) { return; }
    emit controlRequested({field, VoxSetting{m_voxEnable, m_voxLevel, m_voxDelay}});
    if (!current()) { return; }
    emit voxCommandIssued(m_voxEnable, m_voxLevel, m_voxDelay);
}

void TransmitModel::setMicBoost(bool on)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::MicBoost;
    const auto current = captureControlIntent(field);
    m_micBoost = on;  // optimistic — radio sends no status echo (#1045)
    emit phoneStateChanged();
    if (!current()) { return; }
    emit controlRequested({field, on});
}

void TransmitModel::setMicBias(bool on)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::MicBias;
    const auto current = captureControlIntent(field);
    m_micBias = on;  // optimistic — radio sends no status echo (#1045)
    emit phoneStateChanged();
    if (!current()) { return; }
    emit controlRequested({field, on});
}

void TransmitModel::acceptTxReqPolarity(bool accessory, bool activeHigh)
{
    int& polarity = accessory ? m_accTxReqPolarity : m_rcaTxReqPolarity;
    if (polarity == int(activeHigh)) { return; }
    polarity = int(activeHigh);
    emit txReqPolarityChanged();
}

void TransmitModel::setPttMicOverride(bool on)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::PttMicOverride;
    captureControlIntent(field);
    // Not optimistic: the setting is radio-wide and the radio echoes it in
    // transmit status, so the model changes only on that echo.
    emit controlRequested({field, on});
}

void TransmitModel::setAmCarrierLevel(int level)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::AmCarrier;
    const auto current = captureControlIntent(field);
    level = qBound(0, level, 100);
    if (m_amCarrierLevel != level) {
        m_amCarrierLevel = level;  // optimistic — radio status echo supersedes
        emit phoneStateChanged();
        if (!current()) { return; }
    }
    emit controlRequested({field, level});
}

void TransmitModel::setDexp(bool on)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::ExpanderEnabled;
    const auto current = captureControlIntent(field);
    // FlexLib v4.2.18 and a SmartSDR v4.2.20 capture show DEXP is the
    // radio's compander control; older dexp/noise_gate keys are rejected.
    m_dexpOn = on;
    m_companderOn = on;
    emit phoneStateChanged();
    if (!current()) { return; }
    emit micStateChanged();
    if (!current()) { return; }
    emit controlRequested({field, on});
}

void TransmitModel::setDexpLevel(int level)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::ExpanderLevel;
    const auto current = captureControlIntent(field);
    level = qBound(0, level, 100);
    // See setDexp(): SmartSDR backs DEXP level with compander_level.
    m_dexpLevel = level;
    m_companderLevel = level;
    emit phoneStateChanged();
    if (!current()) { return; }
    emit micStateChanged();
    if (!current()) { return; }
    emit controlRequested({field, level});
}

// TX passband setters: bound, adopt optimistically, and emit typed intent.
// Optimistic adoption is needed for a host-modulating backend,
// which echoes no status (Flex's echo would otherwise spring the control back
// via applyStatus()). controlRequested is operator intent only and is never
// emitted by applyStatus(), so radio readback cannot loop into backend writes.
void TransmitModel::setTxFilterLow(int hz)
{
    setTxFilter(qBound(kTxFilterMinHz, hz, kTxFilterMaxHz), m_txFilterHigh);
}

void TransmitModel::setTxFilterHigh(int hz)
{
    setTxFilter(m_txFilterLow, qBound(kTxFilterMinHz, hz, kTxFilterMaxHz));
}

void TransmitModel::setTxFilter(int lowHz, int highHz)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::Filter;
    const auto current = captureControlIntent(field);
    lowHz  = qBound(kTxFilterMinHz, lowHz, kTxFilterMaxHz - kTxFilterMinWidthHz);
    highHz = qBound(lowHz + kTxFilterMinWidthHz, highHz, kTxFilterMaxHz);
    if (m_txFilterLow != lowHz || m_txFilterHigh != highHz) {
        m_txFilterLow = lowHz;
        m_txFilterHigh = highHz;
        emit txFilterCutoffChanged(m_txFilterLow, m_txFilterHigh);
        if (!current()) { return; }
        emit phoneStateChanged();
        if (!current()) { return; }
    }
    emit txFilterCommandIssued(lowHz, highHz);
    if (!current()) { return; }
    emit controlRequested({field, TxPassband{lowHz, highHz}});
}

// ── CW commands ─────────────────────────────────────────────────────────────

void TransmitModel::setCwSpeed(int wpm)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::CwSpeed;
    const auto current = captureControlIntent(field);
    wpm = qBound(5, wpm, 100);
    const bool speedChanged = (m_cwSpeed != wpm);
    if (speedChanged) {
        m_cwSpeed = wpm;
        emit phoneStateChanged();
        if (!current()) { return; }
        emit cwSpeedChanged(m_cwSpeed);
        if (!current()) { return; }
    }
    emit cwSpeedCommandIssued(wpm);
    if (!current()) { return; }
    emit controlRequested({field, wpm});
    if (!current()) { return; }

    // Hold break-in delay (#5288, opt-in): SmartSDR re-pins break_in_delay to a
    // WPM-derived QSK floor on speed change, which hot-switches an inline amp.
    // Re-assert the operator's delay right after `cw wpm`, on a real speed change
    // only (knob paths clamp and would re-send every tick). A delay of 0 is
    // deliberate QSK and nothing fires. If the radio refuses (below floor,
    // `Parameter out of range`, #5519) the amp still sees at least the floor.
    // Never write m_cwDelay here: it stays radio truth, and a refused or
    // unechoed value would never be corrected.
    if (speedChanged && m_holdBreakInDelay && m_cwDelayHeld > 0) {
        const auto delayCurrent = captureControlIntent(TransmitControlRequest::Field::CwDelay);
        emit controlRequested({TransmitControlRequest::Field::CwDelay, m_cwDelayHeld});
        if (!current() || !delayCurrent()) { return; }
        // Log only the real divergence — the radio's delay having actually moved
        // off what the operator set — not every prophylactic re-send. qCWarning,
        // not qCInfo: aether.transmit is a QtWarningMsg category, so Info would
        // not reach a default support bundle, and a client value held against
        // radio status is exactly the divergence Principle II's rationale says
        // must be logged (#5288 review).
        if (m_cwDelay != m_cwDelayHeld) {
            qCWarning(lcTransmit).nospace()
                << "TransmitModel: break-in delay had moved to " << m_cwDelay
                << " ms; hold re-asserted the operator's " << m_cwDelayHeld
                << " ms after CW speed -> " << wpm << " wpm";
        }
    }
}

void TransmitModel::setCwPitch(int hz)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::CwPitch;
    const auto current = captureControlIntent(field);
    hz = qBound(100, hz, 6000);
    if (m_confirmReceiveCwPitch) {
        emit cwPitchCommandIssued(hz);
        return;
    }
    if (m_cwPitch != hz) {
        m_cwPitch = hz;  // update local cache so rapid steppers accumulate
        emit phoneStateChanged();
        if (!current()) { return; }
        emit cwPitchChanged(hz);
        if (!current()) { return; }
    }
    emit cwPitchCommandIssued(hz);
    if (!current()) { return; }
    emit controlRequested({field, hz});
}

void TransmitModel::setCwBreakIn(bool on)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::CwBreakIn;
    const auto current = captureControlIntent(field);
    if (m_cwBreakIn != on) {
        m_cwBreakIn = on;
        emit phoneStateChanged();
        if (!current()) { return; }
    }
    emit cwBreakInCommandIssued(on);
    if (!current()) { return; }
    emit controlRequested({field, on});
}

void TransmitModel::setCwDelay(int ms)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::CwDelay;
    const auto current = captureControlIntent(field);
    ms = qBound(0, ms, 2000);
    // The operator's explicit word on the break-in delay — the value the "hold"
    // opt-in (#5288) re-asserts after a speed change. Recorded even when hold is
    // off so enabling it later picks up the current delay with no surprise; a
    // deliberate 0 (full QSK) is recorded too and simply never re-asserted.
    const bool wasArmed = (m_cwDelayHeld > 0);
    m_cwDelayHeld = ms;
    if (wasArmed != (m_cwDelayHeld > 0)) {
        emit holdBreakInDelayArmedChanged(m_cwDelayHeld > 0);
        if (!current()) { return; }
    }
    if (m_cwDelay != ms) {
        m_cwDelay = ms;
        emit phoneStateChanged();
        if (!current()) { return; }
    }
    emit controlRequested({field, ms});
}

void TransmitModel::setHoldBreakInDelay(bool on)
{
    if (m_holdBreakInDelay == on) {
        return;
    }
    m_holdBreakInDelay = on;
    // Deliberately does NOT seed m_cwDelayHeld — that would capture whatever the
    // radio last reported (or the construction default, if this is the settings
    // restore firing before any radio data) and re-assert a value the operator
    // never chose, the "authoritative but radio-seeded" flaw the first revision
    // had. The hold protects the delay the operator SET (setCwDelay); until
    // they set one this session there is simply nothing to hold.
    emit holdBreakInDelayChanged(on);
}

void TransmitModel::setCwSidetone(bool on)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::CwSidetone;
    const auto current = captureControlIntent(field);
    if (m_cwSidetone != on) {
        m_cwSidetone = on;  // optimistic — radio status echo supersedes
        emit phoneStateChanged();
        if (!current()) { return; }
    }
    emit controlRequested({field, on});
}

void TransmitModel::setCwIambic(bool on)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::CwIambic;
    const auto current = captureControlIntent(field);
    // Optimistic update — radio firmware v1.4.0.0 doesn't echo `iambic`
    // back in subsequent transmit statuses, so without this our local
    // state goes stale after every user toggle.
    if (m_cwIambic != on) {
        m_cwIambic = on;
        emit phoneStateChanged();
        if (!current()) { return; }
    }
    emit controlRequested({field, on});
}

void TransmitModel::setCwIambicMode(int mode)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::CwIambicMode;
    const auto current = captureControlIntent(field);
    mode = qBound(0, mode, 1);
    if (m_cwIambicMode != mode) {
        m_cwIambicMode = mode;
        emit phoneStateChanged();
        if (!current()) { return; }
    }
    emit controlRequested({field, mode});
}

void TransmitModel::setCwSwapPaddles(bool on)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::CwSwap;
    const auto current = captureControlIntent(field);
    if (m_cwSwapPaddles != on) {
        m_cwSwapPaddles = on;
        emit phoneStateChanged();
        if (!current()) { return; }
    }
    emit controlRequested({field, on});
}

void TransmitModel::setCwlEnabled(bool on)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::CwlEnabled;
    const auto current = captureControlIntent(field);
    if (m_cwlEnabled != on) {
        m_cwlEnabled = on;
        emit phoneStateChanged();
        if (!current()) { return; }
    }
    emit controlRequested({field, on});
}

void TransmitModel::setMonGainCw(int gain)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::CwMonitorGain;
    const auto current = captureControlIntent(field);
    gain = qBound(0, gain, 100);
    if (m_monGainCw != gain) {
        m_monGainCw = gain;
        emit phoneStateChanged();
        if (!current()) { return; }
    }
    emit controlRequested({field, gain});
}

void TransmitModel::setMonPanCw(int pan)
{
    if (refuseControlOffThread()) { return; }
    const auto field = TransmitControlRequest::Field::CwMonitorPan;
    const auto current = captureControlIntent(field);
    pan = qBound(0, pan, 100);
    if (m_monPanCw != pan) {
        m_monPanCw = pan;
        emit phoneStateChanged();
        if (!current()) { return; }
    }
    emit controlRequested({field, pan});
}

// ── Helpers ─────────────────────────────────────────────────────────────────

ATUStatus TransmitModel::parseAtuTuneStatus(const QString& s)
{
    // Values from FlexLib Radio.cs ParseATUTuneStatus()
    if (s == "NONE")               return ATUStatus::None;
    if (s == "TUNE_NOT_STARTED")   return ATUStatus::NotStarted;
    if (s == "TUNE_IN_PROGRESS")   return ATUStatus::InProgress;
    if (s == "TUNE_BYPASS")        return ATUStatus::Bypass;
    if (s == "TUNE_SUCCESSFUL")    return ATUStatus::Successful;
    if (s == "TUNE_OK")            return ATUStatus::OK;
    if (s == "TUNE_FAIL_BYPASS")   return ATUStatus::FailBypass;
    if (s == "TUNE_FAIL")          return ATUStatus::Fail;
    if (s == "TUNE_ABORTED")       return ATUStatus::Aborted;
    if (s == "TUNE_MANUAL_BYPASS") return ATUStatus::ManualBypass;
    qCDebug(lcTransmit) << "TransmitModel: unknown ATU status:" << s;
    return ATUStatus::None;
}

// ─────────────────────────────────────────────────────────────────────
// PTT request coordinator (#2262 — Quindar tones)
// ─────────────────────────────────────────────────────────────────────

void TransmitModel::setQuindarTone(ClientQuindarTone* tone, std::function<bool()> running)
{
    m_quindarTone = tone;
    m_voiceRunning = std::move(running);
    if (!tone) {
        m_introFlash->stop();
        setQuindarActive(false);
    }
}

void TransmitModel::setQuindarActive(bool active)
{
    if (m_quindarActive == active) { return; }
    m_quindarActive = active;
    emit quindarActiveChanged(active);
}

void TransmitModel::setTxModeGetter(TxModeGetter getter)
{
    m_txModeGetter = std::move(getter);
}

void TransmitModel::setPttPreflight(PttPreflight preflight)
{
    m_pttPreflight = std::move(preflight);
}

void TransmitModel::setTuneAdmission(TuneAdmission admission)
{
    m_tuneAdmission = std::move(admission);
}

bool TransmitModel::tuneAdmitted()
{
    if (m_tune) {
        return true;   // already tuning: a repeated start is not a new admission
    }
    if (!m_tuneAdmission) {
        return true;
    }
    const QString message = m_tuneAdmission().trimmed();
    if (message.isEmpty()) {
        return true;
    }
    emit pttBlocked(message);
    emit tuneChanged(m_tune);   // a TUNE toggle may have flipped before calling
    return false;
}

void TransmitModel::setPttOffHook(PttOffHook hook)
{
    m_pttOffHook = std::move(hook);
}

void TransmitModel::clearPttOffHook()
{
    m_pttOffHook = nullptr;
}

bool TransmitModel::isPhoneModeForQuindar() const
{
    if (!m_txModeGetter) return false;
    const QString m = m_txModeGetter();
    // Phone modes accepted for Quindar: SSB families, AM, FM.
    // Digital modes intentionally excluded — the tone would corrupt the
    // digital waveform. FreeDV (FDV/FDVU/FDVL) is excluded for the same
    // reason: it now uses RADAE (the same neural encoder as RADE mode),
    // so a Quindar sine produces codec-artifact noise on air rather than
    // a recognisable signalling tone.
    return m == "USB" || m == "LSB"
        || m == "AM"  || m == "FM"  || m == "NFM";
}

bool TransmitModel::runPttPreflight(PttSource source, bool resyncMoxOnBlock)
{
    if (!m_pttPreflight)
        return true;

    const QString message = m_pttPreflight(source).trimmed();
    if (message.isEmpty())
        return true;

    // A rejected request cannot take over a pending release or its indicator.
    emit pttBlocked(message);

    // A checked MOX button has already toggled before requestPttOn() runs.
    // Force a UI resync even when the internal state was already RX.
    if (resyncMoxOnBlock) {
        if (m_transmitting)
            setTransmitting(false);
        else
            emit moxChanged(false);
    }
    return false;
}

void TransmitModel::cancelPendingQuindarOff()
{
    m_introFlash->stop();
    if (m_pendingMoxOffTimer) {
        m_pendingMoxOffTimer->stop();
        m_pendingMoxOffTimer->deleteLater();
        m_pendingMoxOffTimer = nullptr;
    }
    m_quindarOutroInFlight = false;
}

void TransmitModel::cancelPendingTxOffDelay()
{
    if (m_txOffDelayTimer) {
        m_txOffDelayTimer->stop();
        m_txOffDelayTimer->deleteLater();
        m_txOffDelayTimer = nullptr;
    }
    m_tailRelease.reset();
    cancelTxOffDelayMicTimer();
    setTxOffDelayMicMuted(false);
}

void TransmitModel::cancelTxOffDelayMicTimer()
{
    if (m_txOffDelayMicTimer) {
        m_txOffDelayMicTimer->stop();
        m_txOffDelayMicTimer->deleteLater();
        m_txOffDelayMicTimer = nullptr;
    }
}

void TransmitModel::setTxOffDelayMicMuted(bool muted)
{
    if (m_txOffDelayMicMuted != muted) {
        m_txOffDelayMicMuted = muted;
        emit txOffDelayMicMuteChanged(muted);
    }
}

void TransmitModel::expireTxOffDelayNow()
{
    // The radio left TX on its own (inhibit, interlock drop): the hold has
    // nothing left to protect, so finish the release on the next loop turn
    // through the same path instead of waiting out the timer.
    if (m_txOffDelayTimer) {
        if (m_tailRelease && m_quindarTone) {
            m_quindarTone->forceIdle();  // an outro would hold the key again
        }
        m_txOffDelayTimer->start(0);
    }
}

void TransmitModel::finishVoiceTail()
{
    if (!m_tailRelease) {
        return;
    }
    const PttRelease release = *std::exchange(m_tailRelease, std::nullopt);
    m_txOffDelayTimer->stop();
    m_txOffDelayTimer->deleteLater();
    m_txOffDelayTimer = nullptr;
    cancelTxOffDelayMicTimer();
    if (m_quindarTone) {
        m_quindarTone->forceIdle();  // an outro would hold the key again
    }
    if (release.current()) {
        continuePttOff(release);
    }
}

void TransmitModel::txTargetMayHaveChanged()
{
    if (m_tailRelease && m_txTarget && m_txTarget() != m_heldTxTarget) {
        expireTxOffDelayNow();
    }
}

int TransmitModel::voiceTailMs() const
{
    const bool operatorPtt = m_activePttSource == PttSource::Mox
        || m_activePttSource == PttSource::Footswitch;
    // A radio-side mic does not pass through this client's stages.
    if (!m_voiceTailMs || !operatorPtt || m_micSelection != QLatin1String("PC")
        || !m_txModeGetter || !isVoiceMode(m_txModeGetter())) {
        return 0;
    }
    return std::clamp(m_voiceTailMs(), 0, TxOffDelaySettings::kMaxVoiceTailMs);
}

void TransmitModel::setTxOffDelayMs(int ms)
{
    m_txOffDelayMs = TxOffDelaySettings::clampMs(ms);
}

bool TransmitModel::txOffDelayApplies() const
{
    // Generated and digital sources time their own transmissions; holding the
    // carrier only adds dead air. Same phone-mode set as Quindar.
    return m_txOffDelayMs > 0
        && m_activePttSource != PttSource::Wspr
        && m_activePttSource != PttSource::Dax
        && m_activePttSource != PttSource::Cat
        && isPhoneModeForQuindar();
}

void TransmitModel::invalidatePttRelease()
{
    cancelPendingTxOffDelay();
    const std::function<void()> abandoned = std::exchange(m_pttReleaseAbandoned, {});
    if (m_pttReleaseFence) {
        m_pttReleaseFence->store(false, std::memory_order_release);
        m_pttReleaseFence.reset();
    }
    if (abandoned) {
        abandoned();
    }
}

void TransmitModel::cancelPttRelease()
{
    const quint64 intentEpoch = ++m_moxIntentEpoch;
    ++m_tuneIntentEpoch;
    invalidatePttRelease();
    cancelPendingQuindarOff();
    if (m_quindarTone) {
        m_quindarTone->forceIdle();
    }
    setQuindarActive(false);
    if (intentEpoch == m_moxIntentEpoch) {
        emit pttReleaseCancelled();
    }
}

TransmitModel::PttRelease TransmitModel::capturePttRelease(PttRelease release)
{
    invalidatePttRelease();
    m_pttReleaseFence = std::make_shared<std::atomic<bool>>(true);
    const std::shared_ptr<std::atomic<bool>> fence = m_pttReleaseFence;
    m_pttReleaseAbandoned = std::move(release.abandoned);
    return {[fence, current = std::move(release.isCurrent)] {
                return fence->load(std::memory_order_acquire) && (!current || current());
            },
            [this, fence, finish = std::move(release.finish), ownerThread = thread()] {
                if (QThread::currentThread() == ownerThread) {
                    if (!fence->exchange(false, std::memory_order_acq_rel)) {
                        return;
                    }
                    // Normal completion owns its queued unkey. Cancellation
                    // must not retire that producer before the write returns.
                    m_pttReleaseAbandoned = {};
                    if (finish) {
                        finish();
                    } else {
                        setMox(false);
                    }
                } else {
                    qCWarning(lcProtocol) << "PTT release refused off the model owning thread";
                }
            }, {}};
}

void TransmitModel::dispatchMoxOff(const PttRelease& release)
{
    if (!release.current()) {
        return;
    }
    if (m_pttOffHook) {
        m_pttOffHook(release);
        return;
    }
    release.release();
}

void TransmitModel::requestPttOn(PttSource source)
{
    requestPttOn(source, {}, {});
}

void TransmitModel::requestPttOn(PttSource source, std::function<KeyingPermit()> admit,
                                std::function<void()> engage)
{
    if (!runPttPreflight(source)) {
        return;
    }
    // Only the operator's own second press continues a held voice over.
    if (source != PttSource::Mox && source != PttSource::Footswitch) {
        finishVoiceTail();
    }
    const KeyingPermit permit = admit ? admit()
        : m_keyingAdmission ? m_keyingAdmission(KeyingIntent::Mox, true) : KeyingPermit{};
    if ((admit || m_keyingAdmission) && (!permit || !permit())) {
        return;
    }
    // Keying again inside the TX off delay continues the same over: the radio
    // never unkeyed, so no Quindar intro is owed.
    const bool resumingHeldRelease = m_txOffDelayTimer != nullptr;
    invalidatePttRelease();

    // Remember who asked to key so the status-bar TX timer can exclude
    // TCI-hardware and DAX transmits (both surface as source=SW at the radio).
    m_activePttSource = source;

    // If Quindar is enabled + phone mode + we have an engine, start
    // the intro tone alongside MOX so the radio keys up while the
    // tone plays (the tone gets transmitted as part of the audio).
    auto* tone = m_quindarTone;

    // Coalesce a re-engage that fires during the outro window — flip
    // phase back to Live, cancel the pending xmit-0 timer, and skip a
    // fresh intro so the user doesn't feel an outro+intro dead zone.
    const bool voice = source != PttSource::Wspr && source != PttSource::Dax
        && (!m_voiceRunning || m_voiceRunning());
    if (!voice && tone) {
        cancelPendingQuindarOff();
        tone->forceIdle();
        setQuindarActive(false);
    }
    if (voice && m_quindarOutroInFlight && tone && tone->isEnabled()
        && tone->phase() == ClientQuindarTone::Phase::Disengaging) {
        if (tone->coalesceReEngage()) {
            cancelPendingQuindarOff();
            // Outro flash ends — phase is now back in Live, no tone
            // playing locally.  MOX is already true (we never sent
            // xmit 0); just bail.
            setQuindarActive(false);
            if (engage && (!permit || permit())) {
                engage(); // transfer the backend fence to this admitted producer
            }
            return;
        }
    }

    if (m_quindarOutroInFlight) {
        // The audio phase may finish just before the release timer fires.
        // An admitted new over owns the next edge.
        cancelPendingQuindarOff();
        setQuindarActive(false);
    }
    if (voice && !resumingHeldRelease
        && tone && tone->isEnabled() && isPhoneModeForQuindar()) {
        tone->startIntro();
        // Flash the QUIN chip for the intro duration; the audio thread
        // auto-transitions Engaging → Live when its frame counter
        // hits the same duration, so we model the visible flash with
        // a single-shot timer here on the GUI thread.
        m_introFlash->start(std::max(50, tone->currentIntroDurationMs()));
        setQuindarActive(true);
    }
    if (!permit || permit()) {
        if (engage) {
            engage();
        } else {
            setMox(true);
        }
    }
}

void TransmitModel::requestPttOff(PttSource source)
{
    requestPttOff(source, {});
}

void TransmitModel::requestPttOff(PttSource /*source*/, PttRelease scopedRelease)
{
    if (m_pttReleaseFence && m_pttReleaseFence->load(std::memory_order_acquire)) {
        return; // a duplicate release must not truncate an in-flight normal tail
    }
    const PttRelease release = capturePttRelease(std::move(scopedRelease));
    const int operatorMs = txOffDelayApplies() ? m_txOffDelayMs : 0;
    const int tailMs = voiceTailMs();
    if (operatorMs == 0 && tailMs == 0) {
        continuePttOff(release);
        return;
    }
    // What the mic hears in the operator's own delay still has to come out of
    // the stage, so the tail follows it.
    const int micMs = std::min(operatorMs, TxOffDelaySettings::kAudioWindowMs);
    const int holdMs = tailMs > 0 ? std::max(operatorMs, micMs + tailMs) : operatorMs;
    if (tailMs > 0 && m_txTarget) {
        m_heldTxTarget = m_txTarget();
    }

    // A PC mic is muted when the audio window passes. A radio-side mic (MIC, BAL,
    // LINE, ACC) never passes through this client, so it stays live for the whole
    // hold; the operator chooses that length, and the setting's tooltip says so.
    if (micMs == 0) {
        setTxOffDelayMicMuted(true);
        if (!release.current()) {
            return;
        }
    } else if (m_micSelection == QLatin1String("PC") && holdMs > micMs) {
        m_txOffDelayMicTimer = new QTimer(this);
        m_txOffDelayMicTimer->setSingleShot(true);
        m_txOffDelayMicTimer->setTimerType(Qt::PreciseTimer);
        connect(m_txOffDelayMicTimer, &QTimer::timeout, this, [this] {
            cancelTxOffDelayMicTimer();
            setTxOffDelayMicMuted(true);
        });
        m_txOffDelayMicTimer->start(micMs);
    }

    // The timer only ever completes a release; it cannot key. A stale release
    // (re-key, reset, stop, disconnect) is dropped by the current() check.
    m_txOffDelayTimer = new QTimer(this);
    m_txOffDelayTimer->setSingleShot(true);
    m_txOffDelayTimer->setTimerType(Qt::PreciseTimer);
    connect(m_txOffDelayTimer, &QTimer::timeout, this,
            [this, release, timer = m_txOffDelayTimer]() {
        timer->deleteLater();
        if (timer != m_txOffDelayTimer) {
            return;
        }
        m_txOffDelayTimer = nullptr;
        m_tailRelease.reset();
        if (release.current()) {
            continuePttOff(release);
        }
    });
    if (tailMs > 0) {
        m_tailRelease = release;
    }
    m_txOffDelayTimer->start(holdMs);
}

void TransmitModel::continuePttOff(const PttRelease& release)
{
    auto* tone = m_quindarTone;

    // No Quindar, no phone mode, or already shutting down → straight
    // through.  The phase check is essential — if MOX was never on
    // (or already off) we shouldn't run an outro.
    m_introFlash->stop();
    if (!tone || !tone->isEnabled() || !isPhoneModeForQuindar()
        || (m_voiceRunning && !m_voiceRunning())
        || tone->phase() == ClientQuindarTone::Phase::Idle
        || m_quindarOutroInFlight) {
        cancelPendingQuindarOff();
        if (tone) { tone->forceIdle(); }
        setQuindarActive(false);
        dispatchMoxOff(release);
        return;
    }

    // Start the outro and defer xmit 0 by the outro duration so the
    // tone gets transmitted before the radio unkeys.  Outro duration
    // is style-dependent and computed from current settings.
    tone->startOutro();
    setQuindarActive(true);
    if (!release.current()) {
        return;
    }
    const int outroMs = std::max(50, tone->currentOutroDurationMs());

    cancelPendingQuindarOff();
    m_quindarOutroInFlight = true;
    m_pendingMoxOffTimer = new QTimer(this);
    m_pendingMoxOffTimer->setSingleShot(true);
    m_pendingMoxOffTimer->setInterval(outroMs);
    connect(m_pendingMoxOffTimer, &QTimer::timeout, this, [this, release, timer = m_pendingMoxOffTimer]() {
        // If a re-engage happened during the outro window the timer
        // would have been cancelled; if we're here, the outro fully
        // completed and it's safe to flip MOX off.
        timer->deleteLater();
        if (timer != m_pendingMoxOffTimer) {
            return;
        }
        m_pendingMoxOffTimer = nullptr;
        m_quindarOutroInFlight = false;
        if (m_quindarTone) { m_quindarTone->forceIdle(); }
        setQuindarActive(false);
        dispatchMoxOff(release);
    });
    m_pendingMoxOffTimer->start();
}

bool TransmitModel::radioMicrophoneMayFeed(PttSource source, const QString& txMode)
{
    const bool operatorVoice = source == PttSource::Mox || source == PttSource::Footswitch;
    return operatorVoice && isVoiceMode(txMode);
}

} // namespace AetherSDR
