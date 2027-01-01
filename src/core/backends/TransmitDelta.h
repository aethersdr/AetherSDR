#pragma once

#include <optional>

#include <QMetaType>
#include <QString>
#include <QStringList>

namespace AetherSDR {

// The APD correction lifecycle a radio reports (SmartSDR 4.3+ `apd state=`).
enum class ApdLifecycleState { Off, Idle, Training, Active, Hold, Fault };

// Normalized transmit-status delta (aetherd RFC 2.3), present-only like SliceDelta.
// Covers the five Flex transmit status planes (core, interlock, ATU, APD, APD
// sampler); the FlexBackend decode owns the wire translation. ATU status rides as
// its raw token (the model owns the enum). One delta carries one TX antenna's APD
// sampler (txAnt, available, selected) triple.
struct TransmitDelta {
    // ── Core transmit ──
    std::optional<int>     rfPower;          // clamped 0..100
    std::optional<int>     tunePower;        // clamped 0..100
    // The RF power level the radio reports while this client's TUNE carrier
    // runs, for a backend that writes the tune power into the radio's one RF
    // power level for the carrier (Icom). Kept apart from rfPower, which is the
    // setting the radio returns to after TUNE. Clamped 0..100.
    std::optional<int>     tuneCarrierPower;
    std::optional<bool>    tune;
    std::optional<bool>    mox;
    // The radio's own PTT/key input on its own, for a backend that declares
    // RadioCapabilities::radioPttObservation (HL2: EP6 ptt_resp). mox is that
    // ORed with the host key; this lets the model tell the two apart.
    std::optional<bool>    radioPtt;
    std::optional<double>  transmitFreq;     // MHz
    std::optional<int>     maxPowerLevel;    // unclamped
    // The drive ceiling the backend holds (IRadioBackend::setTransmitDriveCeiling)
    // as its own percent and in watts; -1 percent: none held.
    std::optional<int>     driveCeilingPercent;
    std::optional<double>  driveCeilingWatts;
    std::optional<QString> tuneMode;
    std::optional<QString> txSliceMode;
    std::optional<bool>    showTxInWaterfall;
    std::optional<bool>    metInRx;
    std::optional<bool>    pttMicOverride;   // v4.3+ firmware only

    // ── Mic / monitor / processor ──
    std::optional<QString> micSelection;     // uppercased
    std::optional<int>     micLevel;         // 0..100
    std::optional<bool>    micAcc;
    std::optional<bool>    speechProcEnable;
    std::optional<int>     speechProcLevel;  // 0..SpeechProcessorControl::levelMaximum
    // compander / dexp are aliased on the wire: `compander` (or `dexp` when
    // compander is absent) drives BOTH the compander (mic) and dexp (phone)
    // member pairs; likewise compander_level / noise_gate_level.
    std::optional<bool>    compander;
    std::optional<int>     companderLevel;   // 0..100
    std::optional<bool>    dax;
    std::optional<bool>    sbMonitor;
    std::optional<int>     monGainSb;        // 0..100

    // ── VOX / phone ──
    std::optional<bool>    voxEnable;
    std::optional<int>     voxLevel;         // 0..100
    std::optional<int>     voxDelay;         // 0..100
    std::optional<bool>    micBoost;
    std::optional<bool>    micBias;
    std::optional<bool>    syncCwx;
    std::optional<int>     amCarrierLevel;   // 0..100
    std::optional<int>     txFilterLow;      // 0..10000 Hz
    std::optional<int>     txFilterHigh;     // 0..10000 Hz

    // ── CW ──
    std::optional<int>     cwSpeed;          // 5..100
    std::optional<int>     cwPitch;          // 100..6000
    std::optional<bool>    cwBreakIn;
    std::optional<int>     cwDelay;          // 0..2000
    std::optional<bool>    cwSidetone;
    std::optional<bool>    cwIambic;
    std::optional<int>     cwIambicMode;     // 0..1
    std::optional<bool>    cwSwapPaddles;
    std::optional<bool>    cwlEnabled;
    std::optional<int>     monGainCw;        // 0..100
    std::optional<int>     monPanCw;         // 0..100

    // ── Interlock (unclamped ints; no model emit) ──
    std::optional<int>     accTxDelay;
    std::optional<int>     tx1Delay;
    std::optional<int>     tx2Delay;
    std::optional<int>     tx3Delay;
    std::optional<int>     txDelay;
    std::optional<int>     interlockTimeout;
    std::optional<int>     accTxReqPolarity;
    std::optional<int>     rcaTxReqPolarity;

    // ── ATU ──
    std::optional<QString> atuStatusRaw;     // model parses to ATUStatus
    std::optional<bool>    atuStartRefused;
    std::optional<bool>    atuEnabled;
    std::optional<bool>    memoriesEnabled;
    std::optional<bool>    usingMemory;

    // ── APD (amplifier protection) ──
    std::optional<bool>    apdEnabled;
    std::optional<bool>    apdConfigurable;
    std::optional<bool>    apdEqActive;
    // Bare `equalizer_reset` flag: model clears apdEqActive + emits the reset
    // signal. Engaged (regardless of value) iff the wire carried the flag.
    std::optional<bool>    apdEqualizerReset;
    // Engaged only for a recognized lifecycle token.
    std::optional<ApdLifecycleState> apdLifecycle;
    // The TX antenna, frequency and RF power an equalizer status describes. A
    // status carrying either of the first two is scoped: the model applies it
    // only when it matches the transmit slice.
    std::optional<QString> apdEqAntenna;
    std::optional<double>  apdEqFrequencyMhz;
    std::optional<int>     apdEqRfPower;

    // ── APD sampler (per-TX-antenna; one antenna per delta) ──
    std::optional<QString>     apdSamplerTxAnt;      // the map key (uppercased)
    std::optional<QStringList> apdSamplerAvailable;  // INTERNAL-prepended, uppercased
    std::optional<QString>     apdSamplerSelected;   // uppercased (model applies fallback)
};

}  // namespace AetherSDR

Q_DECLARE_METATYPE(AetherSDR::TransmitDelta)
