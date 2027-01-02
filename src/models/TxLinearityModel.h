#pragma once

#include "core/txlinearity/IqStreamCapture.h"
#include "core/txlinearity/LiveMonitor.h"
#include "core/txlinearity/OnAirRecorder.h"
#include "core/txlinearity/ReferenceLimits.h"
#include "core/txlinearity/TxLinearityController.h"
#include "models/TxLinearityRun.h"

#include <QHash>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVector>

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <span>

namespace AetherSDR {

class BandPlanManager;
class DaxIqChannelLease;
class PanadapterModel;
class SliceModel;
class RadioModel;
class TxController;

// The transmit linearity check. One instance, owned by MainWindow; every view
// shows the same state.
//
// Live (the default) measures the operator's own signal while they transmit.
// It cannot key: LiveMonitor only receives samples. The two-tone test is the
// diagnostic and the only thing here that transmits, through a TxController,
// one click at a time.
class TxLinearityModel : public QObject
{
    Q_OBJECT
public:
    // ── Feedback: hearing the radio's own output ───────────────────────────
    enum class FeedbackState {
        Unsupported,   // this radio offers no receiver feedback
        NotSetUp,
        Connecting,
        Connected,
    };
    struct FeedbackChoice {
        QString antenna;     // the receive input, "RX_A"
        QString panId;       // the panadapter that listens on it at the transmit frequency, or empty
        bool transmitAntenna{false};
        QString blocked;     // why it cannot be chosen, or empty
    };
    struct Feedback {
        FeedbackState state{FeedbackState::Unsupported};
        QString text;        // one line for the operator
        QString antenna;
        int sampleRateHz{0};
    };

    // ── Two-tone test ──────────────────────────────────────────────────────
    // How old the PA temperature and supply voltage may be during a test. A
    // FLEX-8600 sends them every 2.0 to 2.4 s, so MeterModel::kVitalsFreshMs
    // would call them lost between any two; this is two missed in a row.
    static constexpr qint64 kTestVitalsMs = 5000;
    enum class TestState { Unavailable, SettingUp, Ready, Running };
    struct CorrectionState {   // the radio's own predistortion
        bool available{false};
        bool enabled{false};
        bool applied{false};   // the radio reports it is acting on the signal
        QString text;
    };
    struct TestResult {
        txlin::LinearityResult measurement;
        txlin::LimitCheck limits;
        CorrectionState correction;
        QString conditions;    // what must match for two results to be compared
        qint64 measuredAtMs{0};
        QStringList bandEdge;  // how near one it transmitted
    };
    struct Comparison {
        bool valid{false};
        QString reason;        // why there is no comparison
        // On minus off at the stronger side; negative is an improvement.
        std::optional<double> imd3Db;
        std::optional<double> imd5Db;
        std::optional<double> imd7Db;
    };
    struct Diagnostic {
        TestState state{TestState::Unavailable};
        QString reason;            // unavailable, refused or aborted: why
        QStringList warnings;
        QStringList bandEdge;      // how near one the products come, of this test or the next
        qint64 remainingMs{0};     // of the key-down limit
        qint64 limitMs{0};
        bool measured{false};      // `latest` is of the last test started
        int averages{0};
        int targetAverages{0};
        int tunePower{0};          // the radio's Tune power, percent
        CorrectionState correction;
        std::optional<TestResult> latest;
        std::optional<TestResult> correctionOff;
        std::optional<TestResult> correctionOn;
        Comparison comparison;
    };

    explicit TxLinearityModel(RadioModel& radio, QObject* parent = nullptr);
    ~TxLinearityModel() override;

    // ── Together with Auto ESC ─────────────────────────────────────────────
    // The radio sends a panadapter's IQ on one channel only, so both use one
    // lease: each asks the other for it before taking its own.
    using LeaseSource = std::function<std::shared_ptr<DaxIqChannelLease>(const QString& panId)>;
    void setOtherListener(LeaseSource source);
    [[nodiscard]] std::shared_ptr<DaxIqChannelLease> lease(const QString& panId) const;
    // While that panadapter's receiver is on the sampler input, or on its way
    // there or back: the operator's own antenna.
    [[nodiscard]] std::optional<QString> awayFrom(const QString& panId) const;

    void setBandPlan(const BandPlanManager* bandPlan);
    // Whether the computer's microphone chain is what the radio transmits.

    // Nothing is computed and no radio stream is held unless a view is visible.
    void setViewVisible(QObject* view, bool visible);
    [[nodiscard]] bool active() const { return !m_views.isEmpty() || m_heldForTake || m_heldForPredistortion; }

    [[nodiscard]] const txlin::LiveSnapshot& live() const { return *m_live; }
    [[nodiscard]] const Feedback& feedback() const { return m_feedback; }
    [[nodiscard]] QList<FeedbackChoice> feedbackChoices() const;
    // Opening a view starts it by itself, on the panadapter that listens on the
    // transmit antenna. Kept until disconnected, the antenna changes or the
    // radio goes; the stream itself is held only while a view is visible.
    bool connectFeedback(const QString& panId);
    // The antenna the transmit slice transmits on. Choosing another keys nothing
    // and is refused while transmitting.
    [[nodiscard]] QStringList transmitOutputs() const;
    [[nodiscard]] QString transmitOutput() const;
    bool chooseTransmitOutput(const QString& antenna);
    [[nodiscard]] bool transmitting() const;
    // The operator's choice of a receive input. The transmit slice's own
    // panadapter listens there. When that is not the transmit antenna it does so
    // in full duplex, with receive audio muted, for a moment at first and then
    // only while this station transmits; in between it is on the operator's antenna.
    // Full duplex goes back when another choice is made, the last view closes or
    // the radio is left.
    bool chooseFeedbackInput(const QString& antenna);
    [[nodiscard]] QString feedbackInput() const
    { return m_target ? m_target->antenna : m_awaitedInput; }
    // The operator wants no feedback: it no longer starts by itself.
    void disconnectFeedback();
    [[nodiscard]] QString feedbackPanId() const { return m_target ? m_target->panId : QString(); }

    [[nodiscard]] const Diagnostic& diagnostic() const { return m_diagnostic; }
    // Keys the transmitter. Call it from the operator's click only: the click is
    // what confirms the dummy load, for that one test. A receiver that listens
    // elsewhere goes to the sampler input first, for two seconds at most, and the
    // key follows; stopTwoToneTest() ends that wait too. Hiding `view`, the one that was clicked, ends the test: its Stop goes with it.
    bool startTwoToneTest(QObject* view = nullptr);
    void stopTwoToneTest();
    void clearTestResults();
    bool setCorrectionEnabled(bool on);

    // ── Runs to compare ────────────────────────────────────────────────────
    // Recording a run keys nothing. It takes in whatever is transmitted until it
    // is finished: here, by recording the other one, by closing the last view or
    // by leaving the radio. A run without a measurement replaces nothing.
    enum class RunSlot { A, B };
    void recordRun(RunSlot slot);
    void finishRun();
    [[nodiscard]] std::optional<RunSlot> recordingRun() const { return m_recordingSlot; }
    // As recorded, or as far as it has come; null without a measurement.
    [[nodiscard]] const TxLinearityRun* run(RunSlot slot) const;
    [[nodiscard]] double recordedSeconds() const { return m_recording.voiceSeconds; }
    // Whether anything was measured: live, by the two-tone test or in a run.
    [[nodiscard]] bool hasResults() const;
    // Forgets all of it, and the recording that goes on. Not during a test.
    void clearResults();
    // The settings as they are now.
    [[nodiscard]] TxLinearityRun::Setup setup() const;
    void setChainProvider(std::function<QStringList()> provider) { m_chain = std::move(provider); }

    // ── Listening to a transmission (OnAirMonitor) ─────────────────────────
    // Holds the feedback without a view, on the operator's sampler input.
    // Nothing is measured for it, and it keeps neither a test nor a run going.
    void holdForTake(bool on);
    // Why a take cannot be made, or empty: also while the feedback starts.
    [[nodiscard]] QString takeProblem() const;
    // The operator transmits their own signal, not a tune carrier or a test.
    [[nodiscard]] bool voiceKeyed() const { return m_voiceKeyed; }
    void beginTake() { m_take.start(epochMs()); }
    // The transmission is over; what is still on its way belongs to it.
    void endTake() { m_take.end(epochMs()); }
    [[nodiscard]] txlin::OnAirTake finishTake(std::span<const std::int16_t> chain) { return m_take.finish(chain); }

    // ── Desktop predistortion (AetherPDModel) ──────────────────────────────
    // Holds the feedback while it runs, also with every view closed. The tap
    // gets each block of the feedback, silent while the receiver is on the
    // operator's own antenna: the correction counts samples.
    void holdForPredistortion(bool on);
    using FeedbackTap = std::function<void(std::span<const float> iq, double fullScale, bool gap)>;
    void setFeedbackTap(FeedbackTap tap) { m_tap = std::move(tap); }
    // The transmit carrier from the center of the feedback, while there is any.
    [[nodiscard]] std::optional<double> carrierOffsetHz() const;

    // ── Output power ───────────────────────────────────────────────────────
    enum class PowerKind { Radio, Amplifier, Tuner, Wattmeter };
    struct PowerSource {
        QString id;     // stored
        QString name;   // as the operator knows it
        PowerKind kind{PowerKind::Radio};
        bool operator==(const PowerSource&) const = default;
    };
    static inline const QString kRadioPower = QStringLiteral("radio");
    struct PowerReading {
        bool connected{false};
        std::optional<double> watts;   // steady enough to read; none: nothing current
        double nowWatts{0.0};          // the newest sample as it came
        double peakWatts{0.0};         // of this reading
        double fullScaleWatts{0.0};
    };
    // The radio, and every device that is there now, in the order of PowerKind.
    [[nodiscard]] QList<PowerSource> powerSources() const;
    // The operator's choice while it is there, else the radio.
    [[nodiscard]] QString powerSource() const;
    void setPowerSource(const QString& id);   // stored
    [[nodiscard]] PowerReading power(const QString& id) const;
    // From the devices the app talks to itself: listed once they have answered,
    // until their link ends or they fall silent. The radio, a Power Genius XL
    // and a Tuner Genius XL are read here.
    void setPowerDevice(const PowerSource& device);
    void removePowerDevice(const QString& id);
    // Ignored for a device that is not listed. One that sends bare samples of
    // the envelope sends its own peak too; its watts are then averaged to be
    // readable.
    void reportPower(const QString& id, double watts, double fullScaleWatts = 0.0,
                     std::optional<double> devicePeakWatts = {});

    // For replays and tests: no thread and no timer, time from `clock` (epoch
    // ms), one step() per picture. See tests/TxLinearityReplay.h.
    void setStepped(std::function<qint64()> clock);
    void step(double elapsedSec);
    [[nodiscard]] txlin::LiveMonitor& monitor() { return m_monitor; }

signals:
    void liveChanged();         // up to 30 times a second while active
    void feedbackChanged();
    void diagnosticChanged();
    void runsChanged();
    void voiceKeyedChanged(bool keyed);

private:
    struct FeedbackTarget {
        QString panId;
        QString antenna;
        int channel{0};
        int previousRate{0};
    };

    // What a test runs under.
    struct TestContext {
        QString serial;
        int sliceId{-1};
        QString mode;
        QString antenna;
        double carrierHz{0.0};
    };
    [[nodiscard]] std::optional<TestContext> testContext() const;
    void watchTestContext();
    void checkTestContext();
    [[nodiscard]] static bool sameContext(const std::optional<TestContext>& was,
                                          const std::optional<TestContext>& now);
    bool mayStartTest();
    bool runTwoToneTest(QObject* view);
    void startWaitingTest();
    void cancelStart(const QString& why);

    // The radio keeps the tune generator setting, so what a test changes is
    // owed until the radio reports it back, also across a lost connection or a
    // crash. A choice made anywhere else in the app ends the debt.
    void loadOwedTuneMode();
    void setOwedTuneMode(const QString& mode);
    void giveTuneModeBack();
    void onTuneModeRequested(const QString& mode);
    void onTuneModeReported();
    void restoreIqRate();

    void refresh();
    void updateActivity();
    [[nodiscard]] int freeChannel() const;
    bool acquireFeedback();
    void makeLease();
    void listenToLease();
    void discardLease();
    void releaseFeedback();
    void dropFeedback(const QString& why);
    void setFeedback(FeedbackState state, const QString& text);
    void onFeedbackIq(const QVector<float>& iq, int rate);
    void updateLiveConfig();
    void updateKeyed();
    [[nodiscard]] QString liveUnavailable() const;
    [[nodiscard]] std::optional<txlin::LivePassband> passband() const;
    [[nodiscard]] QString conditions() const;
    [[nodiscard]] QString noiseInput() const;
    [[nodiscard]] CorrectionState correctionState() const;
    void updateDiagnostic();
    [[nodiscard]] QString testUnavailable() const;
    bool toneFrequencies(double& lowHz, double& highHz) const;
    [[nodiscard]] txlin::RunRequest testRequest(int maxOrder) const;
    [[nodiscard]] static QStringList bandWarnings(const txlin::RunRequest& request);
    txlin::TxLinearityController::KeyResult key(bool on);
    [[nodiscard]] txlin::TxLinearityController::TelemetrySnapshot telemetry() const;
    void onResult(const txlin::LinearityResult& result);
    void updateComparison();
    [[nodiscard]] qint64 epochMs() const;

    RadioModel& m_radio;
    const BandPlanManager* m_bandPlan{nullptr};
    std::function<qint64()> m_clock;
    QHash<QObject*, QMetaObject::Connection> m_views;

    bool m_heldForTake{false};
    bool m_heldForPredistortion{false};
    FeedbackTap m_tap;
    bool m_tapGap{false};
    QVector<float> m_tapSilence;
    bool m_voiceKeyed{false};
    bool m_tuneOnAir{false};
    txlin::OnAirRecorder m_take;

    txlin::LiveMonitor m_monitor;
    std::shared_ptr<const txlin::LiveSnapshot> m_live;
    txlin::LiveConfig m_liveConfig;

    Feedback m_feedback;
    void startFeedbackByItself();
    void borrowReceiver(PanadapterModel* pan, const QString& input);
    [[nodiscard]] bool isFreeing(const PanadapterModel& pan) const;
    [[nodiscard]] bool isFreeingAny() const;
    void awaitFreed(PanadapterModel* pan, int channel);
    void onFreeing();
    [[nodiscard]] bool isLeftover(const PanadapterModel& pan) const;
    void clearLeftover(PanadapterModel* pan);
    int operatorsChannel(const PanadapterModel& pan) const;
    [[nodiscard]] bool isTaken(const PanadapterModel& pan) const;
    bool connectAwaited();
    void watchSlice(SliceModel* slice);
    void watchMute(SliceModel* slice);
    void keepMuted(int sliceId);
    void addAudible(QList<int>& ids) const;
    [[nodiscard]] bool onOwnAir() const;
    [[nodiscard]] bool tuneHeard() const;
    void placeReceiver();
    void sendReceiver();
    void muteAudible();
    void unmute();
    void unmuteAgain(const QList<int>& ids);
    [[nodiscard]] QString ownAntenna(const PanadapterModel& pan) const;
    void restReceiver();
    bool hearsInput();
    void returnReceiver(bool leaving = false);
    void loadOwedReceiver();
    void storeOwedReceiver();
    void settleOwedReceiver();
    void onAntennaOverdue();
    bool askAntenna(PanadapterModel* pan, const QString& antenna);
    void askFullDuplex(bool on);
    void onAntennaReported(const QString& antenna);
    void noteAntennas();
    std::optional<FeedbackTarget> m_target;
    bool m_feedbackDeclined{false};   // by the operator, until they ask for it
    bool m_feedbackTried{false};      // once for each opening and each connection
    QString m_chosenInput;             // taken up again when a view opens
    QString m_awaitedInput;            // until the radio reports the receiver there
    QString m_awaitedPan;
    // The IQ channel given back last. The radio may report the panadapter on it
    // once more after "free", until the stream is gone. Kept for a few seconds.
    struct Freeing {
        QString panId;
        int     channel{0};
        int     back{0};   // what the panadapter is set to then
    };
    std::optional<Freeing> m_freeing;
    std::optional<Freeing> m_cleared;   // the operator's channel, given back after use
    bool m_freeAskedAgain{false};
    QTimer* m_freeingDeadline{nullptr};
    QMetaObject::Connection m_freeingConn;

    // The operator's receiver while it listens to the sampler. Stored too, so
    // that a crash cannot leave it there.
    struct Borrowed {
        QString panId;
        QString input;
        QString antenna;           // the operator's own
        bool fullDuplex{false};    // turned on here
        QList<int> muted;          // slices muted here
        bool there{true};          // on the input, or on its way to it
        bool own{false};           // the input is the transmit antenna
    };
    std::optional<Borrowed> m_borrowed;
    bool m_keyRequested{false};
    bool m_listening{false};
    qint64 m_listenFromMs{0};
    double m_noiseLeftSec{0.0};    // to take from a new input before going back
    QTimer* m_noiseDeadline{nullptr};
    QTimer* m_restTimer{nullptr};
    bool m_restForNoise{false};
    int m_noiseMisses{0};
    qint64 m_tuneUntilMs{0};       // tuneHeard(), for the last samples of it
    QString m_noiseFrom;           // noiseInput() it was taken at
    // A test that was clicked and keys once the input delivers samples.
    bool m_startWaiting{false};
    int m_startNumber{0};
    QObject* m_startView{nullptr};   // compared, never used
    QTimer* m_startDeadline{nullptr};
    bool m_keepReceiver{false};
    std::optional<QString> m_owedReceiverSerial;   // the radio it was read for

    // Asked of the radio and not reported back yet.
    QString m_askedAntenna;
    QString m_askedPan;
    int m_askedTries{0};
    std::optional<bool> m_askedFullDuplex;
    int m_fullDuplexAsk{0};
    QMetaObject::Connection m_askedConn;
    QTimer* m_askedDeadline{nullptr};
    QStringList m_knownAntennas;
    std::shared_ptr<DaxIqChannelLease> m_lease;
    LeaseSource m_otherLease;
    [[nodiscard]] std::shared_ptr<DaxIqChannelLease> otherLease(const QString& panId) const;
    QPointer<PanadapterModel> m_feedbackPan;
    QMetaObject::Connection m_panAntennaConn;

    std::unique_ptr<txlin::IqStreamCapture> m_capture;
    txlin::TxLinearityController m_controller;
    std::shared_ptr<TxController> m_txController;
    bool m_keyedByUs{false};
    QObject* m_runView{nullptr};   // compared, never used
    std::optional<TestContext> m_runContext;
    QStringList m_runBandEdge;
    QList<QMetaObject::Connection> m_contextConns;

    QString m_owedTuneMode;            // empty: nothing owed
    std::optional<QString> m_owedSerial;   // the radio it was read for
    bool m_settingTuneMode{false};     // the request being sent is ours
    bool m_tuneModeGivenBack{false};   // sent in this session
    bool m_twoToneReported{false};
    bool m_twoToneAnswered{false};     // a report after giving back is answered once

    struct IqRateDebt {
        int channel{0};
        int rate{0};
        int set{0};   // here
    };
    std::optional<IqRateDebt> m_iqRateDebt;
    QString m_refusal;
    QString m_radioRefusal;
    QString m_runConditions;
    CorrectionState m_runCorrection;
    Diagnostic m_diagnostic;
    QTimer* m_countdown{nullptr};

    struct PowerFeed {
        PowerSource source;
        std::optional<double> watts;
        double nowWatts{0.0};
        double peakWatts{0.0};
        double fullScaleWatts{0.0};
        qint64 atMs{0};
    };
    [[nodiscard]] double tunerScaleWatts() const;
    void sampleRun();
    void noteRunSetup();

    std::function<QStringList()> m_chain;
    std::array<std::optional<TxLinearityRun>, 2> m_runs;
    TxLinearityRun m_recording;
    std::optional<RunSlot> m_recordingSlot;
    int m_runNumber{0};               // each starts a new measurement
    qint64 m_runKeyedAtMs{0};         // 0: not transmitting
    qint64 m_runSampledAtMs{0};
    QTimer* m_runTimer{nullptr};

    QString m_powerChoice{kRadioPower};       // kept while the device is away
    QHash<QString, PowerFeed> m_powerFeeds;   // by id
    qint64 m_ampDirectAtMs{0};     // their own connection's last reading
    qint64 m_tunerDirectAtMs{0};
};

} // namespace AetherSDR
