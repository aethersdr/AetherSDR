#pragma once

#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QVector>

#include <optional>

namespace AetherSDR {

class SliceModel;

// Headless engine that calibrates a slice's AGC-T against the noise floor (see
// docs/agc-t-calibration-design.md). AGC slow/med/fast: AGC-T is agc_threshold;
// find the knee where post-AGC audio RMS just begins to drop. AGC off: AGC-T is
// agc_off_level; solve for a target noise level. The 0-100 value has no
// radio-exposed dBm mapping (fw v4.2.18), so calibration is empirical, writing
// only through SliceModel setters. Auto (timer-stepped) and manual (user-moved)
// modes build the same curve for the same detector.
class AgcTCalibrator : public QObject {
    Q_OBJECT

public:
    enum class Strategy {
        Knee,        // AGC on  -> find the elbow in audio-RMS vs threshold
        TargetLevel  // AGC off -> solve for a target audio-noise level
    };

    struct Point {
        int   value;   // AGC-T value 0..100
        float rmsDb;   // post-AGC audio RMS, in dB (20*log10(rms))
    };

    static constexpr int kSweepStep = 4;  // of the auto sweep, coarse

    explicit AgcTCalibrator(QObject* parent = nullptr);

    void setSlice(SliceModel* slice);
    SliceModel* slice() const;

    // Comfortable audio-noise target for the AGC-off solve, in dB (negative).
    void  setTargetLevelDb(float db) { m_targetDb = db; }
    float targetLevelDb() const { return m_targetDb; }

    // Per-step settle time for the auto sweep (radio AGC needs time to react).
    void setSettleMs(int ms) { m_settleMs = ms; }

    // Forget the averaged audio level. The caller switched audio sources
    // (PC Audio is post-volume, TCI is pre-AF-gain DAX), so the average must
    // restart from the new source's first level rather than blend the two.
    void resetLevel();

    bool             isRunning() const { return m_running; }
    bool             isAuto() const { return m_auto; }
    Strategy         strategy() const;
    QVector<Point>   curve() const { return m_curve; }
    int              recommendedValue() const { return m_recommended; }
    bool             hasRecommendation() const { return m_recommended >= 0; }
    int              originalValue() const { return m_originalValue; }
    // The value a running auto sweep applied last.
    int              sweepValue() const { return m_sweepValue; }

public slots:
    // Live inputs.
    void onAudioLevel(float rms);            // AudioEngine::levelChanged (0..1 linear)
    void onSLevel(int sliceIndex, float dbm);// MeterModel::sLevelChanged (passband S+N)
    void setNoiseFloorDb(float dbm);         // measured RF noise floor (pan)
    void onValueChanged(int value);          // slice AGC-T value changed (manual record)

    // Control.
    void startAutoSweep();
    void stop();                  // abort: restore original value, finished(false)
    void applyRecommendation();   // keep recommended value, finished(true)
    void clear();                 // drop curve + recommendation (not running)

signals:
    void started(AgcTCalibrator::Strategy strategy, int originalValue);
    void progress(int currentValue, int percent);
    void pointAdded(int value, float rmsDb);
    void recommendation(int value, bool isKnee);
    void quietSpotStatus(bool quiet, float marginDb); // S-meter vs noise floor
    void finished(bool applied);
    // The auto sweep stopped and restored the original value because no audio
    // level arrived while a step settled (PC Audio off: nothing to measure).
    // Emitted after finished(false).
    void noAudio();
    // The auto sweep ran to its end and restored the original value: the noise
    // level hardly moved with AGC-T, so there is no knee. After finished(false).
    void noKnee();
    // A manual AGC-T move settled with no audio level since the move, so no
    // point was recorded. Nothing stopped: the operator can move it again.
    void manualNoAudio();

private:
    int   currentValue() const;          // read the active knob from the slice
    void  applyValue(int value);         // set the active knob on the slice
    bool  useOffLevel() const;           // true when AGC mode == "off"
    void  onSweepStep();                 // auto-sweep timer tick
    void  onManualSettle();              // manual record timer tick
    void  recordPoint(int value);        // append (value, currentRms) to curve
    void  finishSweep();                 // compute recommendation after a sweep
    void  recompute();                   // recompute recommendation from curve
    float currentRmsDb() const;
    void  evaluateQuietSpot();

    // QPointer so slice removal / disconnect mid-calibration doesn't dangle.
    // All call sites null-check before use.
    QPointer<SliceModel> m_slice;
    quint64 m_sliceGeneration{0};
    bool canWrite() const;
    void cancelWithoutRestore();

    bool   m_running{false};
    bool   m_auto{false};
    int    m_originalValue{-1};
    std::optional<bool> m_sweptOffLevel;  // while a sweep runs
    int    m_recommended{-1};

    QVector<Point> m_curve;
    bool   m_curveSwept{false};  // by a sweep, even if points were added by hand

    // Audio RMS smoothing (fed from the audio thread via a queued signal).
    float  m_rmsEma{0.0f};
    bool   m_haveRms{false};
    // Levels received, and the count when the sweep last applied a value: a
    // step that settles with no new level would record a stale reading.
    // m_levelCountAtManual serves the same guard for the manual slider path.
    quint64 m_levelCount{0};
    quint64 m_levelCountAtApply{0};
    quint64 m_levelCountAtManual{0};
    static constexpr float kRmsAlpha = 0.30f;
    static constexpr float kRmsFloor = 1.0e-6f; // avoid log10(0)

    // Quiet-spot guard.
    float  m_sLevelDbm{-200.0f};
    float  m_noiseFloorDbm{-200.0f};
    bool   m_haveSLevel{false};
    bool   m_haveFloor{false};
    static constexpr float kQuietMarginDb = 6.0f;

    // Auto sweep.
    QTimer m_stepTimer;
    int    m_sweepValue{100};
    bool   m_sweepUp{false};             // AGC off: 0 -> target; AGC on: 100 -> 0
    // What a sweep's curve needs to have a knee.
    static constexpr float kLeastRiseDb = 6.0f;
    static constexpr float kLeastBendDb = 1.0f;
    int    m_settleMs{280};

    // Manual record (settle after the user moves the slider).
    QTimer m_manualTimer;
    int    m_pendingManualValue{-1};
    // The value the calibrator itself last wrote outside a sweep (Stop's
    // restore, Apply). Its echo comes back through onValueChanged as if the
    // operator had moved the slider; that settle must not raise the manual
    // no-audio notice over the stop or apply message.
    int    m_ownWriteValue{-1};
    bool   m_pendingIsOwnEcho{false};

    // AGC-off comfortable-noise target (dB). Tunable; sensible default.
    float  m_targetDb{-28.0f};
};

} // namespace AetherSDR
