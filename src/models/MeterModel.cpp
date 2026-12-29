#include "MeterModel.h"

#include <algorithm>
#include "core/LogManager.h"
#include <QDebug>
#include <QDateTime>
#include <QPointer>
#include <QJsonArray>
#include <QJsonObject>
#include <cmath>
#include <optional>
#include <type_traits>

namespace AetherSDR {

namespace {

// Forward power at or below which the radio is treated as not transmitting, so
// the display snaps to zero instead of decaying towards it (#4540).
//
// A radio with no carrier reports 0 dBm on FWDPWR, and 10^(0/10)/1000 is
// 0.001 W — small, but NOT zero, which is the whole problem: an
// exponential-decay filter converges on it rather than reaching it. The
// threshold is a hair above that floor so the "no carrier" case is caught
// exactly, while any genuine reading (0 dBm is already 30 dB below a 1 W
// carrier) stays on the smoothed path.
constexpr float kNoCarrierWatts = 0.0011f;
// MeterModel::kMinForwardWattsForSwr — the SWR power floor — now lives in the
// header, because `radiocert`'s keyed-RF precondition has to reason about the
// same number: the finding it suppresses is "TX:SWR never fed".
//
// ⚠ THIS IS THE CONSUMER'S FLOOR, NOT THE CONDITION SWR IS FED UNDER. An
// earlier wording here said SWR "is fed exactly when forward power clears this
// floor", and that is false for any backend with a gate of its own: Hl2Backend
// withholds SWR below kMinForwardCountsForSwr (320 counts, ~74 mW), about 67x
// above this floor. Reading this comment as the whole condition is what made
// `radiocert` report a healthy TX:SWR as DEFINED BUT NEVER FED (#7063). A
// producer's gate is discoverable through IRadioBackend::HealthSnapshot's
// kSwrGateCounts / kSwrGateClearsWhileKeyed keys; ask there, do not assume this
// number is the only threshold in the chain.
//
// NOTE: kNoCarrierWatts (#4540) and kMinForwardWattsForSwr (#4533) share the
// same numeric floor but answer different questions -- "is a carrier present"
// versus "is there power behind this ratio" -- and are kept separate so a
// future change to one cannot silently move the other.

constexpr qint64 kCompressionSummaryLogIntervalMs = 500;
constexpr qint64 kDirectionalMeterFreshnessMs = 500;
constexpr int kMinTxWaveformSourceIndex = 8;

// Wall-clock exponential smoothing for FWDPWR anchored to FlexRadio's 20 Hz
// (50 ms) cadence: alpha = 1 - exp(-dt / tau) matches legacy alpha=0.50 attack
// and alpha=0.15 decay at dt=50 ms while keeping slower pollers responsive.
constexpr double kFwdPowerRefDtSec = 0.050;
constexpr double kFwdPowerLegacyAttackAlpha = 0.50;
constexpr double kFwdPowerLegacyDecayAlpha = 0.15;
constexpr double kFwdPowerMinDtSec = 0.001;
constexpr double kFwdPowerMaxDtSec = 2.0;
constexpr qint64 kFwdPowerSlowGapNs = 80'000'000;
constexpr float kFwdPowerSeedFloorWatts = 0.01f;

float forwardPowerStep(float previous, float watts)
{
    if (previous < kFwdPowerSeedFloorWatts) {
        return watts;
    }
    const float alpha = static_cast<float>(watts > previous
        ? kFwdPowerLegacyAttackAlpha : kFwdPowerLegacyDecayAlpha);
    return alpha * watts + (1.0f - alpha) * previous;
}

double fwdPowerAttackTauSec()
{
    static const double kTau = -kFwdPowerRefDtSec / std::log(1.0 - kFwdPowerLegacyAttackAlpha);
    return kTau;
}

double fwdPowerDecayTauSec()
{
    static const double kTau = -kFwdPowerRefDtSec / std::log(1.0 - kFwdPowerLegacyDecayAlpha);
    return kTau;
}

bool isRelativePowerUnit(const QString& unit)
{
    return unit.compare(QLatin1String("Percent"), Qt::CaseInsensitive) == 0;
}

std::optional<float> directionalPowerWatts(const QString& unit, float value)
{
    if (isRelativePowerUnit(unit)) {
        return std::nullopt;
    }
    if (unit.compare(QLatin1String("Watts"), Qt::CaseInsensitive) == 0
        || unit.compare(QLatin1String("W"), Qt::CaseInsensitive) == 0) {
        return value;
    }
    return std::pow(10.0f, value / 10.0f) / 1000.0f;
}

float compressionValueForGauge(float compPeakDb, float maximumDb)
{
    // The radio reports COMPPEAK directly as the compression amount.
    // Keep the physical amount positive and honor the backend's declared face.
    return qBound(0.0f, compPeakDb, maximumDb);
}

QJsonObject meterToJson(const MeterDef& def, bool hasValue, float value, qint64 ageMs)
{
    QJsonObject obj;
    obj["index"] = def.index;
    obj["source"] = def.source;
    obj["source_index"] = def.publishedSourceIndex();
    obj["name"] = def.name;
    obj["unit"] = def.unit;
    obj["low"] = def.low;
    obj["high"] = def.high;
    obj["description"] = def.description;
    obj["unavailable_reason"] = def.unavailableReason;
    obj["has_value"] = hasValue;
    obj["value"] = hasValue ? QJsonValue(value) : QJsonValue();
    // Milliseconds since this meter's value last updated (-1 = never). Lets a
    // consumer reject stale reads — a value with a large/-1 age is not a live
    // measurement (e.g. PACURRENT before the radio first reports it). (#3646)
    obj["age_ms"] = hasValue ? QJsonValue(ageMs) : QJsonValue(-1);
    return obj;
}

} // namespace

MeterModel::MeterModel(QObject* parent)
    : QObject(parent)
{}

void MeterModel::setTgxlHandle(quint32 handle)
{
    if (m_tgxlHandle == handle) return;
    m_tgxlHandle = handle;
    rescanAmpMeters();
}

void MeterModel::setAmpHandle(quint32 handle)
{
    if (m_ampHandle == handle) return;
    m_ampHandle = handle;
    rescanAmpMeters();
}

bool MeterModel::isTgxlMeter(int sourceIndex) const
{
    return m_tgxlHandle != 0 && sourceIndex == static_cast<int>(m_tgxlHandle);
}

bool MeterModel::isAmpMeter(int sourceIndex) const
{
    if (isTgxlMeter(sourceIndex)) return false;
    return m_ampHandle == 0 || sourceIndex == static_cast<int>(m_ampHandle);
}

void MeterModel::rescanAmpMeters()
{
    // Meter definitions may arrive before either handle is known, routing
    // every AMP meter to the PGXL slot until then (#600).
    const bool hadAmpVital = m_hasAmpDrainCurrentValue || m_hasAmpTempValue;
    m_tgxlFwdIdx = -1;
    m_tgxlSwrIdx = -1;
    m_tgxlFwdPwr = 0.0f;
    m_tgxlSwr = 1.0f;
    m_lastTgxlFwdPowerUpdateMs = 0;
    m_lastTgxlSwrUpdateMs = 0;
    m_ampFwdPwrIdx = -1;
    m_ampSwrIdx = -1;
    m_ampDrvIdx = -1;
    m_ampDrv = 0.0f;
    m_hasAmpDrvValue = false;
    m_hasAmpPwrValue = false;
    m_ampTempIdx = -1;
    m_ampIdIdx = -1;
    m_ampDrainCurrent = 0.0f;
    m_hasAmpDrainCurrentValue = false;
    // TEMP is handle-matched below, so it may not be found again either.
    m_ampTemp = 0.0f;
    m_hasAmpTempValue = false;
    for (auto it = m_defs.constBegin(); it != m_defs.constEnd(); ++it) {
        const auto& def = *it;
        if (def.source == "AMP" && def.name == "FWD" && def.unit == "dBm") {
            if (isTgxlMeter(def.sourceIndex))
                m_tgxlFwdIdx = def.index;
            else if (isAmpMeter(def.sourceIndex))
                m_ampFwdPwrIdx = def.index;
        } else if (def.source == "AMP" && def.name == "RL") {
            if (isTgxlMeter(def.sourceIndex))
                m_tgxlSwrIdx = def.index;
            else if (isAmpMeter(def.sourceIndex))
                m_ampSwrIdx = def.index;
        } else if (def.source == "AMP" && def.name == "DRV" && def.unit == "dBm") {
            // Handle-matched like FWD and RL even though only the PGXL
            // publishes DRV today: the routing rule is "which device is this
            // meter about", and answering it per-name would put a tuner's
            // drive meter on the amplifier's panel the day one appears.
            if (isAmpMeter(def.sourceIndex))
                m_ampDrvIdx = def.index;
        } else if (def.source == "AMP" && def.name == "TEMP") {
            // Handle-matched for the same reason as DRV and ID.
            if (isAmpMeter(def.sourceIndex))
                m_ampTempIdx = def.index;
        } else if (def.source == "AMP" && def.name == "ID" && def.unit == "Amps") {
            // Handle-matched for the same reason as DRV.
            if (isAmpMeter(def.sourceIndex))
                m_ampIdIdx = def.index;
        }
    }
    // The readings start again from the next sample; until then consumers
    // fall back to their other source.
    if (hadAmpVital) {
        emit ampVitalsChanged(m_ampDrainCurrent, false, false, m_ampTemp, false, false);
    }
}

void MeterModel::defineMeter(const MeterDef& def)
{
    ++m_definitionRevision;
    if (def.index == m_fwdPwrIdx || def.index == m_refPwrIdx
        || (def.source.startsWith("TX") && (def.name == "FWDPWR" || def.name == "REFPWR"))) {
        m_directionalPowerSample.reset();
    }
    const auto previous = m_defs.constFind(def.index);
    const bool redefinition = previous != m_defs.constEnd()
        && previous->source == def.source && previous->sourceIndex == def.sourceIndex
        && previous->name == def.name;
    if (previous != m_defs.constEnd() && !redefinition) {
        // An ID reused for a different meter must lose every old route/sample.
        // This is an incoming definition, not a protocol removal: keep the
        // context of its current block while purging the previous identity.
        const int sliceContext = m_manifestSliceContext;
        removeMeter(def.index);
        m_manifestSliceContext = sliceContext;
    }
    if (redefinition && def.source == QStringLiteral("SLC")
        && def.name == QStringLiteral("LEVEL") && previous->unit != def.unit) {
        m_values.remove(def.index);
        m_valueUpdatedMs.remove(def.index);
        m_valueReceivedNs.remove(def.index);
    }
    const bool nativeUnitChanged = redefinition && def.index == m_nativeAlcIndex
        && previous->unit != def.unit;
    m_defs[def.index] = def;
    if (nativeUnitChanged) {
        m_nativeAlcIndex = -1;
        emit alcValueChanged(alcValue(), alcUnit());
    }
    if (def.source == "SLC") {
        m_manifestSliceContext = def.sourceIndex;
    } else if (!isTxWaveformMeter(def)) {
        // A non-waveform block ends the observed SLC -> TX manifest context.
        m_manifestSliceContext = -1;
    }

    // Cache indices for high-frequency lookups
    if (def.source == "SLC" && def.name == "LEVEL")
        m_sLevelIdxBySlice[def.sourceIndex] = def.index;
    else if (def.source == "SLC" && def.name == "ESC")
        m_escLevelIdxBySlice[def.sourceIndex] = def.index;
    else if (def.source.startsWith("TX") && def.name == "FWDPWR") {
        m_fwdPwrIdx = def.index;
        m_fwdPwrUnit = def.unit;
    }
    else if (def.source.startsWith("TX") && def.name == "REFPWR") {
        m_refPwrIdx = def.index;
        m_refPwrUnit = def.unit;
    }
    else if (def.source.startsWith("TX") && def.name == "SWR")
        m_swrIdx = def.index;
    else if (def.name == "MICPEAK")
        m_micPeakIdx = def.index;
    else if (isTxWaveformMeter(def) && def.name == "COMPPEAK") {
        registerTxWaveformMeter(def, redefinition,
                                m_compPeakIdxByTxSource, m_compPeakIdxBySlice);
    }
    else if (def.name == "MIC")
        m_micLevelIdx = def.index;
    else if (def.name == "COMP")
        m_compLevelIdx = def.index;
    else if (def.name == "HWALC")
        m_hwAlcIdx = def.index;
    else if (isTxWaveformMeter(def) && def.name == "ALC") {
        registerTxWaveformMeter(def, redefinition,
                                m_swAlcIdxByTxSource, m_swAlcIdxBySlice);
    }
    else if (def.name == "ALC") {
        qCWarning(lcMeters) << "MeterModel: ALC definition has no TX waveform route"
                            << def.index << def.source << def.sourceIndex;
    }
    else if (isTxWaveformMeter(def) && def.name == "ALCGAIN") {
        registerTxWaveformMeter(def, redefinition,
                                m_alcGainIdxByTxSource, m_alcGainIdxBySlice);
    }
    else if (def.name == "ALCGAIN") {
        qCWarning(lcMeters) << "MeterModel: ALCGAIN definition has no TX waveform route"
                            << def.index << def.source << def.sourceIndex;
    }
    else if (isTxWaveformMeter(def)
             && (def.name == QLatin1String(txStageMeterName(TxStageMeter::EqPeak))
                 || def.name == QLatin1String(txStageMeterName(TxStageMeter::LevelerGain))
                 || def.name == QLatin1String(txStageMeterName(TxStageMeter::CfcGain)))) {
        for (int i = 0; i < kTxStageMeterCount; ++i) {
            if (def.name == QLatin1String(txStageMeterName(static_cast<TxStageMeter>(i)))) {
                registerTxWaveformMeter(def, redefinition, m_txStageIdxByTxSource[i],
                                        m_txStageIdxBySlice[i]);
            }
        }
    }
    else if (isTxWaveformMeter(def)
             && (def.name == "SC_MIC" || def.name == "SC_FILT_1"
                 || def.name == "SC_FILT_2")) {
        // All waveform meters share the same stable registration policy.
        QMap<int, int>& byTxSource = def.name == "SC_MIC" ? m_scMicIdxByTxSource
                                        : def.name == "SC_FILT_1" ? m_scFilt1IdxByTxSource
                                                                  : m_scFilt2IdxByTxSource;
        QMap<int, int>& bySlice = def.name == "SC_MIC" ? m_scMicIdxBySlice
                                   : def.name == "SC_FILT_1" ? m_scFilt1IdxBySlice
                                                             : m_scFilt2IdxBySlice;
        registerTxWaveformMeter(def, redefinition, byTxSource, bySlice);
    }
    else if (def.source != "AMP" && def.name == "PATEMP")
        m_paTempIdx = def.index;
    else if (def.source == "RAD" && def.name == "PACURRENT")
        m_paCurrentIdx = def.index;
    else if (def.name == "+13.8A")
        m_supplyIdx = def.index;
    // Amplifier meters (source "AMP")
    // Multiple FWD/RL meters exist — one per amplifier handle.
    // TGXL meters go to TunerApplet (m_tgxlFwd/SwrIdx).
    // PGXL meters go to AmpApplet (m_ampFwdPwrIdx/SwrIdx/TempIdx).
    // Distinguish by matching def.sourceIndex against the known handles.
    else if (def.source == "AMP" && def.name == "FWD" && def.unit == "dBm") {
        if (isTgxlMeter(def.sourceIndex))
            m_tgxlFwdIdx = def.index;
        else if (isAmpMeter(def.sourceIndex))
            m_ampFwdPwrIdx = def.index;
    }
    else if (def.source == "AMP" && def.name == "RL") {
        if (isTgxlMeter(def.sourceIndex))
            m_tgxlSwrIdx = def.index;
        else if (isAmpMeter(def.sourceIndex))
            m_ampSwrIdx = def.index;
    }
    else if (def.source == "AMP" && def.name == "DRV" && def.unit == "dBm") {
        // Exciter power measured at the amplifier's input. See rescanAmpMeters
        // for why this is handle-matched rather than name-matched.
        if (isAmpMeter(def.sourceIndex))
            m_ampDrvIdx = def.index;
    }
    else if (def.source == "AMP" && def.name == "TEMP") {
        // The PGXL's PA heatsink. Handle-matched for the same reason as DRV:
        // a tuner's TEMP, should one appear, must not land on the amplifier,
        // where it would also hold off the PGXL's own reading.
        if (isAmpMeter(def.sourceIndex))
            m_ampTempIdx = def.index;
    }
    else if (def.source == "AMP" && def.name == "ID" && def.unit == "Amps") {
        // The PGXL's drain current. Handle-matched for the same reason as DRV.
        if (isAmpMeter(def.sourceIndex))
            m_ampIdIdx = def.index;
    }

    recomputeSourceIndexMins();

    qCDebug(lcMeters) << "MeterModel: defined meter" << def.index
             << def.source << def.sourceIndex << def.name
             << def.unit << "[" << def.low << "->" << def.high << "]";
    if (isTxWaveformMeter(def) && def.name == "COMPPEAK") {
        logCompressionMeterMap(def);
    }
    emit meterDefinitionChanged(def.index);
}

QList<int> MeterModel::firstDefinedIndices(int limit, std::optional<int> after) const
{
    QList<int> indices;
    for (auto it = after ? m_defs.upperBound(*after) : m_defs.cbegin();
         it != m_defs.cend() && indices.size() < limit; ++it) {
        indices.append(it.key());
    }
    return indices;
}

void MeterModel::removeMeter(int index)
{
    ++m_definitionRevision;
    if (index == m_fwdPwrIdx || index == m_refPwrIdx) {
        m_directionalPowerSample.reset();
    }
    // Withdrawing an undeclared index is a no-op: backends withdraw defensively
    // during teardown without knowing which declarations landed. Proceeding would
    // reset m_manifestSliceContext (the next definition loses its SLC context) and
    // emit meterRemoved() for a meter no consumer saw. m_defs is the only map
    // defineMeter() always populates, so absent here means absent everywhere.
    if (!m_defs.contains(index)) {
        return;
    }
    const int activeSwAlcIdx = swAlcIndexForActiveTxSlice();
    // Resolved BEFORE the maps are erased, exactly like the filter taps below:
    // once the entry is gone the resolver returns -1 and the reading would
    // outlive the meter it describes.
    const int activeAlcGainIdx = alcGainIndexForActiveTxSlice();
    std::array<int, kTxStageMeterCount> activeTxStageIdx{};
    for (int i = 0; i < kTxStageMeterCount; ++i) {
        activeTxStageIdx[i] = txStageIndexForActiveTxSlice(static_cast<TxStageMeter>(i));
    }
    // Removal starts a new manifest lifecycle. Existing ownership survives,
    // but newly declared meters need fresh SLC context or the source fallback.
    m_manifestSliceContext = -1;
    m_defs.remove(index);
    m_values.remove(index);
    m_valueUpdatedMs.remove(index);
    m_valueReceivedNs.remove(index);

    const auto matchesIndex = [index](QMap<int, int>::iterator entry) {
        return entry.value() == index;
    };
    m_sLevelIdxBySlice.removeIf(matchesIndex);
    m_escLevelIdxBySlice.removeIf(matchesIndex);
    const bool removedCompSource = m_compPeakIdxByTxSource.removeIf(matchesIndex) > 0;
    const bool removedCompSlice = m_compPeakIdxBySlice.removeIf(matchesIndex) > 0;
    const bool compressionMapChanged = removedCompSource || removedCompSlice;
    if (index == m_fwdPwrIdx) {
        m_fwdPwrIdx = -1;
        m_fwdPwrUnit.clear();
        // Clear the sample and stamp too, not only the route: fwdPowerIfLive() gates on
        // the stamp, so a FWDPWR meter re-declared within kTxMeterStaleMs would
        // otherwise report the departed meter's watts before any packet arrives.
        // A zero stamp also returns swrSampleLive() to its "no forward power" branch.
        m_fwdPower = {};
        m_fwdPowerInstant = 0.0f;
        m_lastFwdPowerUpdateMs = 0;
    }
    if (index == m_refPwrIdx) {
        m_refPwrIdx = -1;
        m_refPwrUnit.clear();
        m_reflectedPower = 0.0f;
        m_lastReflectedPowerUpdateMs = 0;
    }
    if (index == m_swrIdx)      m_swrIdx = -1;
    if (index == m_micPeakIdx)   m_micPeakIdx = -1;
    if (index == m_micLevelIdx)  m_micLevelIdx = -1;
    if (index == m_compLevelIdx) m_compLevelIdx = -1;
    if (index == m_hwAlcIdx)     m_hwAlcIdx = -1;
    m_swAlcIdxByTxSource.removeIf(matchesIndex);
    m_swAlcIdxBySlice.removeIf(matchesIndex);
    if (index == activeSwAlcIdx) {
        m_swAlc = kAlcGaugeFloorDbfs;
        m_nativeAlcIndex = -1;
        emit swAlcChanged(m_swAlc);
        emit alcValueChanged(alcValue(), alcUnit());
    }
    m_alcGainIdxByTxSource.removeIf(matchesIndex);
    m_alcGainIdxBySlice.removeIf(matchesIndex);
    if (index == activeAlcGainIdx && clearAlcGainState()) {
        emit alcGainChanged(m_alcGainDb);
    }
    for (int i = 0; i < kTxStageMeterCount; ++i) {
        m_txStageIdxByTxSource[i].removeIf(matchesIndex);
        m_txStageIdxBySlice[i].removeIf(matchesIndex);
        if (index == activeTxStageIdx[i] && m_txStageHasValue[i]) {
            m_txStageHasValue[i] = false;
            m_txStageValue[i] = 0.0f;
            emit txStageMeterChanged(i, 0.0f);
        }
    }
    // A level must never outlive the meter it describes.
    // Resolve the ACTIVE indices BEFORE erasing: once the entry is gone the
    // resolver returns -1 and the has-a-sample flag would never be cleared.
    const int activeScMic   = scMicIndexForActiveTxSlice();
    const int activeScFilt1 = scFilt1IndexForActiveTxSlice();
    const int activeScFilt2 = scFilt2IndexForActiveTxSlice();
    for (QMap<int, int>* m : {&m_scMicIdxByTxSource, &m_scMicIdxBySlice,
                              &m_scFilt1IdxByTxSource, &m_scFilt1IdxBySlice,
                              &m_scFilt2IdxByTxSource, &m_scFilt2IdxBySlice}) {
        m->removeIf(matchesIndex);
    }

    if (index == activeScMic)   m_hasScMicValue = false;
    if (index == activeScFilt1) m_hasScFilt1Value = false;
    if (index == activeScFilt2) m_hasScFilt2Value = false;
    if (index == m_paTempIdx) {
        m_paTempIdx = -1;
        m_hasPaTempValue = false;
    }
    if (index == m_paCurrentIdx) {
        m_paCurrentIdx = -1;
        m_hasPaCurrentValue = false;
    }
    if (index == m_supplyIdx) {
        m_supplyIdx = -1;
        m_hasSupplyVoltsValue = false;   // the sample cannot outlive its meter
    }
    bool ampMeterWithdrawn = false;
    if (index == m_ampFwdPwrIdx) {
        m_ampFwdPwrIdx = -1;
        m_ampFwdPwr = 0.0f;
        ampMeterWithdrawn = true;
    }
    if (index == m_ampSwrIdx) {
        m_ampSwrIdx = -1;
        m_ampSwr = 1.0f;
        ampMeterWithdrawn = true;
    }
    if (m_ampFwdPwrIdx < 0 && m_ampSwrIdx < 0) m_hasAmpPwrValue = false;
    if (index == m_ampDrvIdx) {
        m_ampDrvIdx = -1;
        m_ampDrv = 0.0f;
        m_hasAmpDrvValue = false;
        ampMeterWithdrawn = true;
    }
    bool ampVitalWithdrawn = false;
    if (index == m_ampTempIdx) {
        m_ampTempIdx = -1;
        m_ampTemp = 0.0f;
        m_hasAmpTempValue = false;
        ampMeterWithdrawn = true;
        ampVitalWithdrawn = true;
    }
    if (index == m_ampIdIdx) {
        m_ampIdIdx = -1;
        m_ampDrainCurrent = 0.0f;
        m_hasAmpDrainCurrentValue = false;
        ampVitalWithdrawn = true;
    }
    // Announce the withdrawal. Clearing the cache is not enough on its own:
    // the amplifier panel only ever hears about these meters through this
    // signal, so without it the row keeps rendering the last reading of a
    // meter that no longer exists — a drive figure, at full scale, for an
    // amplifier nobody is talking to any more.
    if (ampMeterWithdrawn) {
        emit ampMetersChanged(m_ampFwdPwr, m_ampSwr, m_ampTemp,
                              m_hasAmpDrvValue ? m_ampDrv : 0.0f,
                              m_hasAmpDrvValue);
    }
    if (ampVitalWithdrawn) {
        emit ampVitalsChanged(m_ampDrainCurrent, m_hasAmpDrainCurrentValue, false,
                              m_ampTemp, m_hasAmpTempValue, false);
    }
    if (index == m_tgxlFwdIdx) {
        m_tgxlFwdIdx = -1;
        m_tgxlFwdPwr = 0.0f;
        m_lastTgxlFwdPowerUpdateMs = 0;
    }
    if (index == m_tgxlSwrIdx) {
        m_tgxlSwrIdx = -1;
        m_tgxlSwr = 1.0f;
        m_lastTgxlSwrUpdateMs = 0;
    }

    recomputeSourceIndexMins();
    if (compressionMapChanged) {
        clearCompressionState();
        logCompressionSummary("meter-removed", true);
    }
    // Presence subscribers query the routing maps synchronously. Notify only
    // after the withdrawn meter has been removed from every index map.
    emit meterRemoved(index);
}

float MeterModel::convertRaw(const MeterDef& def, qint16 raw) const
{
    // Conversion factors from FlexLib Meter.cs UpdateValue()
    // FlexLib uses volt_denom=1024 for fw < 1.11.0.0, 256 for newer.
    // FLEX-8600 fw v1.4.0.0 is a newer product and uses 256.
    if (def.unit == "dBm" || def.unit == "dB" || def.unit == "dBFS" || def.unit == "SWR")
        return static_cast<float>(raw) / 128.0f;
    if (def.unit == "Volts" || def.unit == "Amps")
        return static_cast<float>(raw) / 256.0f;
    if (def.unit == "degF" || def.unit == "degC")
        return static_cast<float>(raw) / 64.0f;
    return static_cast<float>(raw);
}

bool MeterModel::splitMeterId(const QString& meterId, QString* source,
                              QString* name, int* sourceIndex)
{
    const int colon = meterId.indexOf(QLatin1Char(':'));
    if (colon <= 0 || colon + 1 >= meterId.size()) {
        return false;
    }

    QString src = meterId.left(colon);

    // Trailing digits are the source index. Consumed from the END so a source
    // whose NAME contains a digit is untouched, and only when at least one
    // non-digit remains — a token that is all digits is not a source with an
    // index, it is a malformed id, and stripping it would leave nothing to
    // match on.
    int firstDigit = src.size();
    while (firstDigit > 0 && src.at(firstDigit - 1).isDigit()) {
        --firstDigit;
    }

    int index = -1;
    if (firstDigit > 0 && firstDigit < src.size()) {
        bool ok = false;
        const int parsed = src.mid(firstDigit).toInt(&ok);
        if (ok) {
            index = parsed;
            src.truncate(firstDigit);
        }
    }

    if (source) {
        *source = src;
    }
    if (name) {
        *name = meterId.mid(colon + 1);
    }
    if (sourceIndex) {
        *sourceIndex = index;
    }
    return true;
}

bool MeterModel::updateValueByName(const QString& source, const QString& name,
                                   float converted, int sourceIndex)
{
    if (!std::isfinite(converted)) {
        return false;
    }
    const int idx = findMeter(source, name, sourceIndex);
    if (idx < 0)
        return false;
    const MeterDef* def = meterDef(idx);
    if (!def)
        return false;

    // Preserve the established physical range limits without quantizing.
    // Flex wire packets still use convertRaw() unchanged.
    float scale = 1.0f;
    if (def->unit == "dBm" || def->unit == "dB" || def->unit == "dBFS" || def->unit == "SWR")
        scale = 128.0f;
    else if (def->unit == "Volts" || def->unit == "Amps")
        scale = 256.0f;
    else if (def->unit == "degF" || def->unit == "degC")
        scale = 64.0f;

    const float bounded = std::clamp(converted, -32768.0f / scale, 32767.0f / scale);
    applyValues(QVector<quint16>{static_cast<quint16>(idx)}, QVector<float>{bounded});
    return true;
}

void MeterModel::clear()
{
    ++m_definitionRevision;
    m_directionalPowerSample.reset();
    m_directionalPowerSession.reset();
    m_directionalForwardDefinition.reset();
    m_directionalReflectedDefinition.reset();
    m_defs.clear();
    m_values.clear();
    m_valueUpdatedMs.clear();
    m_valueReceivedNs.clear();
    m_sLevelIdxBySlice.clear();
    m_escLevelIdxBySlice.clear();
    m_compPeakIdxByTxSource.clear();
    m_compPeakIdxBySlice.clear();
    m_minSliceSourceIndex = -1;
    m_minTxWaveformSourceIndex = -1;
    m_manifestSliceContext = -1;
    m_activeTxSlice = -1;
    m_fwdPwrIdx = -1;
    m_fwdPwrUnit.clear();
    m_refPwrIdx = -1;
    m_refPwrUnit.clear();
    m_swrIdx = -1;
    m_micPeakIdx = -1;
    m_micLevelIdx = -1;
    m_compLevelIdx = -1;
    m_hwAlcIdx = -1;
    m_swAlcIdxByTxSource.clear();
    m_swAlcIdxBySlice.clear();
    m_alcGainIdxByTxSource.clear();
    m_alcGainIdxBySlice.clear();
    for (int i = 0; i < kTxStageMeterCount; ++i) {
        m_txStageIdxByTxSource[i].clear();
        m_txStageIdxBySlice[i].clear();
    }
    m_paTempIdx = -1;
    m_paCurrentIdx = -1;
    m_hasPaTempValue = false;
    m_hasPaCurrentValue = false;
    m_scMicIdxByTxSource.clear();
    m_scMicIdxBySlice.clear();
    m_scFilt1IdxByTxSource.clear();
    m_scFilt1IdxBySlice.clear();
    m_scFilt2IdxByTxSource.clear();
    m_scFilt2IdxBySlice.clear();
    m_hasScMicValue = false;
    m_hasScFilt1Value = false;
    m_hasScFilt2Value = false;
    m_supplyIdx = -1;
    m_hasSupplyVoltsValue = false;
    m_ampFwdPwrIdx = -1;
    m_ampSwrIdx = -1;
    m_ampDrvIdx = -1;
    m_ampTempIdx = -1;
    m_ampIdIdx = -1;
    m_tgxlFwdIdx = -1;
    m_tgxlSwrIdx = -1;
    m_tgxlHandle = 0;
    m_ampHandle = 0;
    m_tgxlFwdPwr = 0.0f;
    m_tgxlSwr = 1.0f;
    m_lastTgxlFwdPowerUpdateMs = 0;
    m_lastTgxlSwrUpdateMs = 0;
    m_fwdPower = {};
    m_fwdPowerInstant = 0.0f;
    m_reflectedPower = 0.0f;
    m_swr = 1.0f;
    m_lastTxMeterUpdateMs = 0;
    m_lastTxMeterReceivedNs = 0;
    m_lastFwdPowerUpdateMs = 0;
    m_lastReflectedPowerUpdateMs = 0;
    m_lastSwrUpdateMs = 0;
    m_micPeak = -50.0f;
    clearCompressionState();
    m_micLevel = -50.0f;
    m_compLevel = 0.0f;
    m_hwAlc = 0.0f;
    m_swAlc = kAlcGaugeFloorDbfs;
    m_nativeAlcIndex = -1;
    // No signal here: clear() is the disconnect path and every consumer is
    // rebuilt or reset behind it, which is why none of its neighbours emit.
    clearAlcGainState();
    clearTxStageState();
    m_paTemp = 0.0f;
    m_paCurrent = 0.0f;
    m_supplyVolts = 0.0f;
    m_ampFwdPwr = 0.0f;
    m_ampSwr = 1.0f;
    m_ampDrv = 0.0f;
    m_hasAmpDrvValue = false;
    m_hasAmpPwrValue = false;
    m_ampTemp = 0.0f;
    m_hasAmpTempValue = false;
    m_ampDrainCurrent = 0.0f;
    m_hasAmpDrainCurrentValue = false;
    emit metersCleared();
}

void MeterModel::setCompressionMaximumDb(float maximum)
{
    if (!std::isfinite(maximum) || maximum <= 0.0f || maximum == m_compressionMaximumDb) {
        return;
    }
    m_compressionMaximumDb = maximum;
    m_compPeak = compressionValueForGauge(m_compPeakLevel, maximum);
    emit micMetersChanged(m_micLevel, m_compLevel, m_micPeak, m_compPeak);
}

void MeterModel::setActiveTxSlice(int sliceIndex)
{
    if (m_activeTxSlice == sliceIndex)
        return;

    m_activeTxSlice = sliceIndex;
    // The stored filter levels describe the PREVIOUS slice's chain; drop
    // them so a comparison cannot straddle a slice change (#4649).
    m_hasScMicValue = false;
    m_hasScFilt1Value = false;
    m_hasScFilt2Value = false;
    clearCompressionState();
    m_swAlc = kAlcGaugeFloorDbfs;
    m_nativeAlcIndex = -1;
    // The gain describes the transmitter that was active, so it does not
    // survive the change any more than the ALC level or the compression does.
    const bool alcGainCleared = clearAlcGainState();
    const unsigned txStagesCleared = clearTxStageState();
    logCompressionSummary("active-slice-change", true);
    emit micMetersChanged(m_micLevel, m_compLevel, m_micPeak, m_compPeak);
    emit swAlcChanged(m_swAlc);
    if (alcGainCleared) {
        emit alcGainChanged(m_alcGainDb);
    }
    emitTxStageCleared(txStagesCleared);
    emit alcValueChanged(alcValue(), alcUnit());
}

const char* MeterModel::txStageMeterName(TxStageMeter which)
{
    switch (which) {
    case TxStageMeter::EqPeak:      return "EQPEAK";
    case TxStageMeter::LevelerGain: return "LEVELERGAIN";
    case TxStageMeter::CfcGain:     return "CFCGAIN";
    }
    return "";
}

bool MeterModel::hasTxStageMeter(TxStageMeter which) const
{
    const auto i = static_cast<std::size_t>(which);
    return !m_txStageIdxByTxSource[i].isEmpty() || !m_txStageIdxBySlice[i].isEmpty();
}

int MeterModel::txStageIndexForActiveTxSlice(TxStageMeter which) const
{
    // allowSingleImplicit, as for ALCGAIN: a one-modulator backend (the HL2)
    // declares these without an explicit TX-waveform source index.
    const auto i = static_cast<std::size_t>(which);
    return resolveTxWaveformIndex(m_txStageIdxByTxSource[i], m_txStageIdxBySlice[i], true);
}

unsigned MeterModel::clearTxStageState()
{
    unsigned cleared = 0;
    for (int i = 0; i < kTxStageMeterCount; ++i) {
        if (m_txStageHasValue[i]) {
            cleared |= 1u << i;
        }
        m_txStageHasValue[i] = false;
        m_txStageValue[i] = 0.0f;
    }
    return cleared;
}

void MeterModel::emitTxStageCleared(unsigned which)
{
    for (int i = 0; i < kTxStageMeterCount; ++i) {
        if ((which >> i) & 1u) {
            emit txStageMeterChanged(i, 0.0f);
        }
    }
}

bool MeterModel::clearAlcGainState()
{
    if (m_alcGainDb == 0.0f && !m_hasAlcGainValue) {
        return false;
    }
    m_alcGainDb = 0.0f;
    m_hasAlcGainValue = false;
    return true;
}

float MeterModel::alcValue() const
{
    const int index = swAlcIndexForActiveTxSlice();
    if (index >= 0 && index == m_nativeAlcIndex) {
        return value(index);
    }
    return alcUnit() == QLatin1String("Percent") ? 0.0f : kAlcGaugeFloorDbfs;
}

QString MeterModel::alcUnit() const
{
    const MeterDef* def = meterDef(swAlcIndexForActiveTxSlice());
    return def ? def->unit : QString{};
}

qint64 MeterModel::alcUpdatedAtMs() const
{
    const int index = swAlcIndexForActiveTxSlice();
    return index >= 0 && index == m_nativeAlcIndex ? valueUpdatedAtMs(index) : 0;
}

void MeterModel::clearCompressionState()
{
    m_compPeak = 0.0f;
    m_hasCompPeakValue = false;
    m_compPeakLevel = 0.0f;
    m_hasCompPeakLevel = false;
    m_compPeakUpdatedMs = 0;
    m_lastCompressionSummaryLogMs = 0;
    m_lastCompressionSummaryReason.clear();
}

float MeterModel::convertAlcToGaugeDbfs(float raw, const QString& unit)
{
    if (unit.compare(QLatin1String("dBFS"), Qt::CaseInsensitive) == 0
        || unit.isEmpty()) {
        return raw;   // already the gauge's own unit, or a backend from before this field
    }
    if (unit.compare(QLatin1String("Percent"), Qt::CaseInsensitive) == 0) {
        const float frac = qBound(0.0f, raw / 100.0f, 1.0f);
        return kAlcGaugeFloorDbfs * (1.0f - frac);
    }
    return raw;
}

qint64 MeterModel::newestValueAgeMs() const
{
    qint64 newest = 0;
    for (qint64 received : m_valueReceivedNs) { newest = std::max(newest, received); }
    return newest > 0 ? (receiveMonotonicNs() - newest) / 1'000'000 : -1;
}

bool MeterModel::isTxWaveformMeter(const MeterDef& def) const
{
    return def.source.startsWith("TX");
}

bool MeterModel::hasExplicitTxWaveformSourceIndex(const MeterDef& def) const
{
    return isTxWaveformMeter(def) && def.sourceIndex >= kMinTxWaveformSourceIndex;
}

void MeterModel::registerTxWaveformMeter(const MeterDef& def, bool redefinition,
                                        QMap<int, int>& byTxSource,
                                        QMap<int, int>& bySlice)
{
    // Updating units/description is not a new ownership declaration. In
    // particular, an isolated re-announcement must not inherit another
    // slice's most recent SLC block. Identity changes are removed first.
    if (redefinition) {
        return;
    }

    // FlexLib attaches only SLC meters to Slice.Meters. The observed
    // FLEX-8400M fw 4.2.18 TX- sources are 0 for A and 9 for B, so use the
    // preceding SLC block when available. Do not also register a source
    // fallback: that could volunteer a known B meter after A's is removed.
    if (m_manifestSliceContext >= 0) {
        bySlice[m_manifestSliceContext] = def.index;
    } else if (hasExplicitTxWaveformSourceIndex(def)) {
        byTxSource[def.sourceIndex] = def.index;
    } else {
        bySlice[implicitTxWaveformSliceIndex()] = def.index;
    }
}

int MeterModel::implicitTxWaveformSliceIndex() const
{
    if (m_manifestSliceContext >= 0)
        return m_manifestSliceContext;
    return 0;
}

void MeterModel::recomputeSourceIndexMins()
{
    m_minSliceSourceIndex = -1;
    m_minTxWaveformSourceIndex = -1;

    for (auto it = m_defs.constBegin(); it != m_defs.constEnd(); ++it) {
        const MeterDef& def = *it;
        if (def.source == "SLC") {
            if (m_minSliceSourceIndex < 0 || def.sourceIndex < m_minSliceSourceIndex)
                m_minSliceSourceIndex = def.sourceIndex;
        } else if (hasExplicitTxWaveformSourceIndex(def)) {
            if (m_minTxWaveformSourceIndex < 0 || def.sourceIndex < m_minTxWaveformSourceIndex)
                m_minTxWaveformSourceIndex = def.sourceIndex;
        }
    }
}

int MeterModel::txWaveformBase() const
{
    if (m_minTxWaveformSourceIndex < 0)
        return -1;
    if (m_minSliceSourceIndex >= 0)
        return m_minTxWaveformSourceIndex - m_minSliceSourceIndex;
    return m_minTxWaveformSourceIndex;
}

int MeterModel::activeTxWaveformSourceIndex() const
{
    if (m_activeTxSlice < 0)
        return -1;

    const int base = txWaveformBase();
    if (base < 0)
        return -1;

    return base + m_activeTxSlice;
}

int MeterModel::compPeakIndexForActiveTxSlice() const
{
    return resolveTxWaveformIndex(m_compPeakIdxByTxSource, m_compPeakIdxBySlice, true);
}

int MeterModel::swAlcIndexForActiveTxSlice() const
{
    return resolveTxWaveformIndex(m_swAlcIdxByTxSource, m_swAlcIdxBySlice, true);
}

int MeterModel::alcGainIndexForActiveTxSlice() const
{
    // allowSingleImplicit, matching ALC and COMPPEAK rather than the filter
    // taps: a one-modulator backend (the HL2 is one) declares this meter
    // without an explicit TX-waveform source index, and it follows TX between
    // receivers (#4609). The taps decline the fallback because THEY are only
    // meaningful as a matched pair; a gain is a single reading.
    return resolveTxWaveformIndex(m_alcGainIdxByTxSource, m_alcGainIdxBySlice, true);
}

void MeterModel::logCompressionMeterMap(const MeterDef& def) const
{
    if (!lcMeters().isDebugEnabled())
        return;

    const int base = txWaveformBase();
    const int knownSlice = m_compPeakIdxBySlice.key(def.index, -1);
    const int slice = knownSlice >= 0 ? knownSlice
        : (base >= 0 ? def.sourceIndex - base : -1);
    qCDebug(lcMeters) << "MeterModel: compression meter map"
                      << "name" << def.name
                      << "id" << def.index
                      << "txSource" << def.sourceIndex
                      << "txBase" << base
                      << "slice" << slice
                      << "explicitTxSource" << hasExplicitTxWaveformSourceIndex(def)
                      << "description" << def.description;
}

void MeterModel::logCompressionSummary(const char* reason, bool force)
{
    if (!lcMeters().isDebugEnabled())
        return;

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const QString reasonText = QString::fromLatin1(reason ? reason : "");
    const bool reasonChanged = reasonText != m_lastCompressionSummaryReason;
    if (!force && !reasonChanged && now - m_lastCompressionSummaryLogMs < kCompressionSummaryLogIntervalMs)
        return;

    m_lastCompressionSummaryLogMs = now;
    m_lastCompressionSummaryReason = reasonText;

    qCDebug(lcMeters) << "MeterModel: compression summary"
                      << "reason" << reasonText
                      << "activeSlice" << m_activeTxSlice
                      << "txBase" << txWaveformBase()
                      << "txSource" << activeTxWaveformSourceIndex()
                      << "usingImplicitSliceMap"
                      << (!m_compPeakIdxByTxSource.contains(activeTxWaveformSourceIndex())
                          && m_compPeakIdxBySlice.contains(m_activeTxSlice))
                      << "compPeakId" << compPeakIndexForActiveTxSlice()
                      << "compPeakDb" << m_compPeakLevel
                      << "hasCompPeak" << m_hasCompPeakLevel
                      << "displayDb" << m_compPeak
                      << "available" << m_hasCompPeakValue;
}

bool MeterModel::swrSampleLive(qint64 swrMaxAgeMs) const
{
    // See the declaration for the contract. Order matters: the SWR sample's
    // own age is always required — a stale ratio is not a measurement no
    // matter what power is doing (#4533, the 16-minute-old reading).
    const qint64 swrAge = valueAgeMs(m_swrIdx);
    const bool swrFresh = m_lastSwrUpdateMs > 0 && swrAge >= 0
        && swrAge <= swrMaxAgeMs;
    if (!swrFresh)
        return false;
    if (isRelativePowerUnit(m_fwdPwrUnit)) {
        const qint64 relativeAge = valueAgeMs(m_fwdPwrIdx);
        return relativeAge >= 0 && relativeAge <= kDirectionalMeterFreshnessMs
            && m_values.value(m_fwdPwrIdx, 0.0f) > 0.0f;
    }
    // Backend never published forward power (HL2): SWR self-gates upstream.
    if (m_lastFwdPowerUpdateMs == 0)
        return true;
    // Backend does publish power: a fresh ratio with no qualifying power
    // behind it is two noise samples divided (#4533's saturated 255.99).
    const qint64 powerAge = valueAgeMs(m_fwdPwrIdx);
    return powerAge >= 0 && powerAge <= kDirectionalMeterFreshnessMs
        && m_fwdPowerInstant > kMinForwardWattsForSwr;
}

std::optional<float> MeterModel::swrIfLive() const
{
    return swrSampleLive(kTxMeterStaleMs) ? std::optional<float>(m_swr)
                                               : std::nullopt;
}

std::optional<float> MeterModel::relativeLevelForSlice(int sliceIndex) const
{
    if (sliceIndex < 0) { return std::nullopt; }
    const int index = findMeter(QStringLiteral("SLC"), QStringLiteral("LEVEL"), sliceIndex);
    const MeterDef* def = meterDef(index);
    if (!def || !def->unavailableReason.isEmpty() || def->unit != QStringLiteral("dBFS")
        || !vitalIsFresh(true, valueAgeMs(index))) { return std::nullopt; }
    return m_values.value(index);
}

std::optional<float> MeterModel::sLevelForSlice(int sliceIndex) const
{
    const auto it = m_sLevelIdxBySlice.constFind(sliceIndex);
    if (it == m_sLevelIdxBySlice.constEnd()) {
        return std::nullopt;      // this receiver declares no LEVEL meter
    }
    const int index = it.value();
    if (m_defs.value(index).unit != QStringLiteral("dBm")) { return std::nullopt; }
    // Declared is not fed, and fed is not current: m_sLevelIdxBySlice is populated
    // by the definition, so the index alone would publish a default no packet set.
    // vitalIsFresh is the same window `get radio` uses for PATEMP (#5516); at the
    // ~100 Hz SLC:LEVEL rate it only bites when the stream stops. The literal true
    // is safe because valueAgeMs() returns -1 for a never-fed meter. (#5499)
    if (!vitalIsFresh(true, valueAgeMs(index))) {
        return std::nullopt;
    }
    return m_values.value(index, 0.0f);
}

std::optional<float> MeterModel::sLevelIfLive() const
{
    // One receiver, one answer. See the header: with two LEVEL meters declared
    // there is no single "the" S-level, and resolving it by recency would
    // reintroduce #155 through the back door.
    if (m_sLevelIdxBySlice.size() != 1) {
        return std::nullopt;
    }
    return sLevelForSlice(m_sLevelIdxBySlice.constBegin().key());
}

std::optional<float> MeterModel::fwdPowerIfLive() const
{
    if (m_fwdPwrIdx < 0 || m_lastFwdPowerUpdateMs <= 0) {
        return std::nullopt;      // undeclared, or declared and never fed
    }
    const qint64 age = valueAgeMs(m_fwdPwrIdx);
    if (age < 0 || age > kTxMeterStaleMs) {
        return std::nullopt;
    }
    return fwdPower();
}

bool MeterModel::hasRecentTxMeters(qint64 maxAgeMs) const
{
    if (m_lastTxMeterUpdateMs <= 0 || maxAgeMs < 0)
        return false;

    const qint64 age = m_lastTxMeterReceivedNs > 0
        ? (receiveMonotonicNs() - m_lastTxMeterReceivedNs) / 1'000'000 : -1;
    return age >= 0 && age <= maxAgeMs;
}

bool MeterModel::hasRecentReflectedPower(qint64 maxAgeMs) const
{
    if (m_refPwrIdx < 0 || m_lastReflectedPowerUpdateMs <= 0 || maxAgeMs < 0) {
        return false;
    }

    const qint64 age = valueAgeMs(m_refPwrIdx);
    return age >= 0 && age <= maxAgeMs;
}

void MeterModel::setLastTxMeterUpdateMsForTest(qint64 ms)
{
    m_lastTxMeterUpdateMs = ms;
    m_lastTxMeterReceivedNs = ms > 0
        ? receiveMonotonicNs() - (QDateTime::currentMSecsSinceEpoch() - ms) * 1'000'000 : 0;
}

void MeterModel::setLastSwrUpdateMsForTest(qint64 ms)
{
    m_lastSwrUpdateMs = ms;
    m_valueUpdatedMs[m_swrIdx] = ms;
    m_valueReceivedNs[m_swrIdx] = ms > 0
        ? receiveMonotonicNs() - (QDateTime::currentMSecsSinceEpoch() - ms) * 1'000'000 : 0;
}

void MeterModel::ForwardPowerResponse::update(float watts, qint64 receiptNs)
{
    if (watts <= kNoCarrierWatts) {
        *this = {};
        return;
    }

    // Antenna Health needs continuity across the activity threshold. Advance
    // its trend once per FWDPWR sample, independent of SWR-only updates.
    trend = forwardPowerStep(trend, watts);
    const qint64 previousNs = lastReceiptNs;
    lastReceiptNs = receiptNs;
    if (display < kFwdPowerSeedFloorWatts) {
        display = watts;
        previousIntervalFast = false;
        return;
    }
    if (previousNs <= 0 || receiptNs <= previousNs) {
        display = forwardPowerStep(display, watts);
        return;
    }

    // An established fast stream tolerates one long gap. Slow pollers such
    // as Icom (200 ms) pass through immediately, even without GUI smoothing.
    const qint64 gapNs = receiptNs - previousNs;
    const bool slow = gapNs >= kFwdPowerSlowGapNs;
    const bool bypass = slow && !previousIntervalFast;
    previousIntervalFast = !slow;
    if (bypass) {
        display = watts;
        return;
    }
    const double dtSec = std::clamp(static_cast<double>(gapNs) * 1e-9,
                                    kFwdPowerMinDtSec, kFwdPowerMaxDtSec);
    const double tauSec = watts > display ? fwdPowerAttackTauSec() : fwdPowerDecayTauSec();
    const float alpha = static_cast<float>(1.0 - std::exp(-dtSec / tauSec));
    display = alpha * watts + (1.0f - alpha) * display;
}

void MeterModel::updateValuesWithReceiptForTest(const QVector<quint16>& ids,
                                                const QVector<float>& vals,
                                                ReceiveReceipt receipt)
{
    applyValues(ids, vals, receipt);
}

void MeterModel::updateReceivedValues(const ReceiveMeterBatch& batch)
{
    if (!batch.current() || batch.receipt.monotonicNs <= 0 || batch.receipt.utcMs <= 0
        || batch.receipt.monotonicNs > receiveMonotonicNs()) { return; }
    QVector<quint16> ids;
    QVector<float> values;
    QVector<ReceiveDataLease> definitions;
    for (const ReceiveMeterSample& sample : batch.samples) {
        if (sample.definition && sample.definition->current() && std::isfinite(sample.value)) {
            ids.append(sample.id);
            values.append(sample.value);
            definitions.append(sample.definition);
        }
    }
    applyValues(ids, values, batch.receipt, batch.lease, definitions);
}

void MeterModel::updateValues(const QVector<quint16>& ids, const QVector<qint16>& vals)
{
    applyValues(ids, vals);
}

std::optional<MeterModel::DirectionalPowerSample> MeterModel::directionalPowerSample() const
{
    if ((m_directionalPowerSession && !m_directionalPowerSession->current())
        || (m_directionalForwardDefinition && !m_directionalForwardDefinition->current())
        || (m_directionalReflectedDefinition && !m_directionalReflectedDefinition->current())) {
        return {};
    }
    return m_directionalPowerSample;
}

template<typename Value>
void MeterModel::applyValues(const QVector<quint16>& ids, const QVector<Value>& vals,
                            ReceiveReceipt receipt, ReceiveDataLease session,
                            const QVector<ReceiveDataLease>& definitions)
{
    const int n = qMin(ids.size(), vals.size());
    const qint64 packetUpdatedMs = receipt.utcMs;
    const QPointer<MeterModel> owner(this);
    const quint64 definitionRevision = m_definitionRevision;
    const auto current = [&] {
        return owner && (!session || session->current())
            && owner->m_definitionRevision == definitionRevision;
    };
    if (!current()) { return; }
    const int activeCompPeakIdx = compPeakIndexForActiveTxSlice();
    const int activeSwAlcIdx = swAlcIndexForActiveTxSlice();
    const int activeAlcGainIdx = alcGainIndexForActiveTxSlice();
    std::array<int, kTxStageMeterCount> activeTxStageIdx{};
    for (int i = 0; i < kTxStageMeterCount; ++i) {
        activeTxStageIdx[i] = txStageIndexForActiveTxSlice(static_cast<TxStageMeter>(i));
    }
    unsigned txStageChanged = 0;
    // Resolved once per packet, same shape as activeCompPeakIdx: these must
    // track the ACTIVE TX slice, not whichever block was defined last.
    const int activeScMicIdx   = scMicIndexForActiveTxSlice();
    const int activeScFilt1Idx = scFilt1IndexForActiveTxSlice();
    const int activeScFilt2Idx = scFilt2IndexForActiveTxSlice();
    // sLevelChanged is emitted per-slice inline in the loop below
    bool txChanged = false;
    bool directionalChanged = false;
    bool fwdInstantChanged = false;
    int forwardSamples = 0;
    int reflectedSamples = 0;
    ReceiveDataLease forwardDefinition;
    ReceiveDataLease reflectedDefinition;
    bool micChanged = false;
    bool hwAlcChangedFlag = false;
    bool swAlcChangedFlag = false;
    bool alcGainChangedFlag = false;
    bool txFilterLevelsChangedFlag = false;
    bool hwChanged = false;
    bool ampChanged = false;
    bool tgxlChanged = false;
    bool ampIdUpdated = false;
    bool ampTempUpdated = false;

    for (int i = 0; i < n; ++i) {
        const int idx = static_cast<int>(ids[i]);
        auto it = m_defs.constFind(idx);
        if (it == m_defs.constEnd()) continue;

        if (!current()) { return; }
        if (!definitions.empty() && !definitions[i]->current()) { continue; }
        if (receipt.monotonicNs < m_valueReceivedNs.value(idx, 0)) { continue; }
        const MeterDef definition = *it;
        float v;
        if constexpr (std::is_same_v<Value, qint16>) {
            v = convertRaw(definition, vals[i]);
        } else {
            v = vals[i];
        }
        m_values[idx] = v;
        m_valueUpdatedMs[idx] = packetUpdatedMs;
        m_valueReceivedNs[idx] = receipt.monotonicNs;

        // Check if this meter is a per-slice LEVEL meter
        bool isSliceLevel = false;
        for (auto sit = m_sLevelIdxBySlice.constBegin(); sit != m_sLevelIdxBySlice.constEnd(); ++sit) {
            if (sit.value() == idx) {
                if (definition.unit == QStringLiteral("dBm")) {
                    emit sLevelChanged(sit.key(), v);
                    if (!current()) { return; }
                }
                isSliceLevel = true;
                break;
            }
        }
        // Check if this meter is a per-slice ESC meter
        if (!isSliceLevel) {
            for (auto sit = m_escLevelIdxBySlice.constBegin(); sit != m_escLevelIdxBySlice.constEnd(); ++sit) {
                if (sit.value() == idx) {
                    emit escLevelChanged(sit.key(), v);
                    if (!current()) { return; }
                    isSliceLevel = true;
                    break;
                }
            }
        }
        if (isSliceLevel) {
            // no-op, already emitted
        } else if (idx == m_fwdPwrIdx) {
            m_directionalPowerSample.reset();
            ++forwardSamples;
            if (!definitions.empty()) { forwardDefinition = definitions[i]; }
            m_lastTxMeterUpdateMs = packetUpdatedMs;
            m_lastTxMeterReceivedNs = receipt.monotonicNs;
            // HONOUR THE DECLARED UNIT. This used to convert unconditionally
            // from dBm, which is right for a Flex or an HL2 and wrong for any
            // backend that publishes watts directly — an IC-705 reporting 5 W
            // arrived as 10^(5/10)/1000 = 0.003 W and the gauge never moved.
            //
            // dBm remains the default for a backend that declares nothing,
            // because that is what every backend predating this field meant.
            if (const std::optional<float> watts = directionalPowerWatts(m_fwdPwrUnit, v)) {
                m_lastFwdPowerUpdateMs = m_lastTxMeterUpdateMs;
                m_fwdPowerInstant = *watts;
                m_fwdPower.update(*watts, receipt.monotonicNs);
                fwdInstantChanged = true;
            }
            directionalChanged = true;
            txChanged = true;
        } else if (idx == m_refPwrIdx) {
            m_directionalPowerSample.reset();
            ++reflectedSamples;
            if (!definitions.empty()) { reflectedDefinition = definitions[i]; }
            m_lastTxMeterUpdateMs = packetUpdatedMs;
            m_lastTxMeterReceivedNs = receipt.monotonicNs;
            // REFPWR is an independent directional-coupler reading: keep it in watts and
            // honour the declared unit, as FWDPWR does. MeterSurfaces.h advertises this
            // consumer as accepting Watts, so `liveness` reports unit agreement on it.
            if (const std::optional<float> watts = directionalPowerWatts(m_refPwrUnit, v)) {
                m_lastReflectedPowerUpdateMs = m_lastTxMeterUpdateMs;
                m_reflectedPower = *watts;
                directionalChanged = true;
            }
        } else if (idx == m_swrIdx) {
            m_lastTxMeterUpdateMs = packetUpdatedMs;
            m_lastTxMeterReceivedNs = receipt.monotonicNs;
            m_lastSwrUpdateMs = m_lastTxMeterUpdateMs;
            m_swr = v;
            txChanged = true;
            directionalChanged = true;
        } else if (idx == m_micPeakIdx) {
            m_micPeak = v;
            micChanged = true;
        } else if (idx == activeCompPeakIdx) {
            m_compPeakLevel = v;
            m_hasCompPeakLevel = true;
            m_compPeakUpdatedMs = packetUpdatedMs;
            m_compPeak = compressionValueForGauge(v, m_compressionMaximumDb);
            m_hasCompPeakValue = true;
            logCompressionSummary("ok");
            micChanged = true;
        } else if (idx == m_micLevelIdx) {
            m_micLevel = v;
            micChanged = true;
        } else if (idx == m_compLevelIdx) {
            m_compLevel = v;
            micChanged = true;
        } else if (idx == m_hwAlcIdx) {
            m_hwAlc = v;
            hwAlcChangedFlag = true;
        } else if (idx == activeSwAlcIdx) {
            // Native presentation follows the same active waveform route as
            // legacy TCI ALC; a percent mapping is not physical dBFS.
            m_nativeAlcIndex = idx;
            m_swAlc = convertAlcToGaugeDbfs(v, definition.unit);
            swAlcChangedFlag = true;
        } else if (activeAlcGainIdx >= 0 && idx == activeAlcGainIdx) {
            // Straight through. The unit is dB by declaration and there is no
            // second unit to reconcile it with — see alcGainDb().
            m_alcGainDb = v;
            m_hasAlcGainValue = true;
            alcGainChangedFlag = true;
        } else if (const auto stage = std::find(activeTxStageIdx.cbegin(), activeTxStageIdx.cend(), idx);
                   idx >= 0 && stage != activeTxStageIdx.cend()) {
            // Straight through, dB or dBFS as declared (Hl2Backend::defineMeters).
            const auto i = static_cast<std::size_t>(stage - activeTxStageIdx.cbegin());
            m_txStageValue[i] = v;
            m_txStageHasValue[i] = true;
            txStageChanged |= 1u << i;
        } else if (activeScMicIdx >= 0 && idx == activeScMicIdx) {
            m_scMic = v;
            m_hasScMicValue = true;
        } else if (activeScFilt1Idx >= 0 && idx == activeScFilt1Idx) {
            m_scFilt1 = v;
            m_hasScFilt1Value = true;
        } else if (activeScFilt2Idx >= 0 && idx == activeScFilt2Idx) {
            m_scFilt2 = v;
            m_hasScFilt2Value = true;
            // Publish on the SLOWER tap only. SC_FILT_1 runs at 20 fps and
            // SC_FILT_2 at 10, so emitting on either would hand the consumer
            // one fresh value and a partner up to 100 ms old -- and at
            // key-down SC_FILT_1 rises first while SC_FILT_2 is still at the
            // floor, which is exactly the shape a loss detector misreads.
            // Emitting here bounds the partner's age at ~one SC_FILT_1
            // period (~50 ms) instead.
            txFilterLevelsChangedFlag = true;
        } else if (idx == m_paTempIdx) {
            m_paTemp = v;
            m_hasPaTempValue = true;
            hwChanged = true;
        } else if (idx == m_paCurrentIdx) {
            m_paCurrent = v;
            m_hasPaCurrentValue = true;
            emit paCurrentChanged(m_paCurrent);
            if (!current()) { return; }
        } else if (idx == m_supplyIdx) {
            m_supplyVolts = v;  // "+13.8A" = supply voltage at point A (before fuse)
            m_hasSupplyVoltsValue = true;   // a SAMPLE, not just a definition
            hwChanged = true;
        } else if (idx == m_tgxlFwdIdx) {
            m_tgxlFwdPwr = std::pow(10.0f, v / 10.0f) / 1000.0f;
            m_lastTgxlFwdPowerUpdateMs = packetUpdatedMs;
            tgxlChanged = true;
        } else if (idx == m_tgxlSwrIdx) {
            float rho = std::pow(10.0f, -v / 20.0f);
            m_tgxlSwr = v >= 60.0f ? 1.0f
                : (rho < 0.999f) ? (1.0f + rho) / (1.0f - rho) : 99.9f;
            m_lastTgxlSwrUpdateMs = packetUpdatedMs;
            tgxlChanged = true;
        } else if (idx == m_ampFwdPwrIdx) {
            m_ampFwdPwr = std::pow(10.0f, v / 10.0f) / 1000.0f;  // dBm → watts
            m_hasAmpPwrValue = true;
            ampChanged = true;
        } else if (idx == m_ampSwrIdx) {
            float rho = std::pow(10.0f, -v / 20.0f);
            m_ampSwr = (rho < 0.999f) ? (1.0f + rho) / (1.0f - rho) : 99.9f;
            m_hasAmpPwrValue = true;
            ampChanged = true;
        } else if (idx == m_ampDrvIdx) {
            m_ampDrv = std::pow(10.0f, v / 10.0f) / 1000.0f;  // dBm → watts
            m_hasAmpDrvValue = true;
            ampChanged = true;
        } else if (idx == m_ampTempIdx) {
            m_ampTemp = v;
            m_hasAmpTempValue = true;
            ampChanged = true;
            ampTempUpdated = true;
        } else if (idx == m_ampIdIdx) {
            m_ampDrainCurrent = v;
            m_hasAmpDrainCurrentValue = true;
            ampIdUpdated = true;
        }

        emit meterUpdated(idx, v);
        if (!current()) { return; }
    }

    // SWR is derived from FWDPWR/REFPWR, so a stale reading is not a measurement;
    // on a radio with SWR but no FWDPWR it would sit at 255.99 (#4533). Gated here,
    // at the single point both signals read it.
    // Gate on SWR's own age (swrSampleLive), not on forward power or
    // hasRecentTxMeters(): HL2 publishes SWR without FWDPWR by design (its forward
    // counts are uncalibrated; the ratio survives). HealthApplet separately
    // qualifies on power where power exists (#4243).
    // The two emits stay co-emitted and in this order; #4243 depends on
    // directionalPowerMetersChanged landing in the same cycle as txMetersChanged.
    const bool swrValid =
        m_swrIdx >= 0
        && swrSampleLive(kDirectionalMeterFreshnessMs);
    // 0.0f is a PLACEHOLDER carried alongside swrValid=false, never a value:
    // RadioSwrValidityFilter reads <1.0 as the radio's over-range sentinel and
    // other consumers clamp it to 1.0, so an unaccompanied 0.0f means opposite
    // things on different surfaces (#4536 review, blocker 2).
    const float publishedSwr = swrValid ? m_swr : 0.0f;

    if (forwardSamples || reflectedSamples) {
        m_directionalPowerSample.reset();
        m_directionalPowerSession.reset();
        m_directionalForwardDefinition.reset();
        m_directionalReflectedDefinition.reset();
        const auto unitKnown = [](const QString& unit) {
            return unit == QStringLiteral("dBm")
                || unit.compare(QLatin1String("Watts"), Qt::CaseInsensitive) == 0
                || unit.compare(QLatin1String("W"), Qt::CaseInsensitive) == 0;
        };
        if (forwardSamples == 1 && reflectedSamples == 1 && receipt.monotonicNs > 0
            && unitKnown(m_fwdPwrUnit) && unitKnown(m_refPwrUnit)
            && m_defs.value(m_fwdPwrIdx).source == m_defs.value(m_refPwrIdx).source) {
            m_directionalPowerSample = DirectionalPowerSample{m_fwdPowerInstant, m_reflectedPower, receipt};
            m_directionalPowerSession = session;
            m_directionalForwardDefinition = forwardDefinition;
            m_directionalReflectedDefinition = reflectedDefinition;
        }
    }

    // sLevelChanged is now emitted per-slice inline above
    if (txChanged) {
        emit txMetersChanged(fwdPower(), publishedSwr, swrValid);
        if (!current()) { return; }
    }
    if (directionalChanged) {
        const bool reflectedPowerMeasured = m_refPwrIdx >= 0
            && m_lastReflectedPowerUpdateMs > 0
            && valueAgeMs(m_refPwrIdx) >= 0
            && valueAgeMs(m_refPwrIdx) <= kDirectionalMeterFreshnessMs;
        emit directionalPowerMetersChanged(m_fwdPowerInstant,
                                           m_reflectedPower,
                                           publishedSwr,
                                           swrValid,
                                           reflectedPowerMeasured);
        if (!current()) { return; }
    }
    // Separate signal carries the raw pre-smoothed sample so consumers
    // can compute PEP peak-hold without re-tracking the smoothing
    // ballistics. (#2561)
    if (fwdInstantChanged) {
        emit txPeakChanged(m_fwdPowerInstant);
        if (!current()) { return; }
    }
    if (micChanged) {
        emit micMetersChanged(m_micLevel, m_compLevel, m_micPeak, m_compPeak);
        if (!current()) { return; }
    }
    if (hwAlcChangedFlag) {
        emit this->hwAlcChanged(m_hwAlc);
        if (!current()) { return; }
    }
    if (swAlcChangedFlag) {
        emit this->swAlcChanged(m_swAlc);
        if (!current()) { return; }
        emit alcValueChanged(alcValue(), alcUnit());
        if (!current()) { return; }
    }
    if (alcGainChangedFlag) {
        emit this->alcGainChanged(m_alcGainDb);
        if (!current()) { return; }
    }
    for (int i = 0; i < kTxStageMeterCount; ++i) {
        if ((txStageChanged >> i) & 1u) {
            emit this->txStageMeterChanged(i, m_txStageValue[static_cast<std::size_t>(i)]);
            if (!current()) { return; }
        }
    }
    if (txFilterLevelsChangedFlag) {
        emit txFilterLevelsChanged(m_scFilt1, m_scFilt2);
        if (!current()) { return; }
    }
    if (hwChanged) {
        emit hwTelemetryChanged(m_paTemp, m_supplyVolts);
        if (!current()) { return; }
    }
    if (ampChanged) {
        emit ampMetersChanged(m_ampFwdPwr, m_ampSwr, m_ampTemp,
                              m_hasAmpDrvValue ? m_ampDrv : 0.0f,
                              m_hasAmpDrvValue);
        if (!current()) { return; }
    }
    if (tgxlChanged) {
        emit tgxlMetersChanged(m_tgxlFwdPwr, m_tgxlSwr);
        if (!current()) { return; }
    }
    if (ampIdUpdated || ampTempUpdated) {
        emit ampVitalsChanged(m_ampDrainCurrent, m_hasAmpDrainCurrentValue, ampIdUpdated,
                              m_ampTemp, m_hasAmpTempValue, ampTempUpdated);
        if (!current()) { return; }
    }
}

int MeterModel::resolveTxWaveformIndex(const QMap<int, int>& byTxSource,
                                     const QMap<int, int>& bySlice,
                                     bool allowSingleImplicit) const
{
    if (bySlice.contains(m_activeTxSlice)) {
        return bySlice.value(m_activeTxSlice);
    }
    const int txSource = activeTxWaveformSourceIndex();
    if (txSource >= 0 && byTxSource.contains(txSource)) {
        return byTxSource.value(txSource);
    }
    // A single implicit modulator follows TX between receivers (#4609).
    // Registration is exclusive, so map size counts distinct meter indices.
    // Keep explicit per-waveform ownership strict even with only one meter;
    // one observed entry does not prove another slice uses that transmitter.
    if (allowSingleImplicit && byTxSource.isEmpty() && bySlice.size() == 1) {
        const int index = bySlice.constBegin().value();
        const MeterDef* def = meterDef(index);
        if (def && !hasExplicitTxWaveformSourceIndex(*def)) {
            return index;
        }
    }
    return -1;
}

int MeterModel::scMicIndexForActiveTxSlice() const
{
    // Filter diagnostics require an associated pair for the active slice.
    // Unlike ALC/COMPPEAK, do not assemble one from singleton fallbacks that
    // could belong to different chains. A one-modulator backend can declare
    // the taps for its active slice if it supports this diagnostic.
    return resolveTxWaveformIndex(m_scMicIdxByTxSource, m_scMicIdxBySlice,
                                  false);
}

int MeterModel::scFilt1IndexForActiveTxSlice() const
{
    return resolveTxWaveformIndex(m_scFilt1IdxByTxSource, m_scFilt1IdxBySlice,
                                  false);
}

int MeterModel::scFilt2IndexForActiveTxSlice() const
{
    return resolveTxWaveformIndex(m_scFilt2IdxByTxSource, m_scFilt2IdxBySlice,
                                  false);
}

qint64 MeterModel::txFilterLevelSkewMs() const
{
    if (!m_hasScFilt1Value || !m_hasScFilt2Value)
        return -1;
    const int i1 = scFilt1IndexForActiveTxSlice();
    const int i2 = scFilt2IndexForActiveTxSlice();
    if (i1 < 0 || i2 < 0)
        return -1;
    const qint64 a = m_valueReceivedNs.value(i1, 0);
    const qint64 b = m_valueReceivedNs.value(i2, 0);
    if (a <= 0 || b <= 0)
        return -1;
    return qAbs(a - b) / 1'000'000;
}

const MeterDef* MeterModel::meterDef(int index) const
{
    auto it = m_defs.constFind(index);
    return (it != m_defs.constEnd()) ? &(*it) : nullptr;
}

int MeterModel::findMeter(const QString& source, const QString& name, int sourceIndex) const
{
    for (auto it = m_defs.constBegin(); it != m_defs.constEnd(); ++it) {
        if (it->source == source && it->name == name) {
            if (sourceIndex < 0 || it->sourceIndex == sourceIndex)
                return it->index;
        }
    }
    return -1;
}

qint64 MeterModel::valueAgeMs(int index) const
{
    const qint64 upd = m_valueReceivedNs.value(index, 0);
    if (upd <= 0 || !m_values.contains(index))
        return -1;
    return (receiveMonotonicNs() - upd) / 1'000'000;
}

float MeterModel::value(int index) const
{
    return m_values.value(index, 0.0f);
}

QJsonArray MeterModel::allMeters() const
{
    QJsonArray meters;
    // One predicate for every surface — see swrSampleLive() (#4536).
    const bool swrFresh = swrSampleLive(kTxMeterStaleMs);
    for (auto it = m_defs.constBegin(); it != m_defs.constEnd(); ++it) {
        const auto valueIt = m_values.constFind(it.key());
        bool hasValue = valueIt != m_values.constEnd();
        // SWR is derived from forward and reflected power, so once the TX
        // meters go stale it is not a measurement any more — it is the last
        // reading from a previous transmit. Reporting it as a live value sends
        // the operator hunting for an antenna fault that isn't there (#4533).
        // Present it the same way FWDPWR/REFPWR already present themselves when
        // the radio isn't sending them: has_value=false, value=null, age=-1.
        // Matches the existing gates in RigctlProtocol (which additionally
        // requires an active transmit) and the Amp/Acom applets, both of which
        // blank SWR without drive.
        if (hasValue && it.key() == m_swrIdx && !swrFresh)
            hasValue = false;
        const qint64 ageMs = hasValue ? valueAgeMs(it.key()) : -1;
        meters.append(meterToJson(*it, hasValue, hasValue ? valueIt.value() : 0.0f, ageMs));
    }
    return meters;
}

QJsonArray MeterModel::metersForSource(const QString& source, int sourceIndex) const
{
    QJsonArray meters;
    // One predicate for every surface — see swrSampleLive() (#4536).
    const bool swrFresh = swrSampleLive(kTxMeterStaleMs);
    for (auto it = m_defs.constBegin(); it != m_defs.constEnd(); ++it) {
        const MeterDef& def = *it;
        if (def.source != source)
            continue;
        if (sourceIndex >= 0 && def.sourceIndex != sourceIndex)
            continue;

        const auto valueIt = m_values.constFind(it.key());
        bool hasValue = valueIt != m_values.constEnd();
        // Same SWR gate as allMeters(). Without it a `tx`-source query answered
        // has_value=true for the identical meter that `all` reports as absent —
        // two views of one model disagreeing about the same reading, which is
        // the disagreement #4533 was filed about rather than a second bug.
        if (hasValue && it.key() == m_swrIdx && !swrFresh)
            hasValue = false;
        const qint64 ageMs = hasValue ? valueAgeMs(it.key()) : -1;
        meters.append(meterToJson(def, hasValue, hasValue ? valueIt.value() : 0.0f, ageMs));
    }
    return meters;
}

} // namespace AetherSDR
