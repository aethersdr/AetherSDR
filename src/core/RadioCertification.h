#pragma once

#include "models/MeterModel.h"   // kMinForwardWattsForSwr — the keyed-RF floor
#include "TxCoordinator.h"
#include "core/backends/IRadioBackend.h"
#include "models/TxController.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

namespace AetherSDR {

class RadioModel;
class AudioEngine;
class SliceModel;

// Transmit bring-up instrument: drives the whole TX chain against one radio
// (no simulator, no second receiver) and reports what every stage did.
// A diagnostic, not a certification: no pass/fail, because thresholds for one
// radio are guesses for the next. The sideband stage demodulates our own
// TX rather than reading the panadapter, which shares the transmitter's
// convention and so can't detect an inversion; it is still weaker than
// an unrelated receiver, hence the manual checks at the end of the report.
class RadioCertification {
public:
    // Bring-up order; each phase depends only on earlier ones:
    //   Tune    control plane only — no DSP, no audio, no meters
    //   Rx      demodulation and handedness — audio evidence, still no meters
    //   Tx      keying and modulation — audio evidence where it exists
    //   Meters  the instruments themselves, LAST, against known stimuli
    // Earlier phases must not lean on meters; where they do, the result is
    // marked meterDependent.
    enum class Phase { Tune, Rx, Tx, Meters, All };

    // The rf stimulus range the bridge accepts. The ceiling leaves headroom
    // below full scale so the tone itself cannot clip the modulator.
    static constexpr double kDefaultRfStimulusDbfs = -20.0;
    static constexpr double kMinRfStimulusDbfs = -60.0;
    static constexpr double kMaxRfStimulusDbfs = -3.0;

    struct Options {
        Phase phase = Phase::All;
        double frequencyMhz = 14.200;   // mid-band: both sidebands stay in band
        QString mode = QStringLiteral("USB");
        int settleMs = 2500;            // per keyed measurement
        bool includeAudioProbe = true;  // the demodulated-sideband stage

        // A known off-air carrier for the receive stages. WWV is the default
        // because it is free, always on, on an exactly known frequency, and
        // comes from a source that is not us — which makes it the one external
        // reference available without a second radio.
        double referenceCarrierMhz = 10.000;
        double referenceOffsetHz = 1500.0;   // park the dial this far off it

        // Hard ceiling on RF power for the whole run, as a percentage, or -1 for
        // none. Set from AETHER_AUTOMATION_TX_MAX_POWER by the bridge.
        //
        // The bridge's existing ceiling is applied where a widget setpoint is
        // written, and radiocert keys through its own path — so every keyed stage
        // ran at whatever RF power the operator happened to have set, on the one
        // verb that keys repeatedly and unattended. The ceiling exists precisely
        // so automation cannot do that.
        int maxRfPowerPercent = -1;

        // Level of the 1 kHz tone the rf and meter-scale stages key with, in
        // dBFS. These are the two stages whose verdict needs a derived RF
        // meter (SWR), and a backend may withhold one below its own forward
        // gate: on the Hermes-Lite 2 a -20 dBFS tone at 40 % drive peaked at
        // 113 of the 320 counts it needs. The level is the operator's choice,
        // never raised by this tool, and every other keyed stage keeps -20
        // because its known answer (a 6.02 dB mic-gain step, the sideband
        // stage's recovery floor) was measured at that level. Bridge: tone=.
        double rfStimulusDbfs = kDefaultRfStimulusDbfs;

        // A steady carrier for stage-squelch-scale, or 0 for referenceCarrierMhz.
        // Choose one below S9: above it the IC-7300MK2's gate sits 6-10 dB off
        // its own measured line, and Flex's scale happens to land near both.
        double squelchCarrierMhz = 0.0;

        // Whether the operator's Auto SQL is engaged on the slice under test;
        // nullopt when it cannot be observed. Auto writes the slice on every pan
        // frame, so the squelch stages decline while it is on. Supplied by the
        // caller because the intent lives in the GUI, not in any model.
        std::function<std::optional<bool>()> autoSquelchEngaged;
    };

    RadioCertification(RadioModel* radio, AudioEngine* audio,
                       std::shared_ptr<TxController> controller = {});

    // Called per key request (true = on, false = off or refused) so the caller
    // can police the admitted operation. This is not qualified RF readback.
    // A diagnostic may spend a long time idle between keys: arming once around
    // the whole run would time the diagnostic, not an individual transmission.
    // Key-on notification is after synchronous admission, before any event-loop
    // wait. Previous identity/state let the observer reject an unrelated over.
    using KeyObserver = std::function<void(bool, const TxCoordinator::Operation&, bool)>;
    void setKeyObserver(KeyObserver observer);

    // Runs the whole sequence synchronously, spinning the event loop between
    // steps. Returns the report. Expect this to take tens of seconds and to key
    // the transmitter repeatedly — the caller is responsible for having decided
    // that is allowed.
    QJsonObject run(const Options& options);

private:
    friend class RadioCertificationTestAccess;
    // Repeater duplex that would move every keyed stage off its frequency (#7702).
    struct LingeringDuplex {
        QString direction;        // "up" or "down", as SliceModel holds it
        double txOffsetMhz = 0.0; // the slice's signed TX offset before the run
    };
    // Sets simplex and returns what to restore, or nullopt when nothing moves
    // the keyed stages: simplex already, or duplex that does not apply here.
    static std::optional<LingeringDuplex> clearLingeringDuplex(SliceModel* slice,
                                                               bool duplexMovesTx);
    static void restoreLingeringDuplex(SliceModel* slice, const LingeringDuplex& held);
    // One measurement, recorded whether healthy or not. `concern` names a
    // suspicion when a value falls outside previously observed behaviour (never a
    // verdict); `reference` carries an optional short label. `meterDependent`
    // marks a conclusion drawn from meterSnapshot(), which the Meters phase has
    // not yet validated when TX stages run.
    void record(const QString& id, const QString& title,
                const QJsonObject& measured, const QString& observation,
                const QString& concern = QString(),
                const QString& reference = QString(),
                bool meterDependent = false);

    // ---- control-plane stages (no DSP, no meters) ----
    void stageModeMap();
    void stagePassbandTuning(const Options& o);
    void stageSquelchModeConsistency(const Options& o);
    void stageModeContractAudit();
    void stageTuning(const Options& o);
    QString interruption() const;
    void setDiagnosticPower(int percent);
    SliceModel* diagnosticSlice() const;
    bool setDiagnosticFrequency(double mhz);
    bool setDiagnosticMode(const QString& mode);
    bool waitForProbe(const QPointer<SliceModel>& slice,
                      const std::function<bool()>& reported);
    enum class ModeProbe { Select, Rewrite, MeasurePassband, MeasureSquelch };
    struct ModeConfirmation {
        bool mode = false;
        bool passband = false;
    };
    ModeConfirmation probeMode(const QString& mode, ModeProbe probe = ModeProbe::Select);
    bool probeFilter(int low, int high);
    void restoreDiagnosticSlice();

    // ---- meter stages, LAST ----
    void stageMeterInventory();
    void stageMeterScale(const Options& o);
    // A non-empty micSkipReason skips the keyed mic-gain half; the RF gain probe still runs.
    void stageControlEffect(const Options& o, const QString& micSkipReason = {});

    // ---- what the operator reads off a control: non-keying, before the above ----
    //
    // A scaled control's readout, an interlocked button and the SQL line are
    // instruments too, and each can disagree with the radio while unit tests pass.
    void stageControlDomain(const Options& o);
    void stageFrontEndInterlock();
    void stageSquelchScale(const Options& o);

    // ---- receive stages ----
    //
    // These run FIRST when both phases are selected, and not by accident: the
    // wire's handedness is one fact that transmit and receive both consume, and
    // transmit cannot be reasoned about until it is settled.
    void stageConsumerAgreement(const Options& o);
    void stageZeroShift(const Options& o);
    void stageRxSidebands(const Options& o);
    void stagePassbandAfterModeChange(const Options& o);

    // ---- transmit stages, in the order the signal travels ----
    void stagePreconditions();
    void stageControlPlane(const Options& o);
    void stageDspLiveness(const Options& o);
    void stageRf(const Options& o);
    void stageSideband(const Options& o);
    void stageCarrierSuppression(const Options& o);
    void stageLifecycle(const Options& o);

    // Key through TransmitModel (the MOX button's path), not
    // RadioModel::setTransmit (the bridge's), which differ.
    // Returns whether the radio reached the requested state: runPttPreflight can
    // refuse keying (band limits, interlocks) and requestPttOn returns void.
    bool keyViaOperatorPath(bool on);
    bool keyedNow() const;
    void restoreRfPower(const RadioControlSession& session, int probePower, int originalPower);

    // The backend's own SWR gate as its health snapshot publishes it right now
    // (#7063): the forward counts it requires, how many windows of the current
    // over cleared it, and the current window peak. -1 for each key the
    // backend does not publish, which is NOT a cleared gate.
    struct SwrGateReading {
        int gateCounts = -1;
        int clearsThisOver = -1;
        int peakCounts = -1;
    };
    SwrGateReading readSwrGate() const;
    using SwrPublication = IRadioBackend::HealthSnapshot::SwrPublication;
    void beginSwrObservation();
    std::optional<SwrPublication> currentSwrPublication() const;
    QPointer<IRadioBackend> m_swrBackend;
    std::optional<SwrPublication> m_swrBaseline;
    bool m_keyedSwrReceived = false;
    QObject m_swrObserver;
    QMetaObject::Connection m_swrConnection;

    // What the rf stage concludes about SWR from one keyed window. Separate so
    // the decision is testable without a transmitter. `result` is one of
    // "reading", "gate-not-reached", "gate-withheld", "no-reading".
    struct SwrAtKey {
        QString result;
        QString concern;
    };
    static SwrAtKey classifySwrAtKey(bool haveSwr, const SwrGateReading& gate,
                                     int drivePercent, double toneDbfs);

    // Arms the automation audio capture. False, with the engine's reason in
    // *why, when it refused: a refused capture records nothing, so a stage
    // that carried on would report silence as a measurement (#7083).
    bool armCapture(int durationMs, const QStringList& points, QString* why);
    static QString captureUnavailableConcern(const QString& why);

    // What meter-scale concludes from one keyed snapshot. A reading counts only
    // if the key was confirmed and the meter is fresh; otherwise its value is
    // null, never the leftover (#7084). Separate so it is testable unkeyed.
    struct MeterScaleReading {
        QJsonValue micPeakDbfs;
        QJsonValue swr;
        QString swrNote;
        QStringList problems;
    };
    static MeterScaleReading judgeMeterScale(bool keyedOk, const QJsonObject& keyed,
                                             double toneDbfs);

    // Drive used for the sideband probe only. Enough to measure, low enough
    // that the receiver listening to its own transmitter is not driven into
    // clipping — at full power it saturates and the measurement is worthless.
    static constexpr int kSidebandProbePowerPercent = 5;

    // A demodulated tone at or below this is "not recovered". Measured on the
    // HL2: a recovered 1 kHz probe sits near -35 dB and an unrecovered one in
    // the -70s, so the gap is wide and the threshold is not a fine judgement.
    static constexpr double kRecoveredFloorDb = -55.0;

    // Half-width of the search around the expected off-air reference tone. Wide
    // enough for a few ppm of dial error at HF, narrow enough not to collect a
    // neighbouring signal.
    static constexpr double kReferenceSearchSpanHz = 25.0;

    void spin(int ms);
    QJsonObject meterSnapshot() const;

    // What the operator's gauge shows: the typed MeterModel accessors applets
    // bind to, each behind its consumer's liveness gate. meterSnapshot() instead
    // measures the seam by meter index. Don't mix them: raw MeterModel::swr()
    // reads 1.0 when unfed.
    QJsonObject renderedSnapshot() const;

    // Record forward power seen INSIDE a keyed window. Called from every stage
    // that keys, because "did this radio actually radiate" is a precondition of
    // every transmit-meter verdict and cannot be answered from the meter whose
    // silence is being judged.
    void observeKeyedRf();

    // Was a transmission ever CONFIRMED to have produced RF during this run?
    //
    // Judged on observed forward power, never on requested drive. A drive floor
    // would catch the slider-at-zero case that exposed this and nothing else:
    // an interlock, a band limit or a PA that never enabled are all silent at
    // any slider setting, and all produce the identical "meter never fed".
    bool keyedRfConfirmed() const;

    // The floor forward power must clear for a keyed window to count as RF.
    //
    // Deliberately MeterModel's own SWR-qualifying floor rather than a number
    // chosen here. The finding this precondition exists to suppress is "TX:SWR
    // defined but never fed", and SWR is fed exactly when forward power clears
    // that floor — so any other constant would make the precondition answer a
    // slightly different question from the gate it is reasoning about. Zero
    // drive on the HL2 reads 0.001 W; a real key at 50 % read 2.0 W.
    static constexpr double kKeyedRfFloorWatts = MeterModel::kMinForwardWattsForSwr;

    // QPointer, not raw: run() holds these across nested event loops for minutes
    // at a time. If the session tears down mid-run — a disconnect, an app quit —
    // raw pointers would have the remaining stages resume against freed objects.
    // Every stage already opens with a null check, so this costs nothing.
    QPointer<RadioModel> m_radio;
    QPointer<AudioEngine> m_audio;
    const std::shared_ptr<TxController> m_txController;
    TxController::Input m_keyInput;
    KeyObserver m_onKey;
    int m_keyRefusals = 0;   // keys the radio refused; reported, never ignored
    int m_modeSettleMs = 250; // overridden to a short budget in socket-free tests
    QJsonArray m_stages;

    struct SliceRunState;
    SliceRunState* m_sliceRun = nullptr;
    // True once anything keyed the transmitter during the tune stages.
    bool keyedDuringReceiveStage() const;
    static constexpr int kOperatorOverWaitMs = 10000;
    static constexpr int kOverEndedMs = 1000;
    bool digitalVoiceHeldElsewhere(const QString& mode) const;

    // ---- keyed-RF evidence, accumulated across every stage that keys ----
    //
    // Negative means "never sampled": no keyed window found a fresh forward
    // power reading, which is a DIFFERENT state from one that read zero and
    // must not collapse into it.
    double m_keyedFwdWattsMax = -1.0;
    int m_keyedRfSamples = 0;        // fresh forward-power reads inside a key
    int m_keyedWindows = 0;          // keyed windows that reached a measurement

    // The BACKEND's own gate on a derived meter, and the highest raw reading
    // seen against it (#7063). The keyed-RF precondition above answers "did
    // this run radiate" with MeterModel's consumer floor, which is a different
    // and much lower threshold than a producer may apply before it publishes a
    // derived value at all — on the Hermes-Lite 2, 1.1 mW against 320 counts
    // (~74 mW). Between the two, a run radiates, the precondition passes, and
    // a correctly suppressed meter is reported as DEFINED BUT NEVER FED with
    // no mention of the gate that silenced it.
    //
    // Negative means "the backend declares no such gate", which is NOT the
    // same as a gate that was cleared, and must not collapse into it.
    int m_swrGateCounts = -1;        // declared by the backend; -1 = none declared
    // How many of the backend's publish windows cleared that gate while keyed,
    // judged by the backend on the value it gates. THIS is what the verdict
    // turns on, because it is exact in both directions. -1 = not declared.
    int m_swrGateClears = -1;
    // Highest window peak seen while keyed, for the REPORT ONLY — it says how
    // far below a gate a run sat. It is NOT the quantity the gate is applied
    // to, so no verdict may be derived from it (#7063).
    int m_keyedFwdCountsMax = -1;
    // Highest RF drive observed while keyed, 0..100. Shapes the REMEDY only:
    // "raise drive" cannot be the advice at full drive. -1 = never sampled.
    int m_keyedDrivePercentMax = -1;
    bool m_fwdPowerMeterDefined = false;
    // Why the keyed meter checks were skipped; empty when they ran. The
    // inventory names it instead of advising a re-run with more drive.
    QString m_keyedSkipReason;

    // The consumer-side reading taken while the radio was actually keyed.
    // stageMeterInventory runs after stageControlEffect has unkeyed and settled
    // 700 ms, so sampling there is sampling the one moment a transmit-only
    // quantity is guaranteed absent.
    QJsonObject m_renderedWhileKeyed;
};

}  // namespace AetherSDR
