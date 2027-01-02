#pragma once
#include "core/backends/ModelControlRequest.h"

#include <QObject>
#include <QString>
#include <QStringList>
#include <QMap>
#include <QTimer>
#include <QPointer>
#include <array>
#include <functional>
#include <optional>

#include "core/backends/NoiseBlankerKind.h"
#include "core/backends/DspParameter.h"
#include "core/backends/SliceDelta.h"
#include "core/backends/ReceiveCommand.h"

namespace AetherSDR {

struct RxFilterControl;

// A "slice" in SmartSDR terminology is an independent receive channel.
// Each slice has its own frequency, mode, filter, and audio settings.
class SliceModel : public QObject {
    Q_OBJECT

    Q_PROPERTY(int    sliceId    READ sliceId)
    Q_PROPERTY(double frequency  READ frequency  WRITE setFrequency  NOTIFY frequencyChanged)
    Q_PROPERTY(QString mode      READ mode       WRITE setMode       NOTIFY modeChanged)
    Q_PROPERTY(QString chainMode READ chainMode NOTIFY chainModeChanged)
    Q_PROPERTY(int filterLow     READ filterLow  NOTIFY filterChanged)
    Q_PROPERTY(int filterHigh    READ filterHigh NOTIFY filterChanged)
    Q_PROPERTY(bool active       READ isActive   NOTIFY activeChanged)
    Q_PROPERTY(bool inCapture    READ inCapture  NOTIFY inCaptureChanged)
    Q_PROPERTY(bool txSlice      READ isTxSlice  NOTIFY txSliceChanged)

public:
    struct ReceiveObservation {
        std::optional<QString> mode;
        std::optional<int> filterLowHz;
        std::optional<int> filterHighHz;
        std::optional<int> gain;
        std::optional<bool> muted;
        std::optional<int> agcThreshold;
        std::optional<bool> noiseBlanker;
        std::optional<bool> noiseReduction;
        std::optional<bool> ritEnabled;
        std::optional<int> ritOffsetHz;
        bool operator==(const ReceiveObservation&) const = default;
    };
    const ReceiveObservation& receiveObservation() const { return m_receiveObservation; }
    // Counts include same-value reports. A command may update the desktop
    // getters optimistically, and the two filter edges can arrive separately.
    struct ReceiveReportCounts {
        quint64 mode = 0;
        quint64 filterLow = 0;
        quint64 filterHigh = 0;
        bool lowReportedForMode = false;
        bool highReportedForMode = false;
        // Actual on/off reply at or after the latest mode report, independent
        // of optimistic writes and the receive-audio replacement's local gate.
        std::optional<bool> squelchOnForMode;

        bool freshPassbandSince(const ReceiveReportCounts& before) const
        {
            return lowReportedForMode && highReportedForMode
                && filterLow != before.filterLow && filterHigh != before.filterHigh;
        }
    };
    ReceiveReportCounts receiveReportCounts() const { return m_receiveReportCounts; }
    // Records explicit filter intent without an optimistic value or a wire
    // write. Adaptive filtering must still recognize a daemon operator edit.
    void noteReceiveFilterIntent() { ++m_userFilterEpoch; }
    // Conservative whole-MHz observation domain below JSON's 2^53-1 Hz
    // integer limit. Keep target admission and MHz observation validation
    // on this same bound; the general protocol integer domain is wider.
    static constexpr qint64 kMaximumReportedFrequencyMhz = 9'007'199'254;
    static constexpr qint64 kMaximumReportedFrequencyHz =
        kMaximumReportedFrequencyMhz * 1'000'000;

    explicit SliceModel(int id, QObject* parent = nullptr);
    ~SliceModel() override;

    // Getters
    int     sliceId()    const { return m_id; }
    quint64 digitalVoiceInstance() const { return m_digitalVoiceInstance; }
    void retireDigitalVoiceClaim();
    // Per-client display letter from the radio's `index_letter` status field.
    // In Multi-Flex sessions this is the letter as the radio assigns it to
    // *this* client (e.g. the second client's first slice is "A" even when
    // its global sliceId is 2).  Falls back to `'A' + sliceId` if the field
    // hasn't arrived yet (early in status, or older firmware).
    QString letter()     const { return m_letter.isEmpty()
                                     ? QString(QChar('A' + m_id))
                                     : m_letter; }
    QString panId()      const { return m_panId; }       // e.g. "0x40000000"
    double  frequency()  const { return m_frequency; }   // MHz
    // Separate from the optimistic desktop value. Only applyChanges writes
    // this observation; a reused slice must wait for a fresh session report.
    double reportedFrequency() const { return m_reportedFrequency; } // MHz
    bool frequencyReportedKnown() const { return m_frequencyReportedKnown; }
    void invalidateFrequencyObservation();
    QString mode()       const { return m_mode; }
    // Radio-reported processing chain; empty means unknown, never inferred from mode.
    QString chainMode() const { return m_chainMode; }
    // Radio-reported hardware DATA state (0 = off, 1..3 = DATA/D1..D3);
    // nullopt when the backend does not observe a hardware DATA flag.
    std::optional<int> hardwareDataMode() const { return m_hardwareDataMode; }
    QStringList modeList() const { return m_modeList; }
    int     filterLow()  const { return m_filterLow; }   // Hz offset
    int     filterHigh() const { return m_filterHigh; }
    // Monotonic counter bumped ONLY by setFilterWidth() (operator preset/drag),
    // never by applyAdaptiveFilter() or status echoes. Lets the adaptive engine
    // recognise a genuine manual filter edit without value-guessing. RFC #3878.
    quint64 userFilterEpoch() const { return m_userFilterEpoch; }
    // Getters — Adaptive RX filter (client-side ESSB auto-fit; RFC #3878)
    bool    adaptiveFilterAvailable() const { return m_adaptiveFilterAvailable; }
    bool    adaptiveFilterEnabled() const { return m_adaptiveFilterEnabled; }
    int     adaptiveMinLowCut()     const { return m_adaptiveMinLowCut; }  // Hz
    int     adaptiveMaxHighCut()    const { return m_adaptiveMaxHighCut; } // Hz
    int     adaptiveMinSnr()        const { return m_adaptiveMinSnr; }   // 0=Sensitive,1=Normal,2=Strong
    int     adaptiveResponse()      const { return m_adaptiveResponse; } // 0=Fast,1=Normal,2=Slow
    int     adaptiveSplatter()      const { return m_adaptiveSplatter; } // 0=Tight,1=Normal,2=Wide
    bool    adaptiveHetReject()     const { return m_adaptiveHetReject; } // opt-in edge-het cut
    bool    adaptiveActive()        const { return m_adaptiveActive; }
    bool    isActive()   const { return m_active; }
    bool    inCapture()  const { return m_inCapture; }
    bool receiveControlsConfirmed() const { return confirmsControls(); }
    bool    isTxSlice()  const { return m_txSlice; }
    float   rfGain()     const { return m_rfGain; }
    float   audioGain()  const { return m_externalReceiveAudioReplacement
                                      ? m_externalReceiveAudioGain
                                      : m_audioGain; }
    float   flexAudioGain() const { return m_audioGain; }
    int     audioPan()   const { return m_externalReceiveAudioReplacement
                                      ? m_externalReceiveAudioPan
                                      : m_audioPan; }
    int     flexAudioPan() const { return m_audioPan; }

    const DspParameterValues& dspParameters() const { return m_dspParameters; }
    std::optional<int> dspParameter(DspParameter parameter) const
    {
        const auto found = m_dspParameters.constFind(parameter);
        return found == m_dspParameters.cend() ? std::nullopt : std::optional<int>(found.value());
    }
    quint64 dspParametersRevision() const { return m_dspParametersRevision; }
    quint64 dspParameterRevision(DspParameter parameter) const
    {
        return m_dspParameterRevisions.value(parameter);
    }

    // Getters — RX DSP state
    QString rxAntenna()   const { return m_rxAntenna; }
    QString txAntenna()   const { return m_txAntenna; }
    QStringList rxAntennaList() const { return m_rxAntennaList; }
    QStringList txAntennaList() const { return m_txAntennaList; }
    bool    isLocked()    const { return m_locked; }
    bool    qskOn()       const { return m_qsk; }
    // WHETHER a blanker is running, for the many callers that only ask that:
    // rigctl's NB, SmartCat's NB, TCI's rx_nb_enable, `get slice`, the MIDI
    // mapping and the keyboard shortcut. nbKind() is WHICH one — see setNbKind().
    bool    nbOn()        const { return m_nbKind != AetherSDR::NoiseBlankerKind::Off; }
    AetherSDR::NoiseBlankerKind nbKind() const { return m_nbKind; }
    AetherSDR::NoiseBlankerFill nbFill() const { return m_nbFill; }
    bool    nrOn()        const { return m_nr; }
    bool    anfOn()       const { return m_anf; }
    bool    nrlOn()       const { return m_nrl; }
    bool    nrsOn()       const { return m_nrs; }
    bool    rnnOn()       const { return m_rnn; }
    bool    nrfOn()       const { return m_nrf; }
    bool    anflOn()      const { return m_anfl; }
    bool    anftOn()      const { return m_anft; }
    // The radio's own single in-passband notch (RadioCapabilities::
    // hasManualNotch). mnLevel() is a POSITION, 0..100 across the passband,
    // not a frequency and not a depth.
    bool    mnOn()        const { return m_mn; }
    bool    apfOn()       const { return m_apf; }
    int     apfLevel()    const { return m_apfLevel; }
    int     nbLevel()     const { return m_nbLevel; }
    int     nrLevel()     const { return m_nrLevel; }
    int     anfLevel()    const { return m_anfLevel; }
    int     nrlLevel()    const { return m_nrlLevel; }
    int     nrsLevel()    const { return m_nrsLevel; }
    int     nrsLevelMaximum() const { return m_nrsLevelMaximum; }
    int     nrfLevel()    const { return m_nrfLevel; }
    int     anflLevel()   const { return m_anflLevel; }
    int     mnLevel()     const { return m_mnLevel; }
    QString agcMode()      const { return m_agcMode; }
    // The radio's speed while another AGC stands in for it and agcMode() is
    // off for that: what belongs in a bookmark. Empty: none stands in.
    QString agcModeInReserve() const { return m_agcModeInReserve; }
    QString agcModeToKeep() const { return m_agcModeInReserve.isEmpty() ? m_agcMode : m_agcModeInReserve; }
    void setAgcModeInReserve(const QString& mode) { m_agcModeInReserve = mode; }
    QString flexAgcMode()  const { return m_agcMode; }
    QString receiveAgcMode() const { return m_externalReceiveAudioReplacement
                                          ? m_externalReceiveAgcMode
                                          : m_agcMode; }
    std::optional<AgcThresholdMode> agcThresholdMode() const { return m_agcThresholdMode; }
    void requestAgcThresholdMode(AgcThresholdMode mode);
    bool automaticAgcThresholdActiveOrPending() const;
    bool agcCalibrationAllowed() const;
    quint64 receiveSessionGeneration() const { return m_receiveSessionGeneration; }
    void setAgcThresholdFromCalibration(int value);
    void recallAgcThreshold(int value);
    int     agcThreshold() const { return m_agcThreshold; }
    int     flexAgcThreshold() const { return m_agcThreshold; }
    int     receiveAgcThreshold() const { return m_externalReceiveAudioReplacement
                                              ? m_externalReceiveAgcThreshold
                                              : m_agcThreshold; }
    // The AGC-T threshold's span on this slice: 0..100 on a Flex slice, the
    // external receiver's dB span while it replaces the slice audio. Owned
    // here so callers above the radio seam need no vendor header (#5384).
    int     receiveAgcThresholdMinimum() const;
    int     receiveAgcThresholdMaximum() const;
    // The controller-surface AGC-T knob (MIDI/StreamDeck/Ulanzi registry,
    // FlexControl/TMate2 wheel, keyboard) is one knob over two properties:
    // agc_off_level while AGC is off, agc_threshold otherwise (FlexLib Slice.cs
    // AGCOffLevel/AGCThreshold; docs/agc-t-calibration-design.md, #5384). Calibrator,
    // CAT, TCI, bridge and band restore address the properties by name instead.
    // agc_off_level is 0..100; the threshold spans receiveAgcThresholdMinimum/Maximum.
    bool    agcTKnobUsesOffLevel() const;
    int     agcTKnobMinimum() const;
    int     agcTKnobMaximum() const;
    int     agcTKnobLevel() const;
    void    setAgcTKnobLevel(int value);
    int     agcOffLevel()  const { return m_agcOffLevel; }
    int     flexAgcOffLevel() const { return m_agcOffLevel; }
    int     receiveAgcOffLevel() const { return m_externalReceiveAudioReplacement
                                             ? m_externalReceiveAgcOffLevel
                                             : m_agcOffLevel; }
    bool    audioMute()   const { return m_externalReceiveAudioReplacement
                                      ? m_externalReceiveAudioMute
                                      : m_decodedAudioReplacement ? m_decodedAudioMute
                                                                  : m_audioMute; }
    bool    flexAudioMute() const { return m_audioMute; }
    // Display-owned Auto intent is local to this receiver's lifetime. It is
    // separate from engine-owned Auto and never replays radio state on reconnect.
    bool restoreManualSquelchAfterMode() const { return m_restoreManualSquelchAfterMode; }
    bool squelchAwaitingModeReport() const { return m_squelchRecoveryAwaitingModeReport; }
    void setRestoreManualSquelchAfterMode(bool restore);
    void suspendSquelchForDataMode();
    void restoreManualSquelchAfterModeChange();
    bool displayAutoSquelch() const { return m_displayAutoSquelch; }
    std::optional<int> displayAutoSquelchMarginDb() const { return m_displayAutoSquelchMarginDb; }
    void setDisplayAutoSquelch(bool enabled);
    void setDisplayAutoSquelchMarginDb(int marginDb);
    void applyDisplayAutoSquelchLevel(int level);

    bool automaticSquelch() const { return m_automaticSquelch; }
    int automaticSquelchMarginDb() const { return m_automaticSquelchMarginDb; }
    void setAutomaticSquelch(bool enabled, int marginDb);
    // Only inbound reports establish current-session truth; local setters do not.
    bool squelchStateKnown() const { return m_squelchOnKnown && m_squelchLevelKnown; }
    void invalidateSquelchState() {
        m_squelchOnKnown = false;
        m_squelchLevelKnown = false;
        m_squelchOnReportedForMode = false;
        m_receiveReportCounts.squelchOnForMode.reset();
        setRestoreManualSquelchAfterMode(false);
        m_squelchRecoveryAwaitingModeReport = false;
        setDisplayAutoSquelch(false);
    }
    bool    squelchOn()   const { return m_squelchOn; }
    bool    flexSquelchOn() const { return m_squelchOn; }
    bool    receiveSquelchOn() const { return m_externalReceiveAudioReplacement
                                           ? m_externalReceiveSquelchOn
                                           : m_squelchOn; }
    bool    externalReceiveAutoSquelchOn() const
    {
        return m_externalReceiveAutoSquelch;
    }
    int     squelchLevel()const { return m_squelchLevel; }
    // Zero means not observed; never present a default as adopted DSP state.
    int wfmDeemphasisUs() const { return m_wfmDeemphasisUs; }
    bool wfmForceMono() const { return m_wfmForceMono; }
    const WfmReceptionDiagnostics& wfmReceptionDiagnostics() const { return m_wfmReceptionDiagnostics; }
    WfmStereoStatus wfmStereoStatus() const { return m_wfmStereoStatus; }
    // The receiver's squelch gate as the backend last reported it; Unavailable
    // until it reports one (RadioCapabilities::squelchGateModes).
    SquelchGateState squelchGate() const { return m_squelchGate; }
    int     flexSquelchLevel() const { return m_squelchLevel; }
    int     receiveSquelchLevel() const { return m_externalReceiveAudioReplacement
                                              ? m_externalReceiveSquelchLevel
                                              : m_squelchLevel; }
    // Last manual-mode threshold the operator chose for THIS slice,
    // independent of squelchLevel() (which Auto mode also overwrites with
    // its own computed threshold each update). RxApplet restores Manual
    // mode's slider from this when it reattaches to a slice, so switching
    // the active slice doesn't pull in another slice's threshold (#3326).
    int     manualSquelchLevel() const { return m_manualSquelchLevel; }
    void    setManualSquelchLevel(int level) { m_manualSquelchLevel = qBound(0, level, 100); }
    // Whether a radio-echoed squelch_level is the operator's manual choice. Set by
    // the surface owning the SQL mode (RxApplet); true only in Manual. In Auto the
    // level is algorithm-computed, and in Off nothing pins it, so adopting either
    // would overwrite the operator's threshold (#4592). Defaults true so a slice
    // with no surface attached still tracks genuine manual changes.
    void    setSquelchEchoIsManual(bool isManual) { m_squelchEchoIsManual = isManual; }
    bool    ritOn()       const { return m_ritOn; }
    int     ritFreq()     const { return m_ritFreq; }
    bool    xitOn()       const { return m_xitOn; }
    int     xitFreq()     const { return m_xitFreq; }
    int     stepHz()      const { return m_stepHz; }
    // HOST-BANK MEMORY RECALL ONLY — do not call this on a radio that owns its
    // slots. Step size is radio-authoritative (AGENTS.md, Principle II): on a
    // Flex it arrives as `slice` status and the client must never assert it, or
    // the two fight on reconnect. On a backend with no command plane there is no
    // radio opinion to defer to, the host bank owns the channel, and a recalled
    // step would otherwise never take because the wire command that normally
    // round-trips it is dropped. Callers: RadioModel::recallCachedMemory() and
    // RadioModel::applyClientOwnedSliceStep(), both only without a command plane.
    void    applyRecalledStepHz(int hz);
    QVector<int> stepList() const { return m_stepList; }
    int     daxChannel()  const { return m_daxChannel; }
    std::optional<int> rttyCarrierLowCutHz() const { return m_rttyCarrierLowCutHz; }
    bool rttyMarkRelative() const { return !m_rttyCarrierLowCutHz; }
    int     rttyMark()        const { return m_rttyMark; }
    int     rttyMarkDefault() const { return m_rttyMarkDefault; }
    int     rttyShift()   const { return m_rttyShift; }
    int     diglOffset()  const { return m_diglOffset; }
    int     diguOffset()  const { return m_diguOffset; }

    // Record/playback state (radio-managed)
    bool    recordOn()    const { return m_recordOn; }
    bool    playOn()      const { return m_playOn; }
    bool    playEnabled() const { return m_playEnabled; }

    // C-QUAM AM stereo decode (#176): client-side state, never sent to the
    // radio. Pilot lock is the decoder's "ST" indication.
    bool    cquamEnabled()     const { return m_cquamEnabled; }
    bool    cquamPilotLocked() const { return m_cquamPilotLocked; }
    void    setCquamEnabled(bool enabled);
    void    setCquamPilotLocked(bool locked);

    // Getters — FM duplex/repeater
    QString fmToneMode()          const { return m_fmToneMode; }
    QString fmToneValue()         const { return m_fmToneValue; }
    QString fmToneRxValue()       const { return m_fmToneRxValue; }
    int     fmDtcsCode()          const { return m_fmDtcsCode; }
    bool    fmDtcsTxReverse()     const { return m_fmDtcsTxReverse; }
    bool    fmDtcsRxReverse()     const { return m_fmDtcsRxReverse; }
    QString repeaterOffsetDir()   const { return m_repeaterOffsetDir; }
    double  fmRepeaterOffsetFreq()const { return m_fmRepeaterOffsetFreq; }
    double  txOffsetFreq()        const { return m_txOffsetFreq; }
    int     fmDeviation()         const { return m_fmDeviation; }

    // Setters (emit signals AND send radio commands)
    void setFrequency(double mhz);           // slice tune autopan=0 — no recenter
    void tuneAndRecenter(double mhz);      // slice tune — recenters pan (band changes)
    void setMode(const QString& mode);
    void setFilterWidth(int low, int high);
    // Adaptive RX filter (client-side; the toggle/bounds send no radio
    // command — the engine drives the passband via applyAdaptiveFilter()).
    void setAdaptiveFilterEnabled(bool on);
    void setAdaptiveMinLowCut(int hz);
    void setAdaptiveMaxHighCut(int hz);
    void setAdaptiveMinSnr(int level);     // 0=Sensitive,1=Normal,2=Strong
    void setAdaptiveResponse(int level);   // 0=Fast,1=Normal,2=Slow
    void setAdaptiveSplatter(int level);   // 0=Tight,1=Normal,2=Wide
    void setAdaptiveHetReject(bool on);    // opt-in edge-het cut
    void setAdaptiveActive(bool on);
    // Engine-driven passband write: same wire command as setFilterWidth, but
    // a distinct entry point so the engine can recognise its own writes (vs
    // a user preset/drag) when tracking the manual baseline. RFC #3878.
    void applyAdaptiveFilter(int low, int high);
    void setAudioGain(float gain);
    void setRfGain(float gain);
    void setAudioPan(int pan);
    // The radio's pan too while a KiwiSDR plays instead of it.
    void centerAudioPan();
    // Moves with every pan chosen here, never with the radio's reports.
    quint64 audioPanRevision() const { return m_audioIntentRevisions[2]; }
    void setAudioMute(bool mute);
    // Audio decoded on this computer (C-QUAM) stands in for the radio's. While
    // active the radio stays muted, and audioMute()/setAudioMute() are the
    // operator's mute of the decoded audio. Unlike the external receiver
    // replacement below, nothing but mute changes hands.
    void setDecodedAudioReplacement(bool active);
    void setExternalReceiveAudioReplacementMute(bool active,
                                                bool restoreMute = false);
    // A FLEX band-stack recall persists the slice's current audio_mute value.
    // Temporarily restore the pre-replacement Flex mute before the band command
    // so the KiwiSDR suppression mute is never written into the outgoing slot.
    // The external receive presentation remains active throughout.
    void prepareExternalReceiveAudioReplacementBandRecall(bool restoreMute);
    void setExternalReceiveAutoSquelch(bool on);
    bool externalReceiveReplacementActive() const
    {
        return m_externalReceiveAudioReplacement;
    }
    bool decodedAudioReplacementActive() const { return m_decodedAudioReplacement; }
    void setDiversity(bool on);
    bool diversity() const { return m_diversity; }
    bool isDiversityChild() const { return m_diversityChild; }
    bool isDiversityParent() const { return m_diversityParent; }
    int  diversityIndex() const { return m_diversityIndex; }
    bool escEnabled() const { return m_escEnabled; }
    float escGain() const { return m_escGain; }
    float escPhaseShift() const { return m_escPhaseShift; }
    void setEscEnabled(bool on);
    // `always` also sends a value the model already has, because the radio may not.
    void setEscGain(float gain, bool always = false);
    void setEscPhaseShift(float deg, bool always = false);
    void setRxAntenna(const QString& ant);
    void setTxAntenna(const QString& ant);
    void setLocked(bool locked);
    void notifyTuneBlockedByLock();

    // Centralized 500ms "LOCKED" visual-feedback gate (see #2983).
    // Widgets that render a sustained LOCKED overlay connect to
    // lockedFeedbackActiveChanged() and read isLockedFeedbackActive() in
    // their repaint paths. Widgets that only need a one-shot reaction to a
    // blocked tune attempt (e.g. cancel direct-entry, status-bar message)
    // continue to use tuneBlockedByLock().
    bool isLockedFeedbackActive() const { return m_lockedFeedbackActive; }
    static constexpr int kLockedFeedbackMs = 500;
    void setQsk(bool on);
    // The bool door, kept because most callers have only one: true means the
    // FIRST blanker (Impulse), which is what every one of them meant before a
    // second existed. A caller that wants NB2 uses setNbKind().
    void setNb(bool on);
    // WHICH blanker. Off/Impulse/Advanced; Advanced is reachable only on a radio
    // that runs the blanker on this host (RadioCapabilities::
    // hasHostNoiseBlanker), because it is WDSP's second stage and a radio-side
    // blanker has nothing to map it onto but its one blanker.
    void setNbKind(AetherSDR::NoiseBlankerKind kind);
    // What Advanced puts in the blanked window. Remembered while another kind
    // runs, so switching to NB2 and back does not reset the operator's choice.
    void setNbFill(AetherSDR::NoiseBlankerFill fill);
    void setNr(bool on);
    void setAnf(bool on);
    void setNrl(bool on);
    void setNrs(bool on);
    void setRnn(bool on);
    void setNrf(bool on);
    void setAnfl(bool on);
    void setAnft(bool on);
    void setMn(bool on);
    void setApf(bool on);
    void setApfLevel(int v);
    void setNbLevel(int v);
    void setNrLevel(int v);
    void setAnfLevel(int v);
    void setNrlLevel(int v);
    void setNrsLevel(int v);
    void setNrfLevel(int v);
    void setAnflLevel(int v);
    void setMnLevel(int v);
    void setAgcMode(const QString& mode);
    // A stored AGC mode replayed by a bookmark recall; the backend decides
    // whether it overrides the mode's own AGC default. With another AGC standing
    // in, it only changes the reserve.
    void recallAgcMode(const QString& mode);
    void setAgcThreshold(int value);
    void setAgcOffLevel(int value);
    void setSquelch(bool on, int level);
    void setWfmDeemphasis(int microseconds);
    void setWfmForceMono(bool forceMono);
    // For genuine operator-driven manual squelch input only (a VFO flag's
    // own SQL controls, a controller-mapped squelch knob) — setSquelch()
    // plus recording the level as the operator's manual choice, in one
    // call so no caller can push a manual level and forget the second half
    // (#4592). Algorithm-driven writes (Auto mode) must keep calling plain
    // setSquelch() — routing them here would silently overwrite the
    // operator's last manual choice with the auto-computed value.
    void setManualSquelch(bool on, int level);
    void setRit(bool on, int hz);
    void setXit(bool on, int hz);
    void setDaxChannel(int ch);
    void setRttyMark(int hz);
    void setRttyShift(int hz);
    // Called by RadioModel when the radio's rtty_mark_default changes.
    void setRttyMarkDefault(int hz) { m_rttyMarkDefault = hz; }
    void setDiglOffset(int hz);
    void setDiguOffset(int hz);
    void setTxSlice(bool on);
    void setActive(bool on);
    void setRecordOn(bool on);
    void setPlayOn(bool on);

    // Setters — FM duplex/repeater
    void setFmToneMode(const QString& mode);
    void setFmToneValue(const QString& value);
    void setFmToneRxValue(const QString& value);
    void setFmDtcs(int code, bool txReverse, bool rxReverse);
    void setRepeaterOffsetDir(const QString& dir);
    void setFmRepeaterOffsetFreq(double mhz);
    void applyRecalledFmRepeater(const QString& direction, double offsetMhz,
                                 const QString& toneMode, double toneHz);
    void applyRecalledFmRepeaterState(const QString& direction, double offsetMhz,
                                      const QString& toneMode, double toneValue,
                                      double rxToneValue, int dtcsCode = -1,
                                      bool dtcsTxReverse = false,
                                      bool dtcsRxReverse = false);
    void setTxOffsetFreq(double mhz);
    // The signed TX offset a repeater direction + unsigned magnitude imply.
    // Direction and magnitude each send only their own key, so tx_offset_freq
    // — the field that actually moves the transmitter — has to be written
    // alongside them; every caller that sets duplex must send all three.
    // One copy, because three hand-rolled ones is how this drifted (#5102).
    static double txOffsetForDirection(const QString& dir, double magnitudeMhz);
    // The offset the radio actually adds to the transmit frequency. In FM it is
    // txOffsetFreq. Outside FM it is zero, unless the radio's duplex is VFO-wide
    // (RadioCapabilities::vfoWideRepeaterDuplex) and still set: then
    // an IC-705 left on DUP+ from a repeater transmits 14.200 USB on 14.700 (#7702).
    static double effectiveTxOffsetMhz(const QString& mode, const QString& repeaterDir,
                                       double txOffsetMhz, bool duplexAppliesInAllModes);
    double effectiveTxOffsetMhz(bool duplexAppliesInAllModes) const
    {
        return effectiveTxOffsetMhz(m_mode, m_repeaterOffsetDir, m_txOffsetFreq,
                                    duplexAppliesInAllModes);
    }
    void setFmDeviation(int hz);

    // Apply a normalized, typed slice delta from the backend
    // (IRadioBackend::sliceChanged). Vendor-neutral fields only — the Flex wire
    // decode lives in FlexSliceStatus::decodeValues. Applies only the fields the
    // delta has engaged (present-only). (aetherd RFC 2.3.)
    void applyChanges(const SliceDelta& delta);

    // Force a re-emit of letterChanged() with the current letter — used
    // when a global display preference (e.g. AppSettings
    // SliceLetterDisplay) changes so widgets repaint without us having
    // to know which ones they are.  See #2606.
    void emitLetterRefresh();

    // Drain pending outgoing commands (called by RadioModel to send them)
    QStringList drainPendingCommands();

signals:
    void letterChanged(const QString& newLetter);
    void cquamEnabledChanged(bool enabled);
    void cquamPilotLockedChanged(bool locked);
    void frequencyChanged(double mhz);
    // Emitted for every valid radio-reported frequency, including same-value
    // reports. Unlike frequencyChanged(), this never represents an optimistic
    // local tune request.
    void frequencyStatusReported(double mhz);
    // Supplemental observation notification when frequencyChanged does not
    // fire (same-value reports, optimistic-value echoes, or invalidation).
    void frequencyReported();
    void receiveObservationChanged();
    void dspParametersChanged();
    void receiveModeReported(); // including same-value reports after an intent
    void squelchModeReportSettled(); // first readback after an optimistic mode change
    // Legacy local-intent notifications, not backend dispatch. In particular,
    // linked slices consume frequencyChanged BEFORE frequencyCommandIssued
    // arms their echo expectation. Status application emits neither request.
    void frequencyCommandIssued(double mhz);
    // Filter change originating from the OPERATOR, not from radio status.
    // filterChanged() fires for both, so it must not be used to drive a command
    // back at the radio; that would echo the radio's own state as a request
    // (Principle II). Mirrors frequencyCommandIssued.
    void filterCommandIssued(int lowHz, int highHz);
    // Operator-issued AGC change. Distinct from agcModeChanged/
    // agcThresholdChanged, which ALSO fire when radio status is applied —
    // driving a command off those would echo the radio's own state back at it
    // as a request (Principle II). Emitted only from setAgcMode()/
    // setAgcThreshold(), and always carries BOTH values because a backend
    // configuring a DSP AGC needs the pair to act on either.
    void agcCommandIssued(const QString& mode, int thresholdDb);

    // Canonical receive dispatch. Emitted after local notifications so a
    // synchronous backend observation cannot be overwritten by an optimistic
    // notification. RadioModel wires these once for every slice lifecycle.
    // Compatibility origins preserve Kiwi suppression; routine status updates
    // do not create operator intents.
    void receiveTuneRequested(const AetherSDR::SliceTuneRequest& request);
    void receiveFilterRequested(const AetherSDR::SliceFilterRequest& request);
    void receiveAgcRequested(const AetherSDR::SliceAgcRequest& request);
    void receiveAgcThresholdModeRequested(AetherSDR::AgcThresholdMode mode);
    void receiveDspRequested(const AetherSDR::SliceDspRequest& request);
    void receiveAudioRequested(const AetherSDR::SliceAudioRequest& request);
    void receiveSquelchRequested(const AetherSDR::SliceSquelchRequest& request);
    void receiveRxAntennaRequested(const QString& antenna, const QString& previous = {});
    void receiveLockRequested(bool locked);
    void controlRequested(const AetherSDR::SliceControlRequest& request);

    // Compatibility intent signals for test observers; production backend
    // dispatch uses controlRequested. Radio observations never emit these.
    void ritCommandIssued(bool on, int hz);
    void xitCommandIssued(bool on, int hz);
    // Test notification that the operator asked for this slice to own TX.
    void txSliceCommandIssued();
    // Test notification of operator selection, separate from activeChanged,
    // which also fires for radio observations.
    void activeSliceCommandIssued();
    void panIdChanged(const QString& panId);
    void modeChanged(const QString& mode);
    void chainModeChanged(const QString& chainMode);
    void filterChanged(int low, int high);
    void adaptiveFilterEnabledChanged(bool on);
    void adaptiveFilterAvailabilityChanged();
    void adaptiveMinLowCutChanged(int hz);
    void adaptiveMaxHighCutChanged(int hz);
    void adaptiveMinSnrChanged(int level);
    void adaptiveResponseChanged(int level);
    void adaptiveSplatterChanged(int level);
    void adaptiveHetRejectChanged(bool on);
    void adaptiveActiveChanged(bool on);
    void activeChanged(bool active);
    void inCaptureChanged(bool inCapture);
    void txSliceChanged(bool tx);
    void audioGainChanged(float gain);
    void audioPanChanged(int pan);
    void rxAntennaChanged(const QString& ant);
    void txAntennaChanged(const QString& ant);
    void rxAntennaListChanged(const QStringList& ants);
    void txAntennaListChanged(const QStringList& ants);
    void lockedChanged(bool locked);
    void tuneBlockedByLock();
    void lockedFeedbackActiveChanged(bool active);
    void qskChanged(bool on);
    // Stays a bool: every consumer of it (TCI's rx_nb_enable broadcast, the
    // VFO button's checked state) asks whether a blanker is on. nbKindChanged
    // follows for the one that also needs to know which.
    void nbChanged(bool on);
    void nbKindChanged(AetherSDR::NoiseBlankerKind kind);
    void nbFillChanged(AetherSDR::NoiseBlankerFill fill);
    void nrChanged(bool on);
    void anfChanged(bool on);
    void nrlChanged(bool on);
    void nrsChanged(bool on);
    void rnnChanged(bool on);
    void nrfChanged(bool on);
    void anflChanged(bool on);
    void anftChanged(bool on);
    void mnChanged(bool on);
    void apfChanged(bool on);
    void apfLevelChanged(int v);
    void nbLevelChanged(int v);
    void nrLevelChanged(int v);
    void anfLevelChanged(int v);
    void nrlLevelChanged(int v);
    void nrsLevelChanged(int v);
    void nrsLevelMaximumChanged(int maximum);
    void nrfLevelChanged(int v);
    void anflLevelChanged(int v);
    void mnLevelChanged(int v);
    void agcModeChanged(const QString& mode);
    void agcThresholdChanged(int value);
    void agcThresholdModeChanged();
    void agcOffLevelChanged(int value);
    void audioMuteChanged(bool mute);
    void diversityChanged(bool on);
    void escEnabledChanged(bool on);
    void escGainChanged(float gain);
    void escPhaseShiftChanged(float deg);
    // What the radio says they are, also when it is what they were.
    void escReported(std::optional<double> phaseRad, std::optional<double> gain);
    void rfGainChanged(float gain);
    void externalReceiveAgcModeChanged(const QString& mode);
    void externalReceiveAgcThresholdChanged(int value);
    void externalReceiveAgcOffLevelChanged(int value);
    void externalReceiveAutoSquelchChanged(bool on);
    void externalReceiveReplacementChanged(bool active);
    void displayAutoSquelchChanged();
    void squelchChanged(bool on, int level);
    void wfmDeemphasisChanged(int microseconds);
    void wfmForceMonoChanged(bool forceMono);
    void wfmForceMonoRequested(bool forceMono);
    void wfmReceptionDiagnosticsChanged(const AetherSDR::WfmReceptionDiagnostics& diagnostics);
    void wfmStereoStatusChanged(AetherSDR::WfmStereoStatus status);
    void squelchGateChanged(AetherSDR::SquelchGateState state);
    void wfmDeemphasisRequested(int microseconds);
    void externalReceiveSquelchChanged(bool on, int level);
    void stepChanged(int hz, const QVector<int>& stepList);
    void ritChanged(bool on, int hz);
    void xitChanged(bool on, int hz);
    void daxChannelChanged(int ch);
    void rttyMarkChanged(int hz);
    void rttyShiftChanged(int hz);
    void rttyPassbandChanged();
    void diglOffsetChanged(int hz);
    void diguOffsetChanged(int hz);

    // FM duplex/repeater signals
    void fmToneModeChanged(const QString& mode);
    void fmToneValueChanged(const QString& value);
    void fmToneRxValueChanged(const QString& value);
    void fmDtcsChanged(int code, bool txReverse, bool rxReverse);
    void repeaterOffsetDirChanged(const QString& dir);
    void repeaterOffsetDirReported(const QString& dir); // radio reports only, including unchanged values
    void fmRepeaterOffsetFreqChanged(double mhz);
    void txOffsetFreqChanged(double mhz);
    void fmDeviationChanged(int hz);
    void fmToneModeCommandIssued(const QString& mode);
    void fmToneValueCommandIssued(double hz);
    void fmToneRxValueCommandIssued(double hz);
    void fmDtcsCommandIssued(int code, bool txReverse, bool rxReverse);
    void repeaterOffsetDirCommandIssued(const QString& direction);
    void fmRepeaterOffsetCommandIssued(double hz);
    void fmRepeaterRecallCommandIssued(const QString& direction, double offsetHz,
                                       const QString& toneMode, double toneHz);

    void modeListChanged(const QStringList& modes);
    void recordOnChanged(bool on);
    void playOnChanged(bool on);
    void playEnabledChanged(bool enabled);
    // Mode dispatch precedes polarity normalization so synchronous backend
    // defaults win. RadioModel routes it through IRadioBackend::setSliceMode.
    void modeChangeRequested(const QString& mode);
    void digitalVoiceSliceDisplaced(int sliceId, const QString& previousMode, quint64 instance);

public:
    // Filter polarity families (#3434): the single mode→family mapping every
    // polarity decision uses. Public/static so capture paths (memories) can
    // mirror back to the wire form without duplicating the mode list.
    static bool filterPolarityUsbFamily(const QString& mode);
    static bool filterPolarityLsbFamily(const QString& mode);
    // Modes whose passband must straddle the carrier (AM/SAM/DSB/DRM/FM...).
    static bool filterCarrierStraddlingFamily(const QString& mode);

private:
    auto captureControlIntent(SliceControlRequest::Field field)
    {
        const QPointer<SliceModel> alive(this);
        const quint64 revision = ++m_controlIntentRevisions[static_cast<size_t>(field)];
        return [alive, field, revision] {
            return alive && alive->m_controlIntentRevisions[static_cast<size_t>(field)] == revision;
        };
    }
    void invalidateControlIntents()
    {
        for (quint64& revision : m_controlIntentRevisions) { ++revision; }
    }
    friend class RadioModel;
    void setRxFilterControl(const RxFilterControl& control);
    bool refuseOffThread(const char* setter) const;
    void setNrsLevelMaximum(int maximum);
    int m_nrsLevelMaximum = 100;
    void setControlPolicy(ReceiveControlPolicy policy) { m_controlPolicy = policy; }
    bool confirmsControls() const { return m_controlPolicy == ReceiveControlPolicy::Confirmed; }
    ReceiveControlPolicy m_controlPolicy = ReceiveControlPolicy::Optimistic;
    // Local notifications can synchronously trigger a newer edit or reconnect.
    // Do not dispatch the superseded intent when that notification returns.
    // AGC fields are independent: a threshold edit must not cancel a mode edit.
    quint64 m_tuneIntentRevision{0};
    quint64 m_modeIntentRevision{0};
    quint64 m_filterIntentRevision{0};
    std::optional<AgcThresholdMode> m_agcThresholdMode;
    bool m_automaticAgcThresholdPending{false};
    bool m_autoAgcThresholdSupported{false};
    quint64 m_receiveSessionGeneration{0};
    std::function<bool()> m_agcCalibrationAuthority;
    void setAutomaticAgcThresholdPending(bool pending);
    quint64 m_agcModeIntentRevision{0};
    quint64 m_agcThresholdIntentRevision{0};
    quint64 m_agcOffLevelIntentRevision{0};
    std::array<std::array<quint64, 3>,
        static_cast<std::size_t>(SliceDspRequest::Feature::Anft) + 1> m_dspIntentRevisions{};
    std::array<quint64, 3> m_audioIntentRevisions{};
    quint64 m_squelchIntentRevision{0};
    bool m_squelchEnableIntentPending{false};
    bool m_squelchLevelIntentPending{false};
    quint64 m_rxAntennaIntentRevision{0};
    quint64 m_lockIntentRevision{0};
    std::array<quint64, static_cast<size_t>(SliceControlRequest::Field::Count)> m_controlIntentRevisions{};
    template<class Notify, class Dispatch>
    void publishReceiveIntent(quint64& epoch, Notify notify, Dispatch dispatch)
    {
        const QPointer<SliceModel> alive(this);
        const quint64 revision = ++epoch;
        notify();
        if (alive && epoch == revision) {
            dispatch();
        }
    }
    SliceDspRequest currentDspRequest(SliceDspRequest::Feature feature,
                                      SliceDspRequest::Field field) const;
    template<class Notify>
    void notifyReceiveDspIntent(SliceDspRequest::Feature feature,
                               SliceDspRequest::Field field, Notify notify)
    {
        publishReceiveIntent(m_dspIntentRevisions[static_cast<size_t>(feature)][static_cast<size_t>(field)],
                             notify, [this, feature, field] {
            // A notification may edit the companion field. Carry its current
            // value for paired backends without overwriting that newer edit.
            emit receiveDspRequested(currentDspRequest(feature, field));
        });
    }
    void notifyReceiveFilterIntent(SliceFilterRequest::Origin origin);
    void applyAgcMode(const QString& mode, SliceAgcRequest::Origin origin);
    // Sign-guarded, idempotent (lo,hi)→(-hi,-lo) mirror of the stored filter
    // when its polarity is wrong for m_mode; true if it changed anything.
    bool normalizeFilterPolarity();

    int     m_id{0};
    QString m_letter;          // per-client display letter from `index_letter`
    QString m_panId;           // panadapter assignment (e.g. "0x40000000")
    double  m_frequency{0.0};
    double  m_reportedFrequency{0.0};
    bool    m_frequencyReportedKnown{false};
    ReceiveObservation m_receiveObservation;
    ReceiveReportCounts m_receiveReportCounts;
    DspParameterValues m_dspParameters;
    QMap<DspParameter, quint64> m_dspParameterRevisions;
    quint64 m_dspParametersRevision{0};
    bool    m_cquamEnabled{false};
    bool    m_cquamPilotLocked{false};
    QString m_mode{"USB"};
    QString m_chainMode;
    std::optional<int> m_hardwareDataMode;
    quint64 m_digitalVoiceInstance;
    QString m_modeBeforeDigitalVoice;
    QStringList m_modeList;
    int     m_filterLow{-1500};
    int     m_filterHigh{1500};
    quint64 m_userFilterEpoch{0};   // setFilterWidth() and daemon filter intent (RFC #3878)
    // Adaptive RX filter — client-side config + runtime state (RFC #3878).
    // The filter edges themselves stay radio-authoritative (never persisted);
    // only enabled + the two bounds are persisted by the GUI.
    bool    m_adaptiveFilterEnabled{false};
    bool    m_adaptiveFilterAvailable{true};
    int     m_adaptiveMinLowCut{0};      // Hz, one of {0,50,100,200}
    int     m_adaptiveMaxHighCut{4000};  // Hz, one of {3000,3500,4000,6000}
    int     m_adaptiveMinSnr{1};         // 0=Sensitive,1=Normal,2=Strong
    int     m_adaptiveResponse{1};       // 0=Fast,1=Normal,2=Slow
    int     m_adaptiveSplatter{1};       // 0=Tight,1=Normal,2=Wide
    bool    m_adaptiveHetReject{false};  // opt-in edge-het cut
    bool    m_adaptiveActive{false};     // a confident live fit is applied
    bool    m_active{false};
    bool    m_inCapture{true};
    bool    m_txSlice{false};
    float   m_rfGain{0.0f};
    float   m_audioGain{50.0f};
    int     m_audioPan{50};

    // Slice control state
    QString m_rxAntenna{"ANT1"};
    QString m_txAntenna{"ANT1"};
    QStringList m_rxAntennaList;
    QStringList m_txAntennaList;
    bool    m_locked{false};
    bool    m_qsk{false};
    bool    m_audioMute{false};
    bool    m_decodedAudioReplacement{false};
    bool    m_decodedAudioMute{false};
    bool    m_externalReceiveAudioReplacement{false};
    bool    m_externalReceiveFlexAudioSuppressed{false};
    bool    m_externalReceiveAudioMute{false};
    float   m_externalReceiveAudioGain{70.0f};
    int     m_externalReceiveAudioPan{50};
    QString m_externalReceiveAgcMode{"med"};
    int     m_externalReceiveAgcThreshold{-100};
    int     m_externalReceiveAgcOffLevel{50};
    bool    m_externalReceiveAutoSquelch{false};
    bool    m_externalReceiveSquelchOn{false};
    // KiwiSDR does not report an initial squelch threshold. Start at the
    // lowest manual UI level so first-enable cannot unexpectedly close audio.
    int     m_externalReceiveSquelchLevel{0};
    bool    m_diversity{false};
    bool    m_diversityChild{false};
    bool    m_diversityParent{false};
    int     m_diversityIndex{-1};
    bool    m_escEnabled{false};
    float   m_escGain{1.0f};
    float   m_escPhaseShift{0.0f};
    AetherSDR::NoiseBlankerKind m_nbKind{AetherSDR::NoiseBlankerKind::Off};
    AetherSDR::NoiseBlankerFill m_nbFill{AetherSDR::kDefaultNoiseBlankerFill};
    bool    m_nr{false};
    bool    m_anf{false};
    bool    m_nrl{false};
    bool    m_nrs{false};
    bool    m_rnn{false};
    bool    m_nrf{false};
    bool    m_anfl{false};
    bool    m_anft{false};
    bool    m_mn{false};
    bool    m_apf{false};
    int     m_apfLevel{50};
    int     m_nbLevel{50};
    int     m_nrLevel{50};
    int     m_anfLevel{50};
    int     m_nrlLevel{50};
    int     m_nrsLevel{50};
    int     m_nrfLevel{50};
    int     m_anflLevel{50};
    // Mid-passband, so a notch enabled before the slider is touched lands
    // somewhere the operator can see and drag, not at an edge.
    int     m_mnLevel{50};
    QString m_agcMode{"med"};
    QString m_agcModeInReserve;
    int     m_agcThreshold{65};
    int     m_agcOffLevel{10};
    bool m_perModeSquelchMemory{false};
    bool m_squelchOnReportedForMode{false};
    bool m_restoreManualSquelchAfterMode{false};
    bool m_manualSquelchRestoreSent{false};
    QString m_manualSquelchRestoreMode;
    bool m_squelchRecoveryAwaitingModeReport{false};
    bool m_displayAutoSquelch{false};
    std::optional<int> m_displayAutoSquelchMarginDb;
    std::optional<int> m_displayAutoSquelchLevel;
    bool m_automaticSquelch{false};
    int m_automaticSquelchMarginDb{10};
    bool m_squelchOnKnown{false};
    bool m_squelchLevelKnown{false};
    bool    m_squelchOn{false};
    int     m_squelchLevel{20};
    int m_wfmDeemphasisUs{0};
    bool m_wfmForceMono{false};
    WfmReceptionDiagnostics m_wfmReceptionDiagnostics;
    WfmStereoStatus m_wfmStereoStatus{WfmStereoStatus::Unavailable};
    SquelchGateState m_squelchGate{SquelchGateState::Unavailable};
    int     m_manualSquelchLevel{20};
    bool    m_squelchEchoIsManual{true};
    int     m_stepHz{100};
    QVector<int> m_stepList;
    bool    m_ritOn{false};
    int     m_ritFreq{0};
    bool    m_xitOn{false};
    int     m_xitFreq{0};
    // True while setRit()/setXit() is inside its command emit. A backend that
    // answers the enable and offset verbs synchronously publishes each step;
    // those are adopted silently and announced once, as the final value.
    bool    m_ritCommandInFlight{false};
    bool    m_xitCommandInFlight{false};
    int     m_daxChannel{0};
    std::optional<int> m_rttyCarrierLowCutHz;
    int     m_rttyMark{2125};
    int     m_rttyMarkDefault{2125};
    bool    m_rttyMarkUserOverride{false};
    int     m_rttyShift{170};
    int     m_diglOffset{2210};
    int     m_diguOffset{1500};

    // FM duplex/repeater state
    QString m_fmToneMode{"off"};
    QString m_fmToneValue{"100.0"};
    QString m_fmToneRxValue{"100.0"};
    // -1 means the radio has not established this register yet. Do not invent
    // a plausible 023/NN value while connect-time readback is outstanding.
    int     m_fmDtcsCode{-1};
    bool    m_fmDtcsTxReverse{false};
    bool    m_fmDtcsRxReverse{false};
    QString m_repeaterOffsetDir{"simplex"};
    double  m_fmRepeaterOffsetFreq{0.0};
    double  m_txOffsetFreq{0.0};
    int     m_fmDeviation{5000};

    // Record/playback
    bool    m_recordOn{false};
    bool    m_playOn{false};
    bool    m_playEnabled{false};

    // Centralized LOCKED feedback gate — single source of truth for
    // widgets rendering the "LOCKED" overlay after a blocked tune (#2983).
    QTimer  m_lockedFeedbackTimer;
    bool    m_lockedFeedbackActive{false};

    void setLockedFeedbackActive(bool on);


    QStringList m_pendingCommands;
};

} // namespace AetherSDR
