#pragma once

#include "core/ReceiveData.h"

#include <QObject>
#include <QMap>
#include <QJsonArray>
#include <QString>

#include <array>
#include <optional>

// MeterDef moved to the core backend layer (aetherd RFC 2.3 / #4070) so the
// vendor-neutral IRadioBackend can carry it on meterDefined() without a
// model dependency. Re-exported here for the model's existing users.
#include "core/backends/MeterDef.h"

namespace AetherSDR {

// Central meter value store. Meters are defined via TCP status (parsed by
// RadioModel); values stream as VITA-49 PCC 0x8002: N pairs of (uint16 id,
// int16 raw). Scaling per FlexLib Meter.cs UpdateValue: dBm/dB/dBFS/SWR raw/128,
// Volts/Amps raw/256 (firmware >= 1.11; 1024 before), degF/degC raw/64, else raw.
class MeterModel : public QObject {
    Q_OBJECT

public:
    explicit MeterModel(QObject* parent = nullptr);

    // Set the TGXL amplifier handle so AMP meters can be routed correctly
    // (TGXL FWD/RL → TunerApplet, PGXL FWD/RL → AmpApplet)
    void setTgxlHandle(quint32 handle);
    // Set the power amplifier's handle. Once known, an AMP meter reaches the
    // amplifier only when its source index matches it, as FlexLib's
    // Radio.FindMetersByAmplifier matches; 0 means not yet known, and any AMP
    // meter that is not the tuner's goes to the amplifier.
    void setAmpHandle(quint32 handle);

    // Register or update a meter definition from a TCP status message.
    void defineMeter(const MeterDef& def);

    // Remove a meter by index.
    void removeMeter(int index);

    // Clear all meter definitions and cached values on disconnect/reconnect.
    void clear();

    // Track which radio slice currently owns TX. Compression TX-chain
    // COMPPEAK meters are repeated per slice, so MeterModel must resolve
    // indexes against this slice instead of using last-match-wins globals.
    void setActiveTxSlice(int sliceIndex);

    // Process a batch of raw meter values from a VITA-49 packet.
    // ids[i] is the meter index, vals[i] is the raw int16 value.
    void updateValues(const QVector<quint16>& ids, const QVector<qint16>& vals);
    void updateReceivedValues(const ReceiveMeterBatch& batch);

    // Set one meter from an ALREADY-CONVERTED value, addressed by source+name.
    //
    // Backends that decode their own telemetry supply physical values directly.
    // Both entry points share the derived-value/signal path, but converted
    // values must not round-trip through Flex's int16 wire representation:
    // native Watts have no fractional wire scale and would lose sub-watt RF.
    // Returns false for an undefined meter or a non-finite input.
    bool updateValueByName(const QString& source, const QString& name,
                           float converted, int sourceIndex = -1);

    // Split a backend's "SOURCE:NAME" meter id into source, name and sourceIndex:
    // trailing digits on the source token are the sourceIndex ("SLC1:LEVEL" is
    // source "SLC", index 1). No trailing digit yields -1 (findMeter() match-any).
    // Returns false if there is no colon or either half is empty.
    // Constraint on backends: a source token must not end in a digit unless that
    // digit is the index, or it is silently rewritten and its updates never match
    // a definition. Put the index in MeterDef::sourceIndex, never in the name.
    static bool splitMeterId(const QString& meterId, QString* source,
                             QString* name, int* sourceIndex);

    // Lookup a meter definition by index.
    const MeterDef* meterDef(int index) const;

    // Find the meter index for a given source+name (e.g. "SLC", "LEVEL").
    int findMeter(const QString& source, const QString& name, int sourceIndex = -1) const;

    // How long ago this meter's value last changed, in ms; -1 if never.
    //
    // MeterModel keeps LAST-KNOWN values — it does not clear them when a reading
    // stops arriving — so a caller asking "is there forward power right now"
    // gets the answer from whenever power last flowed. allMeters() has always
    // exposed this as age_ms; this makes it available in C++ for the same
    // reason.
    qint64 valueAgeMs(int index) const;
    // Last accepted sample timestamp, including unchanged values; zero if unfed.
    qint64 valueUpdatedAtMs(int index) const { return m_valueUpdatedMs.value(index, 0); }
    // Age of the FRESHEST value across every meter, or -1 when none has ever
    // been fed. Proof that the metering path as a whole is still answering,
    // which no single meter can give: a TX meter is legitimately silent while
    // receiving, so its staleness proves nothing about the link.
    qint64 newestValueAgeMs() const;
    // Every meter index the radio has defined. Lets a caller walk the join in
    // the producer->consumer direction as well as the reverse, which is how a
    // meter that is published and rendered nowhere becomes visible.
    QList<int> definedIndices() const { return m_defs.keys(); }
    // Bounded traversal for telemetry consumers; never copies the full map.
    QList<int> firstDefinedIndices(int limit, std::optional<int> after = {}) const;
    qsizetype definitionCount() const { return m_defs.size(); }

    // Current converted value for a meter index. Returns 0 if unknown.
    float value(int index) const;

    // Snapshot helpers for diagnostics and issue reporting.
    QJsonArray allMeters() const;
    QJsonArray metersForSource(const QString& source, int sourceIndex = -1) const;

    // S-meter (slice LEVEL) reading for one slice in dBm; std::nullopt when the
    // slice declares no LEVEL meter, none has been fed, or the last sample is
    // outside the shared vitals window. Per-slice by construction: there is no
    // radio-wide scalar to resolve as "whichever slice updated last" (#5499).
    // sliceIndex is MeterDef::sourceIndex, which every backend keys by slice id
    // (Flex: the manifest's `num`; HL2: the receiver number; Icom: 0), so
    // RigctlProtocol can pass slice->sliceId().
    std::optional<float> sLevelForSlice(int sliceIndex) const;
    // ADC-relative RF only. Never usable as calibrated dBm/S units.
    std::optional<float> relativeLevelForSlice(int sliceIndex) const;

    // The radio-wide S-meter reading — what `get meters` publishes as a scalar
    // — WHEN THERE IS ONE. Exactly one slice declaring a LEVEL meter is the
    // only case in which "the" S-level has a single answer; with two receivers
    // this declines rather than picking one, because picking the most recently
    // updated one is precisely the bug #155 fixed. A client that wants a named
    // receiver reads it out of the per-meter `all` array, which carries a row
    // per slice.
    std::optional<float> sLevelIfLive() const;

    // Display watts follow individual samples on slow streams.
    float fwdPower() const { return m_fwdPower.display; }
    // Stable per-sample trend for activity detection. Qualify SWR on fresh
    // instantaneous watts even while the trend remains above threshold.
    float fwdPowerTrend() const { return m_fwdPower.trend; }
    // Forward power when the forward-power SAMPLE ITSELF is live, std::nullopt
    // when it is not. Judged on its own timestamp rather than on the aggregate
    // TX stamp, and against kTxMeterStaleMs — the same shape, and the same
    // reason, as swrIfLive() (#4536): a radio that keeps streaming SWR but
    // stops streaming FWDPWR must not report minutes-old watts as current.
    // The duration is shared with `get meters`.txMetersFresh; the timestamp
    // is not. Fresh SWR or REFPWR can keep that aggregate flag true while
    // forward power is absent here.
    std::optional<float> fwdPowerIfLive() const;
    float fwdPowerInstant() const { return m_fwdPowerInstant; }
    float reflectedPower() const { return m_reflectedPower; }
    struct DirectionalPowerSample {
        float forwardWatts = 0;
        float reflectedWatts = 0;
        ReceiveReceipt receipt;
    };
    // Both accepted readings must belong to one received batch and this radio's
    // TX meter source. Its source numbers identify sensors, not transmitters.
    // A partial directional update invalidates the pair; polling cannot form one.
    std::optional<DirectionalPowerSample> directionalPowerSample() const;
    float tgxlFwdPower() const { return m_tgxlFwdPwr; }

    // How long after the last TX meter sample a TX-derived reading still counts
    // as live. Matches the window AutomationServer already uses to publish
    // `txMetersFresh` alongside these values, so the flag and the values it
    // describes cannot disagree. (RigctlProtocol uses a tighter 1500 ms and
    // additionally requires an active transmit — a stricter gate, not a
    // conflicting one.)
    static constexpr qint64 kTxMeterStaleMs = 2000;

    // Minimum instantaneous forward power for an SWR ratio to mean anything. No
    // carrier reads 0 dBm = 0.001 W on FWDPWR, where SWR saturates (HL2 held
    // 255.99); this sits just above that floor, 30 dB below 1 W (#4533).
    // Public because `radiocert` uses it to decide whether a keyed stage radiated;
    // use this constant, not a second literal.
    static constexpr float kMinForwardWattsForSwr = 0.0011f;

    // Convenience: SWR.
    // ⚠ May be a stale reading from a previous transmit. Callers that display
    // it must gate on swrIfLive(); `allMeters()` and `metersForSource()`
    // already gate their SWR entry the same way.
    float swr() const { return m_swr; }
    // SWR when the SWR SAMPLE ITSELF is live, std::nullopt when it is not.
    // Judged by SWR's own timestamp, not the aggregate TX stamp: a radio that
    // keeps streaming power but stops streaming SWR must not report a
    // minutes-old ratio as current (#4533; #4536 review). This is the one
    // definition of "no valid SWR" — the signals' swrValid flag, both
    // snapshot arrays and the bridge scalar all derive from the same
    // timestamp and constant.
    std::optional<float> swrIfLive() const;
    // THE one liveness predicate behind swrIfLive(), the signals' swrValid
    // flag and both snapshot arrays. SWR is live when its own sample is
    // within swrMaxAgeMs AND, on a backend that actually publishes forward
    // power, that power is fresh and above the qualifying floor. A backend
    // that has never published FWDPWR (the HL2 — uncalibrated counts, its
    // SWR stream is already power-gated at the source) is judged on the SWR
    // sample alone, by construction rather than by exception.
    bool swrSampleLive(qint64 swrMaxAgeMs) const;
    float tgxlSwr() const { return m_tgxlSwr; }

    // Timestamp of the last TX meter sample (milliseconds since epoch).
    qint64 txMetersUpdatedAtMs() const { return m_lastTxMeterUpdateMs; }
    qint64 fwdPowerUpdatedAtMs() const { return m_lastFwdPowerUpdateMs; }
    qint64 reflectedPowerUpdatedAtMs() const { return m_lastReflectedPowerUpdateMs; }
    qint64 swrUpdatedAtMs() const { return m_lastSwrUpdateMs; }
    qint64 tgxlFwdPowerUpdatedAtMs() const { return m_lastTgxlFwdPowerUpdateMs; }
    qint64 tgxlSwrUpdatedAtMs() const { return m_lastTgxlSwrUpdateMs; }
    bool hasRecentTxMeters(qint64 maxAgeMs) const;
    bool hasRecentReflectedPower(qint64 maxAgeMs) const;

    // Test seam: age the TX-meter timestamp so staleness behaviour can be
    // exercised without sleeping through the real window.
    void setLastTxMeterUpdateMsForTest(qint64 ms);
    // SWR is gated on ITS OWN timestamp (#4536), so staleness tests must age
    // this one; ageing only the aggregate stamp exercises nothing the SWR
    // gate reads.
    void setLastSwrUpdateMsForTest(qint64 ms);
    // Test seam: feed converted meter values with an explicit receipt
    // (including zero monotonicNs for legacy timestamp-less callers).
    void updateValuesWithReceiptForTest(const QVector<quint16>& ids,
                                        const QVector<float>& vals,
                                        ReceiveReceipt receipt);

    // Convenience: mic peak level (dBFS) and radio-provided compression (dB).
    float micPeak()  const { return m_micPeak; }
    // Whether the radio DEFINES a microphone-peak meter at all. Not "is it
    // fresh" — whether it exists. Several radios own their own microphone and
    // publish no mic meter in any form (the IC-705's CI-V set is 15 02/11/12/
    // 13/14/15/16 and contains none), so a mic-level gauge on those is a face
    // that can never move. Hiding it is the honest presentation; lesson 1.8
    // says a dead meter and a real reading of nothing look identical.
    bool hasMicPeakMeter() const { return m_micPeakIdx >= 0; }
    float compPeak() const { return m_compPeak; }
    void setCompressionMaximumDb(float maximum);
    bool hasCompressionMeterValue() const { return m_hasCompPeakValue; }
    // Whether the radio defines these meters at all, for a scale to be offered.
    bool hasCompressionMeter() const
    {
        return !m_compPeakIdxByTxSource.isEmpty() || !m_compPeakIdxBySlice.isEmpty();
    }
    bool hasAlcMeter() const
    {
        return !m_swAlcIdxByTxSource.isEmpty() || !m_swAlcIdxBySlice.isEmpty();
    }

    // Convenience: instantaneous mic level and compression (non-peak).
    float micLevel() const { return m_micLevel; }
    // Whether the radio defines the instantaneous "MIC" meter. A Flex does; an
    // HL2 publishes only TX:MICPEAK (Hl2Backend's meter 6), so micLevel()
    // there never leaves its -50 floor.
    bool hasMicLevelMeter() const { return m_micLevelIdx >= 0; }
    // The value a "transmit level" face shows, given a micMetersChanged pair:
    // the MIC meter where the radio defines one, otherwise its MICPEAK, else
    // the MIC floor.
    float transmitLevelFaceValue(float micLevel, float micPeak) const
    {
        return (!hasMicLevelMeter() && hasMicPeakMeter()) ? micPeak : micLevel;
    }
    float compLevel() const { return m_compLevel; }

    // Convenience: external Hardware ALC RCA jack voltage (dBFS, from TX
    // "HWALC" meter).  Permanently zero unless an external Hardware ALC
    // connection is wired into the radio's HWALC RCA — kept around for
    // SliceTroubleshootingDialog telemetry; not what users normally watch.
    float hwAlc() const { return m_hwAlc; }
    // Legacy normalized ALC for TCI compatibility. Native percent meters are
    // mapped to -20..0 here; this is not a physical dBFS measurement on Icom.
    float swAlc() const { return m_swAlc; }
    // Gain the TX ALC is applying, in dB (0 = unity, negative = reduction). Only
    // the HL2 publishes this meter, and its ALC caps at unity, so it is never
    // positive. A different measurement from swAlc(), which is the post-ALC level
    // and sits near target regardless. Not unit-converted: it arrives in dB.
    float alcGainDb() const { return m_alcGainDb; }
    // Whether a SAMPLE has landed, not merely whether the meter is defined.
    // Load-bearing here in a way it is not for a level: 0 dB is a real and
    // common reading — the ALC holding at unity — so the initialiser and a
    // measurement are the same number, and a gauge keyed on the index alone
    // would render "no gain is being applied" before anything had been said.
    // Same shape, and the same reason, as hasCompressionMeterValue().
    bool hasAlcGainValue() const { return m_hasAlcGainValue; }
    // Whether the radio DEFINES an ALCGAIN meter at all — the companion
    // question to hasAlcGainValue(), and the one a GAUGE has to ask. Same
    // shape and the same reason as hasMicPeakMeter(): no radio in this tree
    // but the HL2 publishes this meter, so on every other family the face
    // could never move, and lesson 1.8 says a dead meter and a real reading
    // of nothing look identical. Not slice-scoped, deliberately — the
    // question is whether this SESSION has the meter, and clear() empties
    // both maps on disconnect so it cannot outlive the radio that answered.
    bool hasAlcGainMeter() const
    {
        return !m_alcGainIdxByTxSource.isEmpty() || !m_alcGainIdxBySlice.isEmpty();
    }

    // A radio's own transmit voice stages, published by the HL2 when its
    // TxProcessing settings switch the stage on (#7524): TX:EQPEAK (dBFS),
    // TX:LEVELERGAIN and TX:CFCGAIN (dB). Routed like ALCGAIN (TX waveform,
    // single implicit allowed), not unit-converted. Same three questions as
    // the ALC gain: is the meter defined, has a sample landed, what is it.
    enum class TxStageMeter { EqPeak = 0, LevelerGain = 1, CfcGain = 2 };
    static constexpr int kTxStageMeterCount = 3;
    static const char* txStageMeterName(TxStageMeter which);
    bool hasTxStageMeter(TxStageMeter which) const;
    bool hasTxStageMeterValue(TxStageMeter which) const
    {
        return m_txStageHasValue[static_cast<std::size_t>(which)];
    }
    float txStageMeterValue(TxStageMeter which) const
    {
        return m_txStageValue[static_cast<std::size_t>(which)];
    }

    // Canonical ALC retains the meter's declared units and accepted sample.
    float alcValue() const;
    QString alcUnit() const;
    qint64 alcUpdatedAtMs() const;

    // Convenience: the TX-filter input/output pair (dBFS, from TX "SC_MIC" and
    // TX "SC_FILT_2").  SC_MIC is where PC/remote audio enters the TX chain;
    // SC_FILT_2 is the level after the second TX filter -- the last stage the
    // operator's low/high cut can silence.  Comparing the two is what makes
    // "the TX filter removed the audio" measurable instead of inferred (#4649).
    float scMic() const { return m_scMic; }
    float scFilt1() const { return m_scFilt1; }
    float scFilt2() const { return m_scFilt2; }
    // Whether a SAMPLE has landed for BOTH FILTER TAPS -- the same distinction
    // hasSupplyVoltage() draws above, and load-bearing for the same reason: the
    // index is set when the meter DEFINITION arrives while the value sits at its
    // 0.0f initialiser until a VALUE packet lands.  0 dBFS is a very loud
    // signal, so a comparison keyed on the index alone would read the
    // initialiser as full-scale transmit audio.
    bool hasTxFilterLevels() const
    { return m_hasScFilt1Value && m_hasScFilt2Value; }
    // Age gap between the two filter taps, ms. They publish at different
    // rates, so a comparison across them is only meaningful while the pair
    // is close in time; -1 when either has never produced a sample.
    qint64 txFilterLevelSkewMs() const;
    // Resolved for the ACTIVE TX slice; -1 when that slice has no such meter.
    int scMicIndexForActiveTxSlice() const;
    int scFilt1IndexForActiveTxSlice() const;
    int scFilt2IndexForActiveTxSlice() const;

    // Convenience: PA heatsink temperature (°C).
    float paTemp() const { return m_paTemp; }
    bool hasPaTemp() const { return m_hasPaTempValue; }
    qint64 swrSampleUpdatedAtMs() const
    { return m_swrIdx >= 0 ? valueUpdatedAtMs(m_swrIdx) : 0; }
    qint64 paTempUpdatedAtMs() const
    { return m_paTempIdx >= 0 ? valueUpdatedAtMs(m_paTempIdx) : 0; }
    qint64 supplyVoltsUpdatedAtMs() const
    { return m_supplyIdx >= 0 ? valueUpdatedAtMs(m_supplyIdx) : 0; }
    // Age of the low-rate vitals, -1 when the meter is undeclared. "Ever fed"
    // is not "current": a radio that reported PA temperature once and stopped
    // would otherwise keep that reading alive forever on every surface that
    // gated on hasPaTemp() alone (#5516).
    qint64 paTempAgeMs() const
    { return m_paTempIdx >= 0 ? valueAgeMs(m_paTempIdx) : -1; }
    qint64 supplyVoltsAgeMs() const
    { return m_supplyIdx >= 0 ? valueAgeMs(m_supplyIdx) : -1; }
    // The freshness window for those vitals, shared by every consumer so they
    // cannot answer differently about one sensor. Matches FRESH_MS in
    // tools/tx_meter_test.py; see AutomationServer's meterObservation().
    static constexpr qint64 kVitalsFreshMs = 1500;
    static bool vitalIsFresh(bool declaredAndFed, qint64 ageMs)
    { return declaredAndFed && ageMs >= 0 && ageMs < kVitalsFreshMs; }
    float paCurrent() const { return m_paCurrent; }
    bool hasPaCurrentMeter() const { return m_paCurrentIdx >= 0; }
    bool hasPaCurrent() const { return m_hasPaCurrentValue; }
    // True once a forward-power or SWR sample has arrived for the amplifier.
    // ampMetersChanged also fires for TEMP and DRV, so a consumer choosing
    // between the relayed meters and the amplifier's own socket must gate on
    // this rather than on the signal alone — otherwise a temperature update
    // reads as a live relay carrying 0 W and locks the socket out (#4805).
    bool hasAmpPower() const { return m_hasAmpPwrValue; }

    // Convenience: supply voltage (Volts, from "+13.8A" meter — measurement point A, before fuse).
    float supplyVolts() const { return m_supplyVolts; }
    // Whether a supply-voltage sample has arrived, not merely been declared.
    // m_supplyIdx is set on definition while m_supplyVolts stays 0.0f until a
    // "+13.8A" value packet, and hwTelemetryChanged also fires on PATEMP ticks, so
    // keying on the index would render a fabricated "0.00 V".
    bool hasSupplyVoltage() const { return m_hasSupplyVoltsValue; }

signals:
    void meterDefinitionChanged(int index);
    void meterRemoved(int index);
    void metersCleared();
    // Emitted when the S-meter value changes (dBm).
    // sliceIndex identifies which slice's LEVEL meter this is.
    void sLevelChanged(int sliceIndex, float dbm);

    // Emitted when the ESC meter value changes (signal strength after ESC, dBm).
    void escLevelChanged(int sliceIndex, float dbm);

    // Emitted when TX meters change. SWR-absent contract (#4536): swrValid=false
    // means no current SWR measurement; the float is 0.0f and must not be
    // interpreted or rendered (not clamped, not the <1.0 over-range sentinel).
    // Staleness is judged on SWR's own stamp (swrUpdatedAtMs()), not FWDPWR's.
    void txMetersChanged(float fwdPower, float swr, bool swrValid);

    // Independent directional-coupler readings for a physical cross-needle
    // display. Forward power is the raw FWDPWR sample so both movements receive
    // one layer of identical GUI ballistics. reflectedPowerMeasured is false
    // when REFPWR is unavailable/stale and the consumer must derive it from SWR.
    // swrValid: see txMetersChanged — same contract, same timestamp.
    void directionalPowerMetersChanged(float forwardPower,
                                       float reflectedPower,
                                       float swr,
                                       bool swrValid,
                                       bool reflectedPowerMeasured);

    // Emitted on every FWDPWR sample with the raw pre-smoothed value (watts).
    // Peak-hold consumers need each peak even when display smoothing is active. (#2561)
    void txPeakChanged(float fwdPowerInstant);

    // Emitted when mic meters change (instantaneous level, compression,
    // and peak values for peak-hold markers).
    void micMetersChanged(float micLevel, float compLevel,
                          float micPeak, float compPeak);

    // Emitted when the external Hardware ALC RCA voltage changes (dBFS).
    void hwAlcChanged(float dbfs);
    // Emitted when the post-software-ALC peak meter changes (dBFS).
    // Retained for normalized consumers such as TCI.
    void swAlcChanged(float dbfs);
    // Emitted when the ALC's applied GAIN changes (dB, 0 = unity), and when it
    // is cleared because the reading no longer describes the active
    // transmitter. See alcGainDb().
    void alcGainChanged(float db);
    // A stage meter's reading changed, or was cleared (hasTxStageMeterValue()
    // false) because it no longer describes the active transmitter. `which`
    // is a TxStageMeter value.
    void txStageMeterChanged(int which, float value);
    void alcValueChanged(float value, const QString& unit);

    // Emitted when either side of the TX-filter pair changes (dBFS in, dBFS out).
    void txFilterLevelsChanged(float scFilt1, float scFilt2);

    // Emitted when hardware telemetry meters change (PA temp, supply voltage).
    void hwTelemetryChanged(float paTemp, float supplyVolts);
    void paCurrentChanged(float amps);

    // Emitted when amplifier meters change. drivePower is the PGXL "DRV" meter
    // (exciter power at the amp input, declared 10..50 dBm), so drive vs fwdPower
    // is the amp's gain. driveValid=false means the amp publishes no DRV meter;
    // the float is then 0.0f and must not be rendered, as with swrValid.
    void ampMetersChanged(float fwdPower, float swr, float temp,
                          float drivePower, bool driveValid);
    void tgxlMetersChanged(float fwdPower, float swr);
    // The PGXL's drain current (amps, "ID") and PA heatsink temperature
    // (degrees Celsius, "TEMP"), relayed by the radio. Each valid flag is false
    // when its meter does not exist or has been withdrawn; the float alongside
    // is 0.0f and MUST NOT be rendered. Each *Updated flag is true only when
    // that reading arrived in the packet that caused the emit, so a consumer
    // stamps freshness per reading; on a withdrawal both are false and the
    // valid flags carry the change.
    void ampVitalsChanged(float drainCurrent, bool drainCurrentValid,
                          bool drainCurrentUpdated,
                          float paHeatsinkTemp, bool paHeatsinkTempValid,
                          bool paHeatsinkTempUpdated);

    // Emitted when any meter value changes (for debug/generic display).
    void meterUpdated(int index, float value);

private:
    float convertRaw(const MeterDef& def, qint16 raw) const;
    template<typename Value>
    void applyValues(const QVector<quint16>& ids, const QVector<Value>& vals,
                     ReceiveReceipt receipt = ReceiveReceipt::now(), ReceiveDataLease session = {},
                     const QVector<ReceiveDataLease>& definitions = {});
    void clearCompressionState();
    void recomputeSourceIndexMins();
    // Re-route existing AMP meter definitions after a handle changes.
    void rescanAmpMeters();
    bool isTgxlMeter(int sourceIndex) const;
    bool isAmpMeter(int sourceIndex) const;
    // Map a radio-side ALC reading onto the dBFS range the gauges are built
    // for. Identity when the backend already declares dBFS.
    // Mirrors the Phone/CW gauge's floor without introducing a gui dependency.
    static constexpr float kAlcGaugeFloorDbfs = -20.0f;
    static float convertAlcToGaugeDbfs(float raw, const QString& unit);
    void registerTxWaveformMeter(const MeterDef& def, bool redefinition,
                                 QMap<int, int>& byTxSource, QMap<int, int>& bySlice);
    int resolveTxWaveformIndex(const QMap<int, int>& byTxSource,
                               const QMap<int, int>& bySlice,
                               bool allowSingleImplicit = false) const;
    bool isTxWaveformMeter(const MeterDef& def) const;
    bool hasExplicitTxWaveformSourceIndex(const MeterDef& def) const;
    int implicitTxWaveformSliceIndex() const;
    int txWaveformBase() const;
    int activeTxWaveformSourceIndex() const;
    int compPeakIndexForActiveTxSlice() const;
    int swAlcIndexForActiveTxSlice() const;
    int alcGainIndexForActiveTxSlice() const;
    // One place that answers "this reading no longer describes the active
    // transmitter", so the three paths that can invalidate it — a slice change,
    // a disconnect and the radio withdrawing the meter — cannot drift apart.
    // Returns whether anything actually changed, so a no-op re-selection does
    // not emit a clear.
    bool clearAlcGainState();
    int txStageIndexForActiveTxSlice(TxStageMeter which) const;
    // Clears every stage reading; returns which were set (bit per meter).
    unsigned clearTxStageState();
    void emitTxStageCleared(unsigned which);
    void logCompressionMeterMap(const MeterDef& def) const;
    void logCompressionSummary(const char* reason, bool force = false);

    quint64 m_definitionRevision = 0; // reentrant definition changes end the current batch
    QMap<int, MeterDef> m_defs;        // meter index → definition
    QMap<int, float>    m_values;      // meter index → last converted value
    QMap<int, qint64>   m_valueReceivedNs; // monotonic receipt time, never delivery time
    qint64 m_lastTxMeterReceivedNs = 0;
    std::optional<DirectionalPowerSample> m_directionalPowerSample;
    ReceiveDataLease m_directionalPowerSession;
    ReceiveDataLease m_directionalForwardDefinition;
    ReceiveDataLease m_directionalReflectedDefinition;
    QMap<int, qint64>   m_valueUpdatedMs; // meter index → epoch ms of last value
                                          // update. Lets consumers reject stale
                                          // reads (e.g. PACURRENT, which the
                                          // radio sends only ~1 s into TX). (#3646)

    // Cached indices for fast lookup of important meters
    QMap<int, int> m_sLevelIdxBySlice;  // sliceIndex → meter index for "SLC"/"LEVEL"
    QMap<int, int> m_escLevelIdxBySlice; // sliceIndex → meter index for "SLC"/"ESC"
    QMap<int, int> m_compPeakIdxByTxSource; // TX waveform sourceIndex → "COMPPEAK" fallback
    QMap<int, int> m_compPeakIdxBySlice;    // preceding SLC manifest block → "COMPPEAK"
    int m_minSliceSourceIndex{-1};
    int m_minTxWaveformSourceIndex{-1};
    int m_manifestSliceContext{-1}; // new definitions only; cleared by removal/non-TX blocks
    int m_activeTxSlice{-1};
    // Unit each directional-power meter was declared with, cached at definition
    // time (ALC resolves its unit from the active definition). Never assume a unit
    // from the meter name: an IC-705 reports FWDPWR in watts and ALC in percent.
    QString m_fwdPwrUnit;
    QString m_refPwrUnit;
    // Only a sample accepted for the current TX selection is presentable.
    int m_nativeAlcIndex{-1};

    int m_fwdPwrIdx{-1};     // "FWDPWR"
    int m_refPwrIdx{-1};     // "REFPWR"
    int m_swrIdx{-1};        // "SWR"
    int m_micPeakIdx{-1};    // "COD-" / "MICPEAK" (hardware mic)
    int m_micLevelIdx{-1};   // "COD-" / "MIC" (hardware mic RX level)
    int m_compLevelIdx{-1};  // "TX" / "COMP" (instantaneous)
    int m_hwAlcIdx{-1};      // "TX" / "HWALC" — external RCA jack voltage
    QMap<int, int> m_swAlcIdxByTxSource; // TX waveform sourceIndex → "ALC" fallback
    QMap<int, int> m_swAlcIdxBySlice;    // preceding SLC manifest block → "ALC"
    // Routed exactly like ALC above, for the same reason: an ALC gain belongs
    // to ONE transmitter, and a single index per meter would be
    // last-definition-wins and silently watch another slice.
    QMap<int, int> m_alcGainIdxByTxSource; // TX waveform sourceIndex → "ALCGAIN"
    QMap<int, int> m_alcGainIdxBySlice;    // preceding SLC manifest block → "ALCGAIN"
    // Per-slice, exactly like COMPPEAK above: a radio can publish one TX
    // waveform meter block PER ACTIVE SLICE. TX- sourceIndex is not a slice-ID
    // contract: models may use distinct values, repeated zero, or mixed 0/9.
    // The preceding SLC block supplies the slice association. A single index
    // per meter would be last-definition-wins and silently watch another slice.
    QMap<int, int> m_scMicIdxByTxSource;    // "TX" / "SC_MIC" sourceIndex fallback
    QMap<int, int> m_scMicIdxBySlice;       // preceding SLC manifest block
    QMap<int, int> m_scFilt1IdxByTxSource;  // "TX" / "SC_FILT_1"
    QMap<int, int> m_scFilt1IdxBySlice;
    QMap<int, int> m_scFilt2IdxByTxSource;  // "TX" / "SC_FILT_2"
    QMap<int, int> m_scFilt2IdxBySlice;
    int m_paTempIdx{-1};     // "RAD" / "PATEMP"
    int m_paCurrentIdx{-1};  // "RAD" / "PACURRENT"
    int m_supplyIdx{-1};     // "RAD" / "+13.8A" (supply voltage, point A = before fuse)
    int m_ampFwdPwrIdx{-1};  // "AMP" / "FWD" (PGXL)
    int m_ampSwrIdx{-1};     // "AMP" / "RL" (PGXL)
    int m_ampDrvIdx{-1};     // "AMP" / "DRV" (PGXL — exciter power at the amp input)
    int m_ampTempIdx{-1};    // "AMP" / "TEMP" (PGXL PA heatsink)
    int m_ampIdIdx{-1};      // "AMP" / "ID" (PGXL drain current)
    int m_tgxlFwdIdx{-1};   // "AMP" / "FWD" (TGXL — matched by handle)
    int m_tgxlSwrIdx{-1};   // "AMP" / "RL" (TGXL — matched by handle)
    quint32 m_tgxlHandle{0}; // TGXL amplifier handle for meter disambiguation
    quint32 m_ampHandle{0};  // power amplifier handle; 0 = not yet known
    float m_tgxlFwdPwr{0.0f};
    float m_tgxlSwr{1.0f};
    qint64 m_lastTgxlFwdPowerUpdateMs{0};
    qint64 m_lastTgxlSwrUpdateMs{0};

    // Cached values
    struct ForwardPowerResponse {
        float display{0.0f};
        float trend{0.0f};
        qint64 lastReceiptNs{0};
        bool previousIntervalFast{false};

        void update(float watts, qint64 receiptNs);
    };
    ForwardPowerResponse m_fwdPower;
    float m_fwdPowerInstant{0.0f};
    float m_reflectedPower{0.0f};
    float m_swr{1.0f};
    qint64 m_lastTxMeterUpdateMs{0};
    qint64 m_lastFwdPowerUpdateMs{0};
    qint64 m_lastReflectedPowerUpdateMs{0};
    qint64 m_lastSwrUpdateMs{0};
    float m_micPeak{-50.0f};
    float m_compressionMaximumDb{25.0f};
    float m_compPeak{0.0f};       // radio-provided compression amount in dB
    bool m_hasCompPeakValue{false};
    float m_compPeakLevel{0.0f};  // last raw converted COMPPEAK sample
    bool m_hasCompPeakLevel{false};
    qint64 m_compPeakUpdatedMs{0};
    qint64 m_lastCompressionSummaryLogMs{0};
    QString m_lastCompressionSummaryReason;
    float m_micLevel{-50.0f};
    float m_compLevel{0.0f};
    float m_hwAlc{0.0f};
    float m_swAlc{kAlcGaugeFloorDbfs};
    // Unity, not a floor: a gain's empty presentation is "nothing is being
    // added or taken away". Which is also a legitimate reading, hence the
    // separate has-a-sample flag — see hasAlcGainValue().
    float m_alcGainDb{0.0f};
    bool m_hasAlcGainValue{false};
    std::array<QMap<int, int>, 3> m_txStageIdxByTxSource;
    std::array<QMap<int, int>, 3> m_txStageIdxBySlice;
    std::array<float, 3> m_txStageValue{};
    std::array<bool, 3> m_txStageHasValue{};
    float m_scMic{0.0f};
    float m_scFilt1{0.0f};
    float m_scFilt2{0.0f};
    // Cleared wherever the matching index is, so a level can never
    // outlive the meter it describes. See hasTxFilterLevels().
    bool m_hasScMicValue{false};
    bool m_hasScFilt1Value{false};
    bool m_hasScFilt2Value{false};
    float m_paTemp{0.0f};
    bool m_hasPaTempValue{false};
    float m_paCurrent{0.0f};
    bool m_hasPaCurrentValue{false};
    float m_supplyVolts{0.0f};
    // Set when a "+13.8A" value packet lands, cleared wherever m_supplyIdx is,
    // so it can never outlive the meter it describes. See hasSupplyVoltage().
    bool m_hasSupplyVoltsValue{false};
    float m_ampFwdPwr{0.0f};
    float m_ampSwr{1.0f};
    float m_ampTemp{0.0f};
    float m_ampDrainCurrent{0.0f};
    float m_ampDrv{0.0f};
    // Set when a FWD or RL value packet lands for the amplifier. ampMetersChanged
    // also fires for TEMP and DRV, and a consumer that arbitrates between the
    // relay and the amplifier's own socket has to know whether a POWER sample
    // actually arrived — otherwise a temperature update reads as a live relay
    // carrying 0 W. See hasAmpPower().
    bool m_hasAmpPwrValue{false};
    // Set when a DRV value packet lands, cleared wherever m_ampDrvIdx is, so a
    // drive reading can never outlive the meter it describes.
    bool m_hasAmpDrvValue{false};
    // Set when an ID or TEMP value packet lands, cleared wherever the meter's
    // index is, so neither reading can outlive the meter it describes.
    bool m_hasAmpDrainCurrentValue{false};
    bool m_hasAmpTempValue{false};
};

} // namespace AetherSDR
