#include "models/TxLinearityModel.h"

#include "core/LogManager.h"
#include "core/TxLinearitySettings.h"
#include "models/BandPlanManager.h"
#include "models/DaxIqChannelLease.h"
#include "models/MeterModel.h"
#include "models/ModeVocabulary.h"
#include "models/PanadapterModel.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"
#include "models/TunerModel.h"
#include "models/TxController.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QScopedValueRollback>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <utility>

namespace AetherSDR {

namespace {

// Receiver IQ arrives as counts of a 16-bit converter, not as -1..1.
constexpr double kIqFullScale = 32768.0;
constexpr int kIqRate = 192000;
// The radio's two-tone generator is fixed at these audio frequencies.
constexpr double kToneLowHz = 710.0;
constexpr double kToneHighHz = 1900.0;
constexpr double kCwHalfWidthHz = 300.0;
constexpr double kFmAudioHz = 3000.0;
constexpr int kCountdownMs = 100;
constexpr double kNoiseSec = 1.0;             // the live picture needs the last 0.8 s of it
constexpr int kNoiseDeadlineMs = 3000;
constexpr qint64 kSwitchMs = 60;            // samples from before it may still arrive
constexpr qint64 kSwitchWanMs = 200;
constexpr int kCwRestMs = 500;
constexpr int kStartMs = 2000;               // for a test to wait for the input before it keys
constexpr int kAskMs = 1500;                 // for the radio to report an antenna
constexpr int kAskTries = 4;
constexpr int kNoiseTries = 3;                // after a transmission, on a link that loses packets
const QString kTwoTone = QStringLiteral("two_tone");
const QString kPgxl = QStringLiteral("pgxl");
constexpr double kPgxlWatts = 2000.0;
const QString kTgxl = QStringLiteral("tgxl");
constexpr double kBarefootWatts = 200.0;     // the tuner's scale without an amplifier; the bar grows past it
constexpr double kPowerAverageMs = 300.0;
constexpr qint64 kDirectFreshMs = 1000;      // after this the relay takes over

bool isLowerSideband(const QString& mode)
{
    return mode == QLatin1String("LSB") || mode == QLatin1String("DIGL");
}

bool isUpperSideband(const QString& mode)
{
    return mode == QLatin1String("USB") || mode == QLatin1String("DIGU");
}

bool isDoubleSideband(const QString& mode)
{
    return mode == QLatin1String("AM") || mode == QLatin1String("SAM")
        || mode == QLatin1String("DSB");
}

bool isFm(const QString& mode)
{
    return mode == QLatin1String("FM") || mode == QLatin1String("NFM");
}

double carrierHz(const SliceModel& slice)
{
    return slice.frequency() * 1e6 + (slice.xitOn() ? slice.xitFreq() : 0);
}

// With room for the signal and its spill inside the 192 kHz the feedback covers.
bool hearsCarrier(double centerMhz, const SliceModel& slice)
{
    return std::abs(carrierHz(slice) - centerMhz * 1e6) <= 60e3;
}

QString kChooseInput()
{
    return TxLinearityModel::tr("Choose a sampler input");
}

bool sameCorrection(const TxLinearityModel::CorrectionState& a,
                    const TxLinearityModel::CorrectionState& b)
{
    return a.enabled == b.enabled && a.applied == b.applied;
}

} // namespace

TxLinearityModel::TxLinearityModel(RadioModel& radio, QObject* parent)
    : QObject(parent)
    , m_radio(radio)
    , m_live(std::make_shared<txlin::LiveSnapshot>())
{
    m_monitor.setFullScale(kIqFullScale);
    connect(&m_monitor, &txlin::LiveMonitor::snapshotReady, this,
            [this](const txlin::LiveMonitor::SnapshotPtr& snapshot) {
                if (m_views.isEmpty()) {
                    return;   // queued before the last view closed
                }
                const QString blocked = liveUnavailable();
                if (blocked.isEmpty()) {
                    m_live = snapshot;
                } else {
                    auto none = std::make_shared<txlin::LiveSnapshot>();
                    none->sequence = snapshot->sequence;
                    none->reason = blocked.toStdString();
                    m_live = std::move(none);
                }
                if (m_recordingSlot && m_live->keyed && m_live->state == txlin::LiveState::Valid
                    && !m_controller.running()) {
                    noteRunSetup();
                    m_recording.addVoice(*m_live);
                }
                emit liveChanged();
                noteAntennas();
                // Frequency, mode, filter and panadapter all move underneath.
                updateLiveConfig();
            });

    m_controller.setKeyRequest([this](bool on) { return key(on); });
    m_controller.setTelemetryProvider([this] { return telemetry(); });
    connect(&m_controller, &txlin::TxLinearityController::refused, this,
            [this](const QString& message) {
                m_refusal = message;
                updateDiagnostic();
            });
    connect(&m_controller, &txlin::TxLinearityController::aborted, this,
            [this](txlin::AbortReason, const QString& text) {
                m_refusal = m_radioRefusal.isEmpty() ? text : text + QStringLiteral(". ") + m_radioRefusal;
                updateDiagnostic();
            });
    connect(&m_controller, &txlin::TxLinearityController::runStateChanged, this, [this](bool running) {
        if (running) {
            m_countdown->start();
        } else {
            m_runView = nullptr;
            m_runContext.reset();
        }
        updateActivity();
        updateDiagnostic();
    });
    connect(&m_controller, &txlin::TxLinearityController::progress, this, [this](int averages, int target) {
        m_diagnostic.averages = averages;
        m_diagnostic.targetAverages = target;
        updateDiagnostic();
    });
    connect(&m_controller, &txlin::TxLinearityController::resultReady, this,
            &TxLinearityModel::onResult);
    m_runTimer = new QTimer(this);
    m_runTimer->setInterval(100);
    connect(m_runTimer, &QTimer::timeout, this, &TxLinearityModel::sampleRun);
    m_countdown = new QTimer(this);
    m_countdown->setInterval(kCountdownMs);
    connect(m_countdown, &QTimer::timeout, this, [this] {
        checkTestContext();
        if (m_controller.running()) {
            updateDiagnostic();
        } else {
            m_countdown->stop();
        }
    });

    m_powerChoice = TxLinearitySettings::load().powerSource;
    // The Power Genius XL and the Tuner Genius XL: their own connection, which
    // is faster and has their peak, and the radio's relay while that is silent.
    AmpModel& amp = m_radio.amplifier();
    TunerModel& tuner = m_radio.tunerModel();
    const auto followAmp = [this, &amp] {
        if (!amp.present() && !amp.hasDirectConnection()) {
            removePowerDevice(kPgxl);
            return;
        }
        const QString model = amp.modelName();
        const bool genius = model.isEmpty() || model == QLatin1String("PowerGeniusXL");
        setPowerDevice({kPgxl, genius ? QStringLiteral("PGXL") : model, PowerKind::Amplifier});
    };
    const auto followTuner = [this, &tuner] {
        if (tuner.isPresent()) {
            setPowerDevice({kTgxl, QStringLiteral("TGXL"), PowerKind::Tuner});
        } else {
            removePowerDevice(kTgxl);
        }
    };
    connect(&amp, &AmpModel::presenceChanged, this, followAmp);
    connect(&tuner, &TunerModel::presenceChanged, this, followTuner);
    followAmp();
    followTuner();
    connect(&amp, &AmpModel::directMetersChanged, this, [this, &amp, followAmp](float watts, float, float peak) {
        followAmp();
        if (!amp.hasDirectConnection()) {
            return;   // the zero it leaves behind is no reading
        }
        m_ampDirectAtMs = QDateTime::currentMSecsSinceEpoch();
        reportPower(kPgxl, watts, kPgxlWatts, peak);
    });
    connect(&tuner, &TunerModel::metersChanged, this, [this](float watts, float, float peak, float) {
        m_tunerDirectAtMs = QDateTime::currentMSecsSinceEpoch();
        reportPower(kTgxl, watts, tunerScaleWatts(), peak);
    });
    connect(&m_radio.meterModel(), &MeterModel::ampMetersChanged, this, [this, &amp](float watts) {
        const bool direct = amp.hasDirectConnection()
            && QDateTime::currentMSecsSinceEpoch() - m_ampDirectAtMs <= kDirectFreshMs;
        if (!direct && m_radio.meterModel().hasAmpPower() && amp.present()) {
            reportPower(kPgxl, watts, kPgxlWatts);
        }
    });
    connect(&m_radio.meterModel(), &MeterModel::tgxlMetersChanged, this, [this, &tuner](float watts, float) {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const bool direct = tuner.hasDirectConnection() && now - m_tunerDirectAtMs <= kDirectFreshMs;
        // It also comes for the SWR alone, with the power of before.
        const bool current = now - m_radio.meterModel().tgxlFwdPowerUpdatedAtMs() <= MeterModel::kTxMeterStaleMs;
        if (!direct && current && tuner.isPresent()) {
            reportPower(kTgxl, watts, tunerScaleWatts());
        }
    });

    const TransmitModel& tx = m_radio.transmitModel();
    for (auto signal : {&TransmitModel::transmittingChanged, &TransmitModel::tuneChanged}) {
        connect(&tx, signal, this, &TxLinearityModel::updateKeyed);
    }
    connect(&tx, &TransmitModel::tuneChanged, this, [this](bool on) {
        // Not our own stop: that clears m_keyedByUs first.
        if (!on && m_keyedByUs) {
            m_controller.noteTransmitEnded();
        } else if (on && !m_keyedByUs) {
            // Ahead of the TUNE command itself, which goes out after this.
            giveTuneModeBack();
        }
    });
    connect(&tx, &TransmitModel::controlRequested, this, [this](const TransmitControlRequest& request) {
        if (request.field == TransmitControlRequest::Field::TuneMode) {
            onTuneModeRequested(std::get<QString>(request.value));
        }
    });
    connect(&tx, &TransmitModel::stateChanged, this, &TxLinearityModel::onTuneModeReported);
    connect(&m_radio, &RadioModel::localTuneStopUnheld, this, [this] {
        if (m_keyedByUs) {
            stopTwoToneTest();   // the operator pressed the lit TUNE button
        }
    });
    connect(&m_radio, &RadioModel::aboutToDisconnect, this, [this] {
        // While the radio can still be told to unkey and to forget two tones.
        const bool settled = m_tuneModeGivenBack && !m_controller.running();
        m_controller.stopRun(txlin::AbortReason::OperatorStop);
        finishRun();
        if (settled) {
            setOwedTuneMode(QString());
        }
        m_awaitedInput.clear();
        dropFeedback(QString());
        returnReceiver(/*leaving=*/true);
    });
    connect(&tx, &TransmitModel::pttBlocked, this, [this](const QString& why) { m_radioRefusal = why; });
    connect(&m_radio, &RadioModel::interlockNotificationRequested, this,
            [this](const QString& why) { m_radioRefusal = why; });
    connect(&tx, &TransmitModel::apdStateChanged, this, &TxLinearityModel::updateDiagnostic);
    connect(&tx, &TransmitModel::apdSamplerChanged, this, &TxLinearityModel::updateDiagnostic);
    connect(&tx, &TransmitModel::stateChanged, this, &TxLinearityModel::refresh);
    connect(&tx, &TransmitModel::tunePowerChanged, this, &TxLinearityModel::updateDiagnostic);
    connect(&m_radio, &RadioModel::radioTransmittingChanged, this, [this] {
        updateKeyed();
        placeReceiver();
        // Both wait for the end of a transmission.
        if (m_borrowed && !m_target && m_awaitedInput.isEmpty()) {
            returnReceiver();
        }
        startFeedbackByItself();
    });
    // Ahead of the RF where possible: a local key-on, and the radio's own notice
    // of a key at its jacks.
    connect(&m_radio, &RadioModel::ownInterlockStateReported, this, [this](const QString& state) {
        m_keyRequested = state == QLatin1String("PTT_REQUESTED");
        placeReceiver();
    });
    for (auto signal : {&TransmitModel::transmittingChanged, &TransmitModel::tuneChanged}) {
        connect(&tx, signal, this, &TxLinearityModel::placeReceiver);
    }
    m_restTimer = new QTimer(this);
    m_restTimer->setSingleShot(true);
    m_restTimer->setObjectName(QStringLiteral("restTimer"));
    connect(m_restTimer, &QTimer::timeout, this, [this] {
        if (m_restForNoise && m_listening) {
            m_noiseFrom = noiseInput();
            m_noiseMisses = 0;
        }
        restReceiver();
    });
    m_startDeadline = new QTimer(this);
    m_startDeadline->setSingleShot(true);
    m_startDeadline->setInterval(kStartMs);
    m_startDeadline->setObjectName(QStringLiteral("startDeadline"));
    connect(m_startDeadline, &QTimer::timeout, this, [this] {
        cancelStart(tr("No signal from %1: nothing was transmitted").arg(feedbackInput()));
    });
    m_noiseDeadline = new QTimer(this);
    m_noiseDeadline->setSingleShot(true);
    m_noiseDeadline->setObjectName(QStringLiteral("noiseDeadline"));
    m_noiseDeadline->setInterval(kNoiseDeadlineMs);
    connect(m_noiseDeadline, &QTimer::timeout, this, [this] {
        m_noiseLeftSec = 0.0;
        if (!m_take.recording()) { restReceiver(); }   // nothing came: no use in waiting longer
    });
    connect(&m_radio, &RadioModel::sliceAdded, this, &TxLinearityModel::watchSlice);
    connect(&m_radio, &RadioModel::capabilitiesChanged, this, &TxLinearityModel::refresh);
    connect(&m_radio, &RadioModel::connectionStateChanged, this, [this](bool connected) {
        if (!connected) {
            cancelStart(QString());
            m_controller.stopRun(txlin::AbortReason::TransmitEnded);
            dropFeedback(QString());
            // Still stored if it was not given back: the next connection does it.
            m_borrowed.reset();
            m_restTimer->stop();
            m_keyRequested = false;
            m_owedReceiverSerial.reset();
            m_awaitedInput.clear();
            m_askedAntenna.clear();
            m_askedFullDuplex.reset();
            m_freeing.reset();
            m_cleared.reset();
            m_freeAskedAgain = false;
            m_freeingDeadline->stop();
            m_askedDeadline->stop();
            m_feedbackTried = false;
            clearTestResults();
            // What is owed stays stored, for the next connection to this radio.
            m_owedSerial.reset();
            m_owedTuneMode.clear();
        }
        refresh();
    });
    m_askedDeadline = new QTimer(this);
    m_askedDeadline->setSingleShot(true);
    m_askedDeadline->setInterval(kAskMs);
    m_askedDeadline->setObjectName(QStringLiteral("askedDeadline"));
    connect(m_askedDeadline, &QTimer::timeout, this, &TxLinearityModel::onAntennaOverdue);
    m_freeingDeadline = new QTimer(this);
    m_freeingDeadline->setSingleShot(true);
    m_freeingDeadline->setInterval(3000);
    connect(m_freeingDeadline, &QTimer::timeout, this, [this] {
        m_freeing.reset();   // what is still there now is somebody's
        onFreeing();
    });
    connect(&m_radio.daxIqModel(), &DaxIqModel::streamChanged, this, [this](int channel) {
        if (m_freeing && m_freeing->channel == channel) { onFreeing(); }
    });
    connect(&m_radio, &RadioModel::panadapterAdded, this, [this](PanadapterModel* pan) {
        // After connecting, the radio tells antenna and slice in any order.
        if (pan) {
            connect(pan, &PanadapterModel::rxAntennaChanged, this, [this] {
                loadOwedReceiver();
                // The way back, reported after the last request was given up.
                if (m_owedReceiverSerial == m_radio.serial()) { settleOwedReceiver(); }
            });
        }
        loadOwedReceiver();
        startFeedbackByItself();
        emit feedbackChanged();
    });
    connect(&m_radio, &RadioModel::panadapterRemoved, this, [this](const QString& panId) {
        if (m_target && m_target->panId == panId) {
            dropFeedback(tr("Panadapter closed"));
        }
        emit feedbackChanged();
    });
    // After the timers: an antenna still owed is asked for here.
    for (SliceModel* slice : m_radio.slices()) { watchSlice(slice); }
    refresh();
}

TxLinearityModel::~TxLinearityModel()
{
    m_controller.stopRun(txlin::AbortReason::OperatorStop);
    m_monitor.setRunning(false);
    releaseFeedback();
}

qint64 TxLinearityModel::epochMs() const
{
    return m_clock ? m_clock() : QDateTime::currentMSecsSinceEpoch();
}

void TxLinearityModel::setStepped(std::function<qint64()> clock)
{
    m_clock = std::move(clock);
    m_monitor.setStepped();
    m_controller.setStepped(m_clock);
}

void TxLinearityModel::step(double elapsedSec)
{
    if (m_controller.running()) {
        m_controller.step();
        updateDiagnostic();
    }
    checkTestContext();
    updateLiveConfig();
    if (m_recordingSlot) {
        sampleRun();
    }
    m_monitor.step(epochMs(), elapsedSec);
}

// ── Views and activity ─────────────────────────────────────────────────────

void TxLinearityModel::setViewVisible(QObject* view, bool visible)
{
    if (visible == m_views.contains(view)) {
        return;
    }
    if (visible) {
        m_feedbackTried = m_feedbackTried && active();
        m_views.insert(view, connect(view, &QObject::destroyed, this,
                                     [this, view] { setViewVisible(view, false); }));
    } else {
        disconnect(m_views.take(view));
        if (m_views.isEmpty() || (m_startWaiting && view == m_startView)) {
            cancelStart(QString());
        }
        if (m_views.isEmpty() || view == m_runView) {
            // The Stop button is gone with the view.
            m_controller.stopRun(txlin::AbortReason::OperatorStop);
        }
        if (m_views.isEmpty()) {
            finishRun();
        }
    }
    updateActivity();
    updateDiagnostic();   // the slice may have moved while nobody looked
}

void TxLinearityModel::refresh()
{
    loadOwedTuneMode();
    loadOwedReceiver();
    restoreIqRate();
    const bool supported = m_radio.isConnected() && m_radio.hasDaxStreams()
        && !m_radio.backendCapabilities().daxIqSampleRates.isEmpty();
    if (!supported) {
        setFeedback(FeedbackState::Unsupported,
                    m_radio.isConnected()
                        ? tr("This radio cannot hear its own transmitter")
                        : tr("Connect a radio"));
    } else if (m_feedback.state == FeedbackState::Unsupported) {
        setFeedback(FeedbackState::NotSetUp,
                    kChooseInput());
    }
    updateActivity();
    updateDiagnostic();
}

void TxLinearityModel::updateActivity()
{
    startFeedbackByItself();
    if (active() && m_target && !m_capture) {
        acquireFeedback();
    } else if (!active() && (m_borrowed || !m_awaitedInput.isEmpty())) {
        // The operator's receiver goes back; the choice is kept.
        m_awaitedInput.clear();
        dropFeedback(tr("Paused"));
        returnReceiver();
    } else if (!active() && m_capture) {
        releaseFeedback();
        setFeedback(FeedbackState::NotSetUp,
                    tr("Paused"));
    }
    // Live pauses during the test; both use the same feedback.
    m_monitor.setRunning(!m_views.isEmpty() && !m_controller.running());
    updateLiveConfig();
    updateKeyed();
    placeReceiver();
}

void TxLinearityModel::updateKeyed()
{
    const TransmitModel& tx = m_radio.transmitModel();
    // A tune carrier is not the operator's voice.
    const bool keyed = m_radio.txOwnedByUs() && !tx.isTuning()
        && (tx.isTransmitting() || m_radio.isRadioTransmitting());
    m_monitor.setKeyed(keyed);
    // The end of a tune is reported before the end of its transmission.
    const bool tuned = m_tuneOnAir;
    m_tuneOnAir = tx.isTuning() || (m_tuneOnAir && (tx.isTransmitting() || m_radio.isRadioTransmitting()));
    if (tuned && !m_tuneOnAir) { m_tuneUntilMs = epochMs() + (m_radio.isWan() ? kSwitchWanMs : kSwitchMs); }
    const bool voice = keyed && !m_tuneOnAir;
    if (std::exchange(m_voiceKeyed, voice) != voice) {
        emit voiceKeyedChanged(voice);
    }
}

// A tune carrier is no noise either, until the RF is down and its last samples
// have arrived.
bool TxLinearityModel::tuneHeard() const
{
    return m_tuneOnAir || m_radio.isRadioUnkeying() || epochMs() < m_tuneUntilMs;
}

void TxLinearityModel::holdForTake(bool on)
{
    if (on == m_heldForTake) {
        return;
    }
    if (on && !m_target && m_awaitedInput.isEmpty()) {
        m_feedbackTried = false;   // the operator asks for it now
    }
    m_heldForTake = on;
    updateActivity();
}

void TxLinearityModel::holdForPredistortion(bool on)
{
    if (on == m_heldForPredistortion) {
        return;
    }
    if (on && !m_target && m_awaitedInput.isEmpty()) {
        m_feedbackTried = false;   // the operator asks for it now
    }
    m_heldForPredistortion = on;
    m_tapGap = false;
    updateActivity();
    updateDiagnostic();
}

std::optional<double> TxLinearityModel::carrierOffsetHz() const
{
    const SliceModel* slice = m_radio.txSlice();
    if (m_feedback.state != FeedbackState::Connected || !m_feedbackPan || !slice) {
        return std::nullopt;
    }
    return carrierHz(*slice) - m_feedbackPan->centerMhz() * 1e6;
}

QString TxLinearityModel::takeProblem() const
{
    const SliceModel* slice = m_radio.txSlice();
    if (m_feedback.state == FeedbackState::Unsupported) {
        return m_feedback.text;
    }
    if (!slice) {
        return tr("Choose a transmit slice");
    }
    if (isCwMode(slice->mode())) {
        return tr("CW cannot be recorded on air");
    }
    if (m_controller.running()) {
        return tr("Stop the two-tone test first");
    }
    if (m_feedback.state == FeedbackState::NotSetUp) {
        if (isFreeingAny()) {
            return {};   // starts as soon as the radio frees the channel
        }
        return m_radio.isRadioTransmitting() ? tr("Stop transmitting, then press REC")
            : m_feedback.text == kChooseInput() || m_feedback.text == tr("Paused")
                ? tr("Choose a sampler input in Tools, TX Linearity") : m_feedback.text;
    }
    return m_feedbackPan && !passband() ? tr("Center the panadapter on your frequency") : QString();
}

// ── Live ───────────────────────────────────────────────────────────────────

QString TxLinearityModel::liveUnavailable() const
{
    if (!m_radio.isConnected()) {
        return tr("Connect a radio");
    }
    if (!m_radio.txSlice()) {
        return tr("Choose a transmit slice");
    }
    if (m_feedback.state != FeedbackState::Connected) {
        return m_feedback.state == FeedbackState::NotSetUp
            ? tr("Choose a sampler input") : m_feedback.text;
    }
    return passband() ? QString()
                      : tr("Center the panadapter on your frequency");
}

std::optional<txlin::LivePassband> TxLinearityModel::passband() const
{
    const SliceModel* slice = m_radio.txSlice();
    if (!slice) {
        return std::nullopt;
    }
    const TransmitModel& tx = m_radio.transmitModel();
    const double low = tx.txFilterLow();
    const double high = std::max(low + 100.0, double(tx.txFilterHigh()));
    const QString mode = slice->mode();

    txlin::LivePassband out;
    out.mode = isCwMode(mode) ? txlin::LiveMode::Cw
        : isFm(mode)          ? txlin::LiveMode::Fm
        : isDoubleSideband(mode) ? txlin::LiveMode::Am
        : isVoiceMode(mode)   ? txlin::LiveMode::Voice
                              : txlin::LiveMode::Digital;
    if (!m_feedbackPan) {
        return std::nullopt;
    }
    out.carrierHz = carrierHz(*slice) - m_feedbackPan->centerMhz() * 1e6;
    if (out.mode == txlin::LiveMode::Cw) {
        out.lowHz = -kCwHalfWidthHz;
        out.highHz = kCwHalfWidthHz;
    } else if (out.mode == txlin::LiveMode::Fm) {
        out.highHz = slice->fmDeviation() + kFmAudioHz;   // Carson's rule
        out.lowHz = -out.highHz;
    } else if (out.mode == txlin::LiveMode::Am) {
        out.lowHz = -high;
        out.highHz = high;
    } else if (isLowerSideband(mode)) {
        out.lowHz = -high;
        out.highHz = -low;
    } else {
        out.lowHz = low;
        out.highHz = high;
    }
    out.lowHz += out.carrierHz;
    out.highHz += out.carrierHz;
    // Room for the filter plus the first stretch outside it on both sides.
    const double usable = 0.45 * (m_feedback.sampleRateHz > 0 ? m_feedback.sampleRateHz : kIqRate) - 1500.0;
    if (out.lowHz < -usable || out.highHz > usable) {
        return std::nullopt;
    }
    return out;
}

QString TxLinearityModel::conditions() const
{
    const SliceModel* slice = m_radio.txSlice();
    const TransmitModel& tx = m_radio.transmitModel();
    return QStringLiteral("%1|%2|%3|%4|%5")
        .arg(m_target ? m_target->panId + m_target->antenna : QString(),
             slice ? slice->txAntenna() : QString(), slice ? slice->mode() : QString())
        .arg(slice ? qRound64(carrierHz(*slice)) : 0)
        .arg(tx.rfPower());
}

// Noise samples taken here hold for any frequency and mode inside the capture,
// so for as long as its center stays.
QString TxLinearityModel::noiseInput() const
{
    const PanadapterModel* pan = m_target ? m_radio.panadapter(m_target->panId) : nullptr;
    return pan ? QStringLiteral("%1|%2|%3").arg(m_target->panId, m_target->antenna)
                     .arg(qRound64(pan->centerMhz() * 1e6))
               : QString();
}

void TxLinearityModel::updateLiveConfig()
{
    txlin::LiveConfig config;
    if (m_feedback.state == FeedbackState::Connected) {
        if (const auto pass = passband()) {
            config.source = txlin::LiveSource::RadioOutput;
            config.passband = *pass;
            config.input = noiseInput().toStdString();
            config.conditions = conditions().toStdString() + '|' + std::to_string(m_runNumber);
        }
    }
    if (config != m_liveConfig) {
        m_liveConfig = config;
        m_monitor.setConfig(config);
    }
}

// ── Feedback ───────────────────────────────────────────────────────────────

void TxLinearityModel::setFeedback(FeedbackState state, const QString& text)
{
    if (m_feedback.state == state && m_feedback.text == text) {
        return;
    }
    m_feedback.state = state;
    m_feedback.text = text;
    m_feedback.antenna = m_target ? m_target->antenna : QString();
    if (state != FeedbackState::Connected) {
        m_feedback.sampleRateHz = 0;
    }
    emit feedbackChanged();
    updateDiagnostic();
}

QList<TxLinearityModel::FeedbackChoice> TxLinearityModel::feedbackChoices() const
{
    const SliceModel* slice = m_radio.txSlice();
    const QString txAntenna = slice ? slice->txAntenna() : QString();
    QStringList inputs = slice ? slice->rxAntennaList() : QStringList();
    for (const PanadapterModel* pan : m_radio.panadapters()) {
        inputs += pan->antList();
        inputs += pan->rxAntenna();
    }
    inputs.removeAll(QString());
    inputs.removeDuplicates();

    QList<FeedbackChoice> out;
    for (const QString& input : std::as_const(inputs)) {
        FeedbackChoice choice;
        choice.antenna = input;
        choice.transmitAntenna = input == txAntenna;
        // Of several, one that is free, then the one the operator transmits on.
        int best = -1;
        for (const PanadapterModel* pan : m_radio.panadapters()) {
            const bool ours = m_target && m_target->panId == pan->panId();
            if (pan->rxAntenna() != input
                || (!ours && slice && pan->panId() != slice->panId()
                    && !hearsCarrier(pan->centerMhz(), *slice))) {
                continue;
            }
            const bool free = ours || !isTaken(*pan);
            const int rank = (ours ? 4 : 0) + (free ? 2 : 0) + (slice && pan->panId() == slice->panId() ? 1 : 0);
            if (rank <= best) {
                continue;
            }
            best = rank;
            choice.panId = pan->panId();
            choice.blocked = free ? QString()
                : tr("IQ channel %1 is in use on %2")
                      .arg(pan->daxiqChannel()).arg(input);
        }
        out.append(choice);
    }
    return out;
}

QStringList TxLinearityModel::transmitOutputs() const
{
    const SliceModel* slice = m_radio.txSlice();
    QStringList out = slice ? slice->txAntennaList() : QStringList();
    if (const QString now = transmitOutput(); !now.isEmpty() && !out.contains(now)) {
        out.prepend(now);
    }
    return out;
}

QString TxLinearityModel::transmitOutput() const
{
    const SliceModel* slice = m_radio.txSlice();
    return slice ? slice->txAntenna() : QString();
}

bool TxLinearityModel::transmitting() const
{
    return m_radio.isRadioTransmitting();
}

bool TxLinearityModel::chooseTransmitOutput(const QString& antenna)
{
    SliceModel* slice = m_radio.txSlice();
    if (!slice || m_controller.running() || m_radio.isRadioTransmitting()
        || !transmitOutputs().contains(antenna)) {
        return false;
    }
    slice->setTxAntenna(antenna);
    checkTestContext();
    noteAntennas();
    return true;
}

// The antennas change elsewhere in the app and at the radio too.
void TxLinearityModel::noteAntennas()
{
    const QStringList now = transmitOutputs() + QStringList{transmitOutput(),
        m_radio.isRadioTransmitting() ? QStringLiteral("on the air") : QString()};
    if (now != m_knownAntennas) {
        m_knownAntennas = now;
        emit feedbackChanged();
    }
}

bool TxLinearityModel::chooseFeedbackInput(const QString& antenna)
{
    const QList<FeedbackChoice> choices = feedbackChoices();
    const auto it = std::find_if(choices.cbegin(), choices.cend(),
                                 [&](const FeedbackChoice& c) { return c.antenna == antenna; });
    const SliceModel* slice = m_radio.txSlice();
    if (it == choices.cend() || !slice || m_controller.running() || m_radio.isRadioTransmitting()
        || m_feedback.state == FeedbackState::Unsupported) {
        return false;
    }
    PanadapterModel* pan = m_radio.panadapter(it->panId.isEmpty() ? slice->panId() : it->panId);
    if (!pan) {
        return false;
    }
    {
        // From one input to the next without a stop at the operator's antenna.
        const QScopedValueRollback<bool> keep(m_keepReceiver, m_borrowed && m_borrowed->panId == pan->panId());
        m_awaitedInput.clear();
        dropFeedback(QString());
        if (!m_keepReceiver) {
            returnReceiver();
        }
    }
    m_feedbackDeclined = false;
    m_feedbackTried = true;
    m_chosenInput = antenna;
    if (!m_freeing) {
        m_freeAskedAgain = false;   // a new choice may ask the radio again
    }
    if (isTaken(*pan)) {
        return connectFeedback(pan->panId());   // says why it cannot
    }
    if (!isFreeing(*pan) && isLeftover(*pan)) {
        clearLeftover(pan);
    }
    borrowReceiver(pan, antenna);
    const bool asked = !m_askedAntenna.isEmpty() && m_askedPan == pan->panId();
    if (!asked && pan->rxAntenna() != antenna) {
        m_chosenInput.clear();
        returnReceiver();
        setFeedback(FeedbackState::NotSetUp, tr("Could not switch to %1").arg(antenna));
        return false;
    }
    m_awaitedInput = antenna;
    m_awaitedPan = pan->panId();
    if (connectAwaited()) {
        return m_target.has_value();
    }
    m_askedDeadline->start();
    setFeedback(FeedbackState::Connecting, tr("Switching to %1").arg(antenna));
    return true;
}

// Two answers come from the radio, in any order: the receiver is on the input,
// and the IQ channel of the input before it is free.
bool TxLinearityModel::connectAwaited()
{
    const PanadapterModel* pan = m_awaitedInput.isEmpty() ? nullptr : m_radio.panadapter(m_awaitedPan);
    if (!pan || pan->rxAntenna() != m_awaitedInput || isFreeing(*pan)
        || (!m_askedAntenna.isEmpty() && m_askedPan == m_awaitedPan)) {
        return false;
    }
    m_awaitedInput.clear();
    connectFeedback(m_awaitedPan);
    return true;
}

// Ours until both the panadapter's channel and our stream are gone.
bool TxLinearityModel::isFreeing(const PanadapterModel& pan) const
{
    return m_freeing && m_freeing->panId == pan.panId()
        && (pan.daxiqChannel() == m_freeing->channel
            || m_radio.daxIqModel().stream(m_freeing->channel).exists);
}

bool TxLinearityModel::isFreeingAny() const
{
    const PanadapterModel* pan = m_freeing ? m_radio.panadapter(m_freeing->panId) : nullptr;
    return pan && isFreeing(*pan);
}

void TxLinearityModel::setOtherListener(LeaseSource source)
{
    m_otherLease = std::move(source);
}

std::shared_ptr<DaxIqChannelLease> TxLinearityModel::otherLease(const QString& panId) const
{
    return m_otherLease ? m_otherLease(panId) : nullptr;
}

std::shared_ptr<DaxIqChannelLease> TxLinearityModel::lease(const QString& panId) const
{
    return m_capture && m_target && m_target->panId == panId && m_lease && m_lease->isHeld() ? m_lease : nullptr;
}

std::optional<QString> TxLinearityModel::awayFrom(const QString& panId) const
{
    const PanadapterModel* pan = m_radio.panadapter(panId);
    if (!pan) { return std::nullopt; }
    if (m_borrowed && m_borrowed->panId == panId) {
        const bool away = m_borrowed->antenna != m_borrowed->input
            && (m_borrowed->there || pan->rxAntenna() == m_borrowed->input);
        return away ? std::optional(m_borrowed->antenna) : std::nullopt;
    }
    // Given up, and still on its way back.
    return m_askedPan == panId && !m_askedAntenna.isEmpty() && pan->rxAntenna() != m_askedAntenna
        ? std::optional(m_askedAntenna) : std::nullopt;
}

bool TxLinearityModel::isTaken(const PanadapterModel& pan) const
{
    const int channel = pan.daxiqChannel();
    const DaxIqModel& iq = m_radio.daxIqModel();
    // Given back a moment ago, and nobody receives it.
    const bool givenBack = m_freeing && m_freeing->panId == pan.panId() && m_freeing->back == channel
        && !iq.stream(channel).exists && !iq.createPending(channel) && !m_radio.panHasIqStream(pan.panId(), channel);
    return channel != 0 && !otherLease(pan.panId()) && !isLeftover(pan) && !givenBack
        && !(m_freeing && m_freeing->panId == pan.panId() && m_freeing->channel == channel);
}

// What the panadapter is to be set to after use.
int TxLinearityModel::operatorsChannel(const PanadapterModel& pan) const
{
    const int now = pan.daxiqChannel();
    const bool freeing = m_freeing && m_freeing->panId == pan.panId();
    if (now != 0 && now != TxLinearitySettings::load().daxChannel && !(freeing && now == m_freeing->channel)) {
        return now;
    }
    if (m_cleared && m_cleared->panId == pan.panId()) { return m_cleared->channel; }
    return freeing ? m_freeing->back : 0;
}

void TxLinearityModel::awaitFreed(PanadapterModel* pan, int channel)
{
    disconnect(m_freeingConn);
    m_freeAskedAgain = false;
    m_freeing = Freeing{pan->panId(), channel};
    m_freeingDeadline->start();
    m_freeingConn = connect(pan, &PanadapterModel::daxiqChannelChanged, this, [this] {
        if (m_freeing) { onFreeing(); }
    });
}

// A channel set on the panadapter without anybody's stream: left there by an
// earlier session. Asked for once; what stays is respected.
bool TxLinearityModel::isLeftover(const PanadapterModel& pan) const
{
    const int channel = pan.daxiqChannel();
    return channel != 0 && !m_freeAskedAgain
        && !m_radio.daxIqModel().stream(channel).exists && !m_radio.daxIqModel().createPending(channel)
        && !m_radio.panHasIqStream(pan.panId(), channel);
}

void TxLinearityModel::clearLeftover(PanadapterModel* pan)
{
    qCInfo(lcTransmit) << "TX linearity: clearing IQ channel" << pan->daxiqChannel() << "left on pan" << pan->panId();
    if (pan->daxiqChannel() != TxLinearitySettings::load().daxChannel) {  // else it was this check
        m_cleared = Freeing{pan->panId(), pan->daxiqChannel()};
    }
    awaitFreed(pan, pan->daxiqChannel());
    m_freeAskedAgain = true;
    m_radio.requestPanIqBinding(pan, 0);
}

void TxLinearityModel::onFreeing()
{
    PanadapterModel* pan = m_freeing ? m_radio.panadapter(m_freeing->panId) : nullptr;
    if (pan && !m_freeAskedAgain && m_freeing->channel != m_freeing->back
        && pan->daxiqChannel() == m_freeing->channel
        && !m_radio.daxIqModel().stream(m_freeing->channel).exists) {
        m_freeAskedAgain = true;   // the stream is gone and the channel stayed
        m_radio.requestPanIqBinding(pan, m_freeing->back);
    }
    connectAwaited();
    startFeedbackByItself();
    emit feedbackChanged();
}

// Transmit on one antenna, listen on another: the radio's full duplex. The
// receiver goes to the input now, for the noise there, and after that only while
// this station transmits. What it hears there is the operator's own voice, so it
// is silent for that time.
void TxLinearityModel::borrowReceiver(PanadapterModel* pan, const QString& input)
{
    const SliceModel* tx = m_radio.txSlice();
    const bool own = tx && tx->txAntenna() == input;
    Borrowed b = m_borrowed.value_or(Borrowed{pan->panId(), {}, ownAntenna(*pan), false, {}});
    b.input = input;
    b.own = own;
    b.there = true;
    m_restTimer->stop();
    m_noiseLeftSec = own ? 0.0 : kNoiseSec;
    if (m_capture && !own) { m_noiseDeadline->start(); }   // else when the samples are asked for
    const bool duplex = m_askedFullDuplex.value_or(m_radio.fullDuplexEnabled());
    const bool turnOn = !own && !duplex && m_radio.backendCapabilities().hasFullDuplex;
    const bool turnOff = own && b.fullDuplex;
    b.fullDuplex = (b.fullDuplex || turnOn) && !turnOff;
    QList<int> unmute;
    if (own) {
        unmute = std::exchange(b.muted, {});
    } else {
        addAudible(b.muted);
    }
    const bool changed = b.fullDuplex || !b.muted.isEmpty() || b.antenna != input;
    m_borrowed = changed ? std::optional(b) : std::nullopt;
    storeOwedReceiver();   // first: a crash after this can still be put right

    for (int id : std::as_const(b.muted)) {
        if (SliceModel* slice = m_radio.slice(id)) { slice->setAudioMute(true); }
    }
    if (!askAntenna(pan, input)) {
        qCWarning(lcTransmit) << "TX linearity: the radio takes no antenna for" << pan->panId();
    }
    if (turnOn || turnOff) {
        askFullDuplex(turnOn);
    }
    unmuteAgain(unmute);
}

// The one the operator listens on. A panadapter that still has to come back from
// an input is not on it.
QString TxLinearityModel::ownAntenna(const PanadapterModel& pan) const
{
    if (m_askedPan == pan.panId() && !m_askedAntenna.isEmpty()) {
        return m_askedAntenna;
    }
    const QJsonObject owed = TxLinearitySettings::owedReceiver(m_radio.settingsScope());
    const QString antenna = owed[QStringLiteral("antenna")].toString();
    return !antenna.isEmpty() && owed[QStringLiteral("pan")].toString() == pan.panId()
            && owed[QStringLiteral("input")].toString() == pan.rxAntenna()
        ? antenna : pan.rxAntenna();
}

void TxLinearityModel::addAudible(QList<int>& ids) const
{
    for (const SliceModel* slice : m_radio.slices()) {
        if (!slice->audioMute() && !ids.contains(slice->sliceId())) {
            ids.append(slice->sliceId());
        }
    }
}

bool TxLinearityModel::onOwnAir() const
{
    const TransmitModel& tx = m_radio.transmitModel();
    return tx.isTransmitting() || tx.isTuning() || (m_radio.txOwnedByUs()
        && (m_keyRequested || m_radio.isRadioTransmitting() || m_radio.isRadioUnkeying()));
}

// On the input while this station transmits, on the operator's antenna otherwise.
void TxLinearityModel::placeReceiver()
{
    const SliceModel* slice = m_radio.txSlice();
    if (!m_borrowed || !m_target || !slice) {
        return;
    }
    const bool own = slice->txAntenna() == m_borrowed->input;
    PanadapterModel* pan = m_radio.panadapter(m_borrowed->panId);
    if (own != m_borrowed->own && pan && !onOwnAir() && !m_radio.isRadioTransmitting()) {
        // The transmit antenna became the input, or no longer is.
        borrowReceiver(pan, QString(m_borrowed->input));
        return;
    }
    if (own) {
        return;
    }
    // In full duplex another station on this radio would be heard as well.
    if (!m_borrowed->there && !onOwnAir() && !m_startWaiting) {
        if (m_radio.isRadioTransmitting()) { muteAudible(); } else { unmute(); }
    }
    if (onOwnAir() || m_startWaiting) {
        m_restTimer->stop();
        sendReceiver();
    } else if (m_borrowed->there && m_noiseLeftSec <= 0.0 && !m_take.recording() && !m_restTimer->isActive()) {
        // Not between the characters of CW. A digital mode leaves no pauses to
        // take the noise from, so it is taken after the transmission; so is that
        // of a new place of the panadapter.
        const auto pass = passband();
        m_restForNoise = pass && (pass->mode == txlin::LiveMode::Digital || m_noiseFrom != noiseInput());
        const int waitMs = m_restForNoise ? int(kNoiseSec * 1000.0)
            : pass && pass->mode == txlin::LiveMode::Cw ? kCwRestMs : 0;
        if (waitMs > 0) { m_restTimer->start(waitMs); } else { restReceiver(); }
    }
}

void TxLinearityModel::sendReceiver()
{
    PanadapterModel* pan = m_radio.panadapter(m_borrowed->panId);
    if (m_borrowed->there || !pan) {
        return;
    }
    m_borrowed->there = true;
    muteAudible();
    askAntenna(pan, QString(m_borrowed->input));
}

void TxLinearityModel::muteAudible()
{
    addAudible(m_borrowed->muted);
    storeOwedReceiver();   // first: a crash after this can still be put right
    for (int id : QList<int>(m_borrowed->muted)) {
        if (SliceModel* slice = m_radio.slice(id)) { slice->setAudioMute(true); }
    }
}

void TxLinearityModel::unmute()
{
    unmuteAgain(std::exchange(m_borrowed->muted, {}));
}

void TxLinearityModel::unmuteAgain(const QList<int>& ids)
{
    const QList<SliceModel*> all = m_radio.slices();
    for (int id : ids) {
        SliceModel* slice = m_radio.slice(id);
        // With ESC on by now, the main slice plays for both.
        const bool inEsc = slice && slice->isDiversityChild()
            && std::any_of(all.cbegin(), all.cend(), [slice](const SliceModel* other) {
                   return other->isDiversityParent() && other->escEnabled() && other->panId() == slice->panId();
               });
        if (slice && !inEsc) { slice->setAudioMute(false); }
    }
}

void TxLinearityModel::restReceiver()
{
    PanadapterModel* pan = m_borrowed ? m_radio.panadapter(m_borrowed->panId) : nullptr;
    if (!pan || !m_borrowed->there || onOwnAir() || m_startWaiting) {
        return;
    }
    if (!askAntenna(pan, QString(m_borrowed->antenna))) {
        m_restTimer->start(kAskMs);   // the radio takes nothing now
        return;
    }
    m_borrowed->there = false;
    m_listening = false;
    // What is stored stays: full duplex is owed until the input is given up, and
    // the mutes count only for a receiver that is found on the input.
    if (m_radio.isRadioTransmitting()) { return; }   // another station: when it ends
    unmute();
}

// Whether the samples come from the input: between transmissions they are the band.
bool TxLinearityModel::hearsInput()
{
    // What another station on this radio sends is neither the operator nor noise.
    const bool others = m_radio.isRadioTransmitting() && !m_radio.txOwnedByUs();
    const bool there = !m_borrowed || (m_borrowed->there && !others && m_askedAntenna.isEmpty() && m_feedbackPan
                                       && m_feedbackPan->rxAntenna() == m_borrowed->input);
    if (!there) {
        m_listening = false;
        return false;
    }
    if (!m_listening) {
        m_listening = true;
        // Samples from before the switch may still be under way.
        m_listenFromMs = m_borrowed ? epochMs() + (m_radio.isWan() ? kSwitchWanMs : kSwitchMs) : 0;
        m_take.gap();
        if (m_capture) { m_capture->noteGap(); }
        // Else it would forget the noise.
        if (m_radio.isRadioTransmitting() && !tuneHeard()) { m_monitor.noteGap(); }
    }
    return epochMs() >= m_listenFromMs;
}

void TxLinearityModel::watchSlice(SliceModel* slice)
{
    watchMute(slice);
    // What the test would transmit; a running one has its own watch.
    const auto moved = [this] {
        if (active() && !m_controller.running()) { updateDiagnostic(); }
    };
    connect(slice, &SliceModel::frequencyChanged, this, moved);
    connect(slice, &SliceModel::modeChanged, this, moved);
    connect(slice, &SliceModel::xitChanged, this, moved);
    connect(slice, &SliceModel::txSliceChanged, this, moved);
    connect(slice, &SliceModel::txSliceChanged, this, &TxLinearityModel::placeReceiver);
    connect(slice, &SliceModel::txSliceChanged, this, &TxLinearityModel::loadOwedReceiver);
    loadOwedReceiver();
    connect(slice, &SliceModel::txAntennaChanged, this, &TxLinearityModel::placeReceiver);
}

void TxLinearityModel::setBandPlan(const BandPlanManager* bandPlan)
{
    if (m_bandPlan) {
        disconnect(m_bandPlan, nullptr, this, nullptr);
    }
    m_bandPlan = bandPlan;
    if (m_bandPlan) {
        connect(m_bandPlan, &BandPlanManager::planChanged, this, &TxLinearityModel::updateDiagnostic);
    }
    updateDiagnostic();
}

// In full duplex every receiver that is not muted plays the operator's own
// voice, so none may join in during a transmission: not a new one, nor one that
// is unmuted.
void TxLinearityModel::watchMute(SliceModel* slice)
{
    connect(slice, &SliceModel::audioMuteChanged, this, [this, id = slice->sliceId()](bool muted) {
        if (!muted) { keepMuted(id); }
    }, Qt::QueuedConnection);
    QMetaObject::invokeMethod(this, [this, id = slice->sliceId()] { keepMuted(id); }, Qt::QueuedConnection);
}

void TxLinearityModel::keepMuted(int sliceId)
{
    const SliceModel* tx = m_radio.txSlice();
    SliceModel* slice = m_radio.slice(sliceId);
    if (!m_borrowed || (!m_borrowed->there && !m_radio.isRadioTransmitting()) || !slice || slice->audioMute()
        || (tx && tx->txAntenna() == m_borrowed->input)) {
        return;
    }
    if (!m_borrowed->muted.contains(sliceId)) {
        m_borrowed->muted.append(sliceId);   // unmuted again with the rest
        storeOwedReceiver();
    }
    slice->setAudioMute(true);
}

// Not in the middle of a transmission: the end of it calls again.
void TxLinearityModel::returnReceiver(bool leaving)
{
    if (!m_borrowed || !m_radio.isConnected() || m_radio.isTxSessionClosing()
        || (m_radio.isRadioTransmitting() && !leaving)) {
        return;
    }
    m_restTimer->stop();
    const Borrowed b = *m_borrowed;
    PanadapterModel* pan = m_radio.panadapter(b.panId);
    // What the radio reports decides: a request to go back may have been lost.
    // An antenna chosen elsewhere in the meantime is the operator's.
    const bool away = pan && b.antenna != b.input
        && (pan->rxAntenna() == b.input || (m_askedPan == b.panId && !m_askedAntenna.isEmpty()));
    if (away && !askAntenna(pan, b.antenna)) {
        return;   // the radio takes nothing now: still owed
    }
    m_borrowed.reset();
    if (b.fullDuplex) {
        askFullDuplex(false);
    }
    unmuteAgain(b.muted);
    settleOwedReceiver();   // else when the radio reports it
}

// Nothing is owed any more once the radio has confirmed all of it. The antenna
// is, for as long as the radio reports the receiver on the input.
void TxLinearityModel::settleOwedReceiver()
{
    if (m_borrowed || !m_askedAntenna.isEmpty() || m_askedFullDuplex) {
        return;
    }
    QJsonObject owed = TxLinearitySettings::owedReceiver(m_radio.settingsScope());
    const QString input = owed[QStringLiteral("input")].toString();
    const QString antenna = owed[QStringLiteral("antenna")].toString();
    const PanadapterModel* pan = m_radio.panadapter(owed[QStringLiteral("pan")].toString());
    if (pan && pan->rxAntenna() == input && !antenna.isEmpty() && antenna != input) {
        owed[QStringLiteral("fullDuplex")] = false;
        owed[QStringLiteral("muted")] = QJsonArray{};   // they are heard again
        TxLinearitySettings::setOwedReceiver(m_radio.settingsScope(), owed);
        return;
    }
    storeOwedReceiver();
}

void TxLinearityModel::storeOwedReceiver()
{
    QJsonObject owed;
    if (m_borrowed) {
        QJsonArray muted;
        for (int id : std::as_const(m_borrowed->muted)) { muted.append(id); }
        owed = {{QStringLiteral("pan"), m_borrowed->panId}, {QStringLiteral("input"), m_borrowed->input},
                {QStringLiteral("antenna"), m_borrowed->antenna},
                {QStringLiteral("fullDuplex"), m_borrowed->fullDuplex}, {QStringLiteral("muted"), muted}};
    }
    m_owedReceiverSerial = m_radio.serial();
    if (owed != TxLinearitySettings::owedReceiver(m_radio.settingsScope())) {
        TxLinearitySettings::setOwedReceiver(m_radio.settingsScope(), owed);
    }
}

void TxLinearityModel::loadOwedReceiver()
{
    if (!m_radio.isConnected() || m_radio.isTxSessionClosing() || m_owedReceiverSerial == m_radio.serial()
        || m_borrowed || !m_askedAntenna.isEmpty()) {
        return;
    }
    const QJsonObject owed = TxLinearitySettings::owedReceiver(m_radio.settingsScope());
    if (owed.isEmpty()) {
        m_owedReceiverSerial = m_radio.serial();
        return;
    }
    const SliceModel* slice = m_radio.txSlice();
    const PanadapterModel* pan = m_radio.panadapter(owed[QStringLiteral("pan")].toString());
    if (!pan && slice) {
        pan = m_radio.panadapter(slice->panId());
    }
    if (!slice || !pan || pan->rxAntenna().isEmpty()) {
        return;   // the radio is still telling
    }
    Borrowed b{pan->panId(), owed[QStringLiteral("input")].toString(), owed[QStringLiteral("antenna")].toString(),
               owed[QStringLiteral("fullDuplex")].toBool(), {}};
    for (const QJsonValue& id : owed[QStringLiteral("muted")].toArray()) { b.muted.append(id.toInt(-1)); }
    if (pan->rxAntenna() != b.input || b.antenna.isEmpty()) {
        m_owedReceiverSerial = m_radio.serial();
        if (b.fullDuplex && m_radio.fullDuplexEnabled()) {
            askFullDuplex(false);   // left between two transmissions
        }
        settleOwedReceiver();   // the antenna is the operator's
        return;
    }
    // It stays stored until the radio reports the antenna, and is asked for
    // again until then.
    m_borrowed = b;
    returnReceiver();
    m_borrowed.reset();
}

bool TxLinearityModel::askAntenna(PanadapterModel* pan, const QString& antenna)
{
    if (pan->rxAntenna() == antenna && (m_askedAntenna.isEmpty() || m_askedPan != pan->panId())) {
        return true;
    }
    disconnect(m_askedConn);
    m_askedTries = m_askedPan == pan->panId() && m_askedAntenna == antenna ? m_askedTries + 1 : 1;
    m_askedPan = pan->panId();
    m_askedAntenna = antenna;
    m_askedConn = connect(pan, &PanadapterModel::rxAntennaChanged, this, &TxLinearityModel::onAntennaReported);
    m_askedDeadline->start();
    if (m_radio.requestPanControl(pan, {PanControlField::ReceiveAntenna, antenna}) == ReceiveDispatch::Unsupported) {
        m_askedAntenna.clear();
        m_askedDeadline->stop();
        disconnect(m_askedConn);
        return false;
    }
    return true;
}

void TxLinearityModel::askFullDuplex(bool on)
{
    m_askedFullDuplex = on;
    m_radio.requestFullDuplex(on, this, [this, ask = ++m_fullDuplexAsk](const RadioControlReply& reply) {
        if (ask != m_fullDuplexAsk) {
            return;   // a newer request of ours answers
        }
        m_askedFullDuplex.reset();
        if (reply.kind != RadioControlReply::Kind::Accepted) {
            qCWarning(lcTransmit) << "TX linearity: full duplex refused" << reply.message;
            return;
        }
        settleOwedReceiver();
    });
}

void TxLinearityModel::onAntennaReported(const QString& antenna)
{
    // On the way back another antenna than the input is the operator's choice.
    const bool picked = m_borrowed ? !m_borrowed->there && antenna != m_borrowed->input : false;
    if (antenna != m_askedAntenna && !picked) {
        return;
    }
    if (picked) { m_borrowed->antenna = antenna; }
    m_askedAntenna.clear();
    m_askedDeadline->stop();
    disconnect(m_askedConn);
    settleOwedReceiver();   // the operator's receiver is back
    connectAwaited();
}

// Asked again a few times: a receiver must not stay on the input unnoticed.
void TxLinearityModel::onAntennaOverdue()
{
    PanadapterModel* pan = m_radio.panadapter(m_askedPan);
    if (pan && !m_askedAntenna.isEmpty()) {
        if (pan->rxAntenna() == m_askedAntenna) {
            onAntennaReported(QString(m_askedAntenna));   // it never left
            return;
        }
        if (m_askedTries < kAskTries && askAntenna(pan, QString(m_askedAntenna))) {
            return;
        }
    }
    const QString asked = std::exchange(m_askedAntenna, QString());
    disconnect(m_askedConn);
    m_askedFullDuplex.reset();
    if (asked.isEmpty()) {
        return;
    }
    qCWarning(lcTransmit) << "TX linearity: the radio did not report" << m_askedPan << "on" << asked;
    const QString failed = tr("Could not switch to %1").arg(asked);
    const bool toInput = !m_awaitedInput.isEmpty() || (m_borrowed && m_borrowed->there);
    m_awaitedInput.clear();
    m_chosenInput.clear();
    if (toInput) {
        dropFeedback(failed);
        returnReceiver();   // on the air: at the end of it
    } else {
        // Still owed, on disk: the next choice of an input or the next
        // connection takes it up.
        {
            const QScopedValueRollback<bool> keep(m_keepReceiver, true);
            dropFeedback(failed);
        }
        if (m_borrowed) {
            unmute();
            if (m_borrowed->fullDuplex) { askFullDuplex(false); }
            m_borrowed.reset();
            if (pan) { settleOwedReceiver(); }   // all but the antenna
        }
    }
    setFeedback(FeedbackState::NotSetUp, failed);
}

// Waits for a panadapter on the transmit antenna, a free channel and a pause.
// Over the internet the stream is too much to start unasked.
void TxLinearityModel::startFeedbackByItself()
{
    const SliceModel* slice = m_radio.txSlice();
    if (!active() || m_target || m_borrowed || isFreeingAny() || !m_awaitedInput.isEmpty() || m_feedbackTried || m_feedbackDeclined || !slice
        || m_feedback.state != FeedbackState::NotSetUp || (m_radio.isWan() && m_chosenInput.isEmpty())
        || m_radio.isRadioTransmitting() || (freeChannel() == 0 && !otherLease(slice->panId()))) {
        return;
    }
    if (!m_chosenInput.isEmpty()) {
        chooseFeedbackInput(m_chosenInput);
        return;
    }
    QString found;
    for (const FeedbackChoice& choice : feedbackChoices()) {
        if (choice.transmitAntenna && choice.blocked.isEmpty()) {
            found = choice.panId;
        }
    }
    PanadapterModel* pan = found.isEmpty() ? nullptr : m_radio.panadapter(found);
    if (pan && isLeftover(*pan)) {
        clearLeftover(pan);   // comes back here when the channel is free
    } else if (pan) {
        connectFeedback(found);
    }
}

bool TxLinearityModel::connectFeedback(const QString& panId)
{
    if (m_controller.running()) {
        return false;
    }
    m_feedbackDeclined = false;
    m_feedbackTried = true;
    dropFeedback(QString());
    if (m_feedback.state == FeedbackState::Unsupported) {
        return false;
    }
    const PanadapterModel* pan = m_radio.panadapter(panId);
    if (!pan) {
        return false;
    }
    if (isTaken(*pan)) {
        qCWarning(lcTransmit) << "TX linearity: pan" << panId << "is on IQ channel" << pan->daxiqChannel()
                              << "and its stream exists:" << m_radio.daxIqModel().stream(pan->daxiqChannel()).exists;
        setFeedback(FeedbackState::NotSetUp,
                    tr("IQ channel %1 is in use on %2")
                        .arg(pan->daxiqChannel()).arg(pan->rxAntenna()));
        return false;
    }
    m_target = FeedbackTarget{panId, pan->rxAntenna(), 0, 0};
    updateActivity();
    if (!m_target) {
        return false;
    }
    if (!active()) {
        setFeedback(FeedbackState::NotSetUp,
                    tr("Paused"));
    }
    return true;
}

int TxLinearityModel::freeChannel() const
{
    // The preferred one, else the highest: C-QUAM and WFM use channel 1. Some
    // radios have two channels only.
    const int channels = m_radio.capabilities().maxDaxIqChannels;
    const DaxIqModel& iq = m_radio.daxIqModel();
    for (int candidate : {TxLinearitySettings::load().daxChannel, 4, 3, 2, 1}) {
        if (candidate <= channels && !iq.stream(candidate).exists && !iq.createPending(candidate)) {
            return candidate;
        }
    }
    return 0;
}

bool TxLinearityModel::acquireFeedback()
{
    m_feedbackPan = m_radio.panadapter(m_target->panId);
    if (!m_feedbackPan || m_feedbackPan->rxAntenna() != m_target->antenna) {
        dropFeedback(tr("Choose the sampler input again"));
        return false;
    }
    DaxIqModel& iq = m_radio.daxIqModel();
    const RadioControlSession session = m_radio.controlSession();
    const QPointer<PanadapterModel> pan = m_feedbackPan;
    // Without `this`: Auto ESC may go on with the lease.
    const auto bind = [&radio = m_radio, session, pan](const QString& id, int channel) {
        return pan && pan->panId() == id && radio.controlSessionCurrent(session)
            && radio.panadapter(id) == pan
            && radio.requestPanIqBinding(pan, channel) != ReceiveDispatch::Unsupported;
    };
    const int operators = operatorsChannel(*m_feedbackPan);
    const auto take = [&] {
        m_target->previousRate = iq.requestedSampleRate(m_target->channel);
        if (m_iqRateDebt && m_iqRateDebt->channel == m_target->channel) {
            m_target->previousRate = m_iqRateDebt->rate;
            m_iqRateDebt.reset();
        }
        iq.setSampleRate(m_target->channel, iq.sampleRateForPreference(kIqRate));
        m_lease->rates = {m_target->previousRate, iq.sampleRateForPreference(kIqRate)};
        if (m_lease->acquire(m_target->panId, bind)) {
            m_lease->panChannel = operators;
            return true;
        }
        iq.setSampleRate(m_target->channel, m_target->previousRate);
        return false;
    };
    if (const auto other = otherLease(m_target->panId)) {
        // At the rate it has: another one would disturb what Auto ESC measured.
        discardLease();
        m_lease = other;
        m_target->channel = other->channel();
        if (m_cleared && m_cleared->panId == m_target->panId && m_lease->panChannel == 0) {
            m_lease->panChannel = m_cleared->channel;
        }
        listenToLease();
    } else if (!m_lease || !take()) {
        // The lease of the last time waits for its own stream's removal. Any other
        // use of that channel means taking a free one instead.
        m_target->channel = freeChannel();
        if (m_target->channel == 0) {
            dropFeedback(tr("All DAX IQ channels are in use"));
            return false;
        }
        makeLease();
        if (!take()) {
            dropFeedback(tr("Feedback did not start"));
            return false;
        }
    }
    m_panAntennaConn = connect(m_feedbackPan, &PanadapterModel::rxAntennaChanged, this,
                               [this](const QString& antenna) {
        // On an input that is the transmit antenna the receiver stays, so there
        // the other one is ours only while a request is under way.
        const bool ours = m_borrowed && (!m_borrowed->there
            || (antenna == m_borrowed->antenna && (!m_borrowed->own || !m_askedAntenna.isEmpty())));
        if (m_borrowed && !m_borrowed->there && m_askedAntenna.isEmpty()) {
            if (antenna != m_borrowed->input) {
                m_borrowed->antenna = antenna;   // picked between two transmissions
            } else {
                // The radio may remember the input for a band.
                askAntenna(m_feedbackPan, QString(m_borrowed->antenna));
            }
        }
        if (m_target && antenna != m_target->antenna && !ours) {
            m_chosenInput.clear();   // the operator took it elsewhere
            dropFeedback(tr("Choose the sampler input again"));
        }
    });
    m_capture = std::make_unique<txlin::IqStreamCapture>(
        kIqFullScale, QStringLiteral("%1 on %2").arg(m_radio.model(), m_target->antenna).toStdString());
    m_controller.setCaptureSource(m_capture.get());
    m_freeing.reset();
    m_cleared.reset();
    m_freeingDeadline->stop();
    setFeedback(FeedbackState::Connecting, tr("Waiting for feedback"));
    if (m_noiseLeftSec > 0.0) { m_noiseDeadline->start(); }   // also if nothing ever arrives
    qCInfo(lcTransmit) << "TX linearity: feedback requested from pan" << m_target->panId
                       << "antenna" << m_target->antenna << "IQ channel" << m_target->channel;
    return true;
}

void TxLinearityModel::makeLease()
{
    discardLease();
    m_lease = DaxIqChannelLease::shared(m_radio, m_target->channel);
    listenToLease();
}

void TxLinearityModel::listenToLease()
{
    connect(m_lease.get(), &DaxIqChannelLease::iqSamples, this, &TxLinearityModel::onFeedbackIq);
    connect(m_lease.get(), &DaxIqChannelLease::iqGap, this, [this] {
        // The noise is forgotten with a gap in it, and has to be taken again.
        // A gap in what is not measured costs nothing.
        if (m_listening && !tuneHeard()) { m_monitor.noteGap(); }
        if (m_noiseLeftSec > 0.0) { m_noiseLeftSec = kNoiseSec; }
        // After a transmission that is after the next one, but not for ever.
        if (m_restForNoise && m_restTimer->isActive() && ++m_noiseMisses < kNoiseTries) { m_restForNoise = false; }
        m_take.gap();
        m_tapGap = true;
        if (m_capture) {
            m_capture->noteGap();
        }
    });
    connect(m_lease.get(), &DaxIqChannelLease::lost, this, [this, lease = m_lease.get()] {
        if (lease == m_lease.get()) {
            dropFeedback(tr("Feedback stopped"));
        }
    }, Qt::QueuedConnection);
}

void TxLinearityModel::discardLease()
{
    if (m_lease) {
        disconnect(m_lease.get(), nullptr, this, nullptr);
        m_lease.reset();
    }
}

void TxLinearityModel::releaseFeedback()
{
    // First, because its signals come back here and release the lease.
    m_controller.stopRun(txlin::AbortReason::CaptureLost);
    cancelStart(QString());
    m_noiseFrom.clear();
    if (!m_capture) {
        return;
    }
    disconnect(m_panAntennaConn);
    m_controller.setCaptureSource(nullptr);
    m_capture.reset();
    // The lease removes the stream; the pan's IQ channel goes back to None and
    // the operator's own rate choice is restored.
    if (m_lease.use_count() > 1) {   // Auto ESC goes on with it, and gives it back
        discardLease();
        m_feedbackPan = nullptr;
        return;
    }
    // Unless the operator has put the panadapter on another one meanwhile.
    const int now = m_feedbackPan ? m_feedbackPan->daxiqChannel() : 0;
    const bool held = m_lease->isHeld() && (now == 0 || now == m_target->channel);
    if (m_lease->rates.before > 0) {
        m_iqRateDebt = IqRateDebt{m_target->channel, m_lease->rates.before, m_lease->rates.set};
        restoreIqRate();
    }
    m_lease->release();
    // Last: each change of the stream puts the panadapter back on the channel,
    // where the radio would keep it, also for the next session.
    if (held && m_feedbackPan && m_radio.panadapter(m_target->panId) == m_feedbackPan) {
        awaitFreed(m_feedbackPan, m_target->channel);
        m_freeing->back = m_lease->panChannel;
        m_radio.requestPanIqBinding(m_feedbackPan, m_freeing->back);
    }
    m_feedbackPan = nullptr;
}

void TxLinearityModel::restoreIqRate()
{
    if (!m_iqRateDebt) {
        return;
    }
    DaxIqModel& iq = m_radio.daxIqModel();
    const int now = iq.requestedSampleRate(m_iqRateDebt->channel);
    if (now == 0 || iq.sampleRateForPreference(m_iqRateDebt->rate) != m_iqRateDebt->rate) {
        return;   // without a radio there are no rates to choose from; the next one brings them
    }
    if (now == m_iqRateDebt->set) {   // else the operator chose another meanwhile
        iq.setSampleRate(m_iqRateDebt->channel, m_iqRateDebt->rate);
    }
    m_iqRateDebt.reset();
}

void TxLinearityModel::dropFeedback(const QString& why)
{
    if (!m_target) {
        return;
    }
    releaseFeedback();
    discardLease();
    m_target.reset();
    if (!m_keepReceiver) {
        returnReceiver();
    }
    setFeedback(FeedbackState::NotSetUp,
                why.isEmpty() ? kChooseInput()
                              : why);
    updateLiveConfig();
}

void TxLinearityModel::disconnectFeedback()
{
    m_feedbackDeclined = true;
    m_chosenInput.clear();
    const bool waiting = !std::exchange(m_awaitedInput, QString()).isEmpty();
    m_controller.stopRun(txlin::AbortReason::OperatorStop);
    dropFeedback(QString());
    returnReceiver();
    if (waiting) {
        setFeedback(FeedbackState::NotSetUp, kChooseInput());
    }
}

void TxLinearityModel::onFeedbackIq(const QVector<float>& iq, int rate)
{
    const bool input = hearsInput();
    if (m_feedback.state != FeedbackState::Connected || m_feedback.sampleRateHz != rate) {
        m_feedback.sampleRateHz = rate;
        m_feedback.state = FeedbackState::Connecting;   // force the change through
        setFeedback(FeedbackState::Connected,
                    m_target->antenna);
        updateLiveConfig();
    }
    if (m_heldForPredistortion && m_tap) {
        if (!input && m_tapSilence.size() != iq.size()) { m_tapSilence.fill(0.0f, iq.size()); }
        const QVector<float>& heard = input ? iq : m_tapSilence;
        m_tap({heard.constData(), std::size_t(heard.size())}, kIqFullScale, std::exchange(m_tapGap, false));
    }
    if (!input) {
        return;
    }
    if (!tuneHeard()) { m_monitor.submitIq(iq, rate); }
    if (m_take.recording()) {
        std::optional<txlin::OnAirRecorder::Signal> signal;
        if (const auto pass = passband()) {
            signal = {*pass, double(m_radio.txSlice()->fmDeviation())};
        }
        m_take.feed({iq.constData(), std::size_t(iq.size())}, rate, kIqFullScale, epochMs(), signal);
    }
    if (m_capture) {
        m_capture->feed({iq.constData(), std::size_t(iq.size())}, double(rate));
    }
    if (m_startWaiting && m_startDeadline->isActive()) {
        // Not from inside the delivery of samples: keying may end it.
        m_startDeadline->stop();
        QMetaObject::invokeMethod(this, [this, start = m_startNumber] {
            if (m_startWaiting && start == m_startNumber) { startWaitingTest(); }
        }, Qt::QueuedConnection);
    }
    if (m_noiseLeftSec > 0.0 && (onOwnAir() || m_radio.isRadioTransmitting())) {
        m_noiseLeftSec = kNoiseSec;   // the whole of it, after the transmission
        m_noiseDeadline->start();
    } else if (m_noiseLeftSec > 0.0 && rate > 0) {
        m_noiseLeftSec -= double(iq.size()) / 2.0 / double(rate);
        if (m_noiseLeftSec <= 0.0) {
            m_noiseFrom = noiseInput();
            m_noiseDeadline->stop();
            placeReceiver();
        }
    }
}

// ── Two-tone test ──────────────────────────────────────────────────────────

TxLinearityModel::CorrectionState TxLinearityModel::correctionState() const
{
    CorrectionState out;
    const TransmitModel& tx = m_radio.transmitModel();
    out.available = m_radio.isConnected() && tx.apdConfigurable();
    if (!out.available) {
        out.text = tr("Not available on this band");
        return out;
    }
    out.enabled = tx.apdEnabled();
    const std::optional<ApdLifecycleState> stage = tx.apdLifecycleState();
    out.applied = out.enabled
        && (stage ? *stage == ApdLifecycleState::Active || *stage == ApdLifecycleState::Hold
                  : tx.apdEqualizerActive());
    out.text = !out.enabled ? tr("Off")
        : out.applied       ? tr("Correcting")
        : stage             ? tr("On, not correcting (%1)")
                                  .arg(TransmitModel::apdLifecycleStateName(*stage))
                            : tr("On, not correcting");
    return out;
}

QString TxLinearityModel::testUnavailable() const
{
    if (!m_radio.isConnected()) {
        return tr("Connect a radio");
    }
    const RadioCapabilities caps = m_radio.backendCapabilities();
    if (!caps.canTransmit || !caps.twoToneGenerator) {
        return tr("This radio has no two-tone generator");
    }
    if (m_feedback.state == FeedbackState::Unsupported) {
        return m_feedback.text;
    }
    if (m_heldForPredistortion) {
        return tr("Turn AetherPD off first: the radio makes the tones after it");
    }
    const SliceModel* slice = m_radio.txSlice();
    if (!slice) {
        return tr("Choose a transmit slice");
    }
    if (!isUpperSideband(slice->mode()) && !isLowerSideband(slice->mode())) {
        return tr("Needs USB or LSB");
    }
    const TransmitModel& tx = m_radio.transmitModel();
    if (tx.txFilterLow() > kToneLowHz - 100.0 || tx.txFilterHigh() < kToneHighHz + 100.0) {
        return tr("The transmit filter must pass 600 to 2000 Hz");
    }
    return {};
}

txlin::RunRequest TxLinearityModel::testRequest(int maxOrder) const
{
    txlin::RunRequest request;
    toneFrequencies(request.tone1Hz, request.tone2Hz);
    request.maxOrder = maxOrder;
    request.captureReady = true;
    if (m_bandPlan) {
        const double centerMhz = 0.5e-6 * (request.tone1Hz + request.tone2Hz);
        for (const BandPlanManager::Region& region :
             m_bandPlan->contiguousRegionsForBand(centerMhz - 2.0, centerMhz + 2.0)) {
            request.allocations.push_back({region.lowMhz * 1e6, region.highMhz * 1e6});
        }
    }
    return request;
}

QStringList TxLinearityModel::bandWarnings(const txlin::RunRequest& request)
{
    QStringList out;
    for (const std::string& warning : txlin::bandEdgeWarnings(request)) {
        out << QString::fromStdString(warning);
    }
    return out;
}

bool TxLinearityModel::toneFrequencies(double& lowHz, double& highHz) const
{
    const SliceModel* slice = m_radio.txSlice();
    if (!slice) {
        return false;
    }
    const double carrier = carrierHz(*slice);
    const bool lower = isLowerSideband(slice->mode());
    lowHz = lower ? carrier - kToneHighHz : carrier + kToneLowHz;
    highHz = lower ? carrier - kToneLowHz : carrier + kToneHighHz;
    return true;
}

std::optional<TxLinearityModel::TestContext> TxLinearityModel::testContext() const
{
    const SliceModel* slice = m_radio.txSlice();
    if (!m_radio.isConnected() || !slice) {
        return std::nullopt;
    }
    return TestContext{m_radio.serial(), slice->sliceId(), slice->mode(), slice->txAntenna(),
                       carrierHz(*slice)};
}

// The poll in checkTestContext() finds everything; these only make it prompt.
void TxLinearityModel::watchTestContext()
{
    for (const QMetaObject::Connection& c : std::as_const(m_contextConns)) {
        disconnect(c);
    }
    m_contextConns.clear();
    const SliceModel* slice = m_radio.txSlice();
    if (!slice) {
        return;
    }
    m_contextConns = {
        connect(slice, &SliceModel::frequencyChanged, this, &TxLinearityModel::checkTestContext),
        connect(slice, &SliceModel::modeChanged, this, &TxLinearityModel::checkTestContext),
        connect(slice, &SliceModel::txAntennaChanged, this, &TxLinearityModel::checkTestContext),
        connect(slice, &SliceModel::txSliceChanged, this, &TxLinearityModel::checkTestContext),
    };
}

bool TxLinearityModel::sameContext(const std::optional<TestContext>& was, const std::optional<TestContext>& now)
{
    return was && now && was->serial == now->serial && was->sliceId == now->sliceId
        && was->mode == now->mode && was->antenna == now->antenna
        && std::abs(was->carrierHz - now->carrierHz) <= 1.0;
}

void TxLinearityModel::checkTestContext()
{
    if (!m_controller.running()) {
        return;
    }
    if (!sameContext(m_runContext, testContext())) {
        m_controller.stopRun(txlin::AbortReason::ConditionsChanged);
    }
}

// The receiver goes to the input first. Nothing is keyed before it delivers
// samples from there, nor if anything changed since the click.
bool TxLinearityModel::startTwoToneTest(QObject* view)
{
    if (m_controller.running() || m_startWaiting) {
        return false;
    }
    const SliceModel* slice = m_radio.txSlice();
    const bool elsewhere = m_borrowed && slice && slice->txAntenna() != m_borrowed->input
        && (!m_borrowed->there || !hearsInput());
    if (!elsewhere) {
        return runTwoToneTest(view);
    }
    if (!mayStartTest()) {
        return false;
    }
    m_startWaiting = true;
    ++m_startNumber;
    m_startView = view;
    m_runContext = testContext();
    m_runBandEdge = bandWarnings(testRequest(TxLinearitySettings::load().maxOrder));
    m_diagnostic.averages = 0;
    m_diagnostic.measured = false;
    m_startDeadline->start();
    placeReceiver();
    updateDiagnostic();
    return m_startWaiting;
}

void TxLinearityModel::startWaitingTest()
{
    const std::optional<TestContext> now = testContext();
    if (!sameContext(m_runContext, now)) {
        cancelStart(tr("The settings changed: nothing was transmitted"));
        return;
    }
    runTwoToneTest(m_startView);
    // From here the transmission itself keeps the receiver there.
    m_startWaiting = false;
    m_startView = nullptr;
    placeReceiver();
    updateDiagnostic();
}

void TxLinearityModel::cancelStart(const QString& why)
{
    if (!std::exchange(m_startWaiting, false)) {
        return;
    }
    m_startDeadline->stop();
    m_startView = nullptr;
    m_refusal = why;
    placeReceiver();
    updateDiagnostic();
}

bool TxLinearityModel::mayStartTest()
{
    m_refusal.clear();
    m_radioRefusal.clear();
    const auto refuse = [this](const QString& why) {
        m_refusal = why;
        updateDiagnostic();
        return false;
    };
    const QString blocked = testUnavailable();
    if (!blocked.isEmpty()) {
        return refuse(blocked);
    }
    const TransmitModel& tx = m_radio.transmitModel();
    if (tx.isTransmitting() || tx.isTuning() || m_radio.isRadioTransmitting()
        || m_radio.isRadioUnkeying()) {
        return refuse(tr("Already transmitting"));
    }
    if (m_feedback.state != FeedbackState::Connected || !m_feedbackPan) {
        return refuse(tr("No feedback yet"));
    }
    if (m_views.isEmpty()) {
        return refuse(tr("Open the TX Linearity window first"));
    }
    return true;
}

bool TxLinearityModel::runTwoToneTest(QObject* view)
{
    if (!mayStartTest()) {
        return false;
    }
    const TransmitModel& tx = m_radio.transmitModel();
    const TxLinearitySettings settings = TxLinearitySettings::load();
    const txlin::RunRequest request = testRequest(settings.maxOrder);

    txlin::TxLinearityController::RunConfig config;
    config.capture.sampleRateHz = m_feedback.sampleRateHz;
    config.capture.centerFreqHz = m_feedbackPan->centerMhz() * 1e6;
    // About 85 ms a frame at any rate.
    while (config.capture.frameSamples > 4096
           && config.capture.frameSamples > m_feedback.sampleRateHz * 0.0875) {
        config.capture.frameSamples /= 2;
    }
    config.window = txlin::windowKindFromKey(settings.window.toStdString());
    config.targetAverages = settings.averages;
    config.imd.maxOrder = settings.maxOrder;
    config.imd.expectedLowHz = request.tone1Hz - config.capture.centerFreqHz;
    config.imd.expectedHighHz = request.tone2Hz - config.capture.centerFreqHz;

    txlin::SafetyLimits limits;
    limits.maxTransmitMs = settings.timeoutSec * 1000;
    // The settings only ever shorten the built-in limit.
    (void)m_controller.safety().setLimits(limits, limits.maxTransmitMs <= txlin::SafetyLimits{}.maxTransmitMs);

    m_runConditions = conditions() + QLatin1Char('|') + QString::number(tx.tunePower());
    m_runCorrection = correctionState();
    m_diagnostic.averages = 0;
    m_diagnostic.measured = false;
    m_runContext = testContext();
    watchTestContext();
    m_runBandEdge = bandWarnings(request);
    m_runView = view;   // keying lets the radio's answers in, and the view may close
    m_controller.safety().confirmDummyLoad();   // the click, for this one run
    if (!m_controller.startRun(request, config)) {
        m_controller.safety().clearDummyLoadConfirmation();
        m_runView = nullptr;
        m_runContext.reset();
        updateDiagnostic();
        return false;
    }
    checkTestContext();   // keying lets the radio's answers in
    if (!m_controller.running()) {
        return false;
    }
    // The radio may have dropped the key while it was being admitted.
    if (!m_radio.transmitModel().isTuning()) {
        m_controller.noteTransmitEnded();
        return false;
    }
    return true;
}

void TxLinearityModel::stopTwoToneTest()
{
    cancelStart(QString());
    m_controller.stopRun(txlin::AbortReason::OperatorStop);
}

void TxLinearityModel::loadOwedTuneMode()
{
    if (!m_radio.isConnected() || m_radio.isTxSessionClosing() || m_radio.serial() == m_owedSerial) {
        return;
    }
    m_owedSerial = m_radio.serial();
    m_owedTuneMode = TxLinearitySettings::owedTuneMode(m_radio.settingsScope());
    m_tuneModeGivenBack = false;
    m_twoToneAnswered = false;
    m_twoToneReported = m_radio.transmitModel().tuneMode() == kTwoTone;
    giveTuneModeBack();
}

void TxLinearityModel::setOwedTuneMode(const QString& mode)
{
    if (mode == m_owedTuneMode) {
        return;
    }
    m_owedTuneMode = mode;
    m_tuneModeGivenBack = false;
    m_twoToneAnswered = false;
    m_twoToneReported = false;
    TxLinearitySettings::setOwedTuneMode(m_radio.settingsScope(), mode);
}

void TxLinearityModel::giveTuneModeBack()
{
    // While the session closes the request would be dropped: it stays owed.
    if (m_owedTuneMode.isEmpty() || !m_radio.isConnected() || m_radio.isTxSessionClosing()) {
        return;
    }
    const QScopedValueRollback<bool> ours(m_settingTuneMode, true);
    m_radio.transmitModel().setTuneMode(m_owedTuneMode);
    m_tuneModeGivenBack = true;
}

void TxLinearityModel::onTuneModeRequested(const QString& mode)
{
    if (!m_settingTuneMode) {
        setOwedTuneMode(QString());   // chosen elsewhere in the app
    } else if (mode == kTwoTone && m_owedTuneMode.isEmpty()) {
        // An operator who had chosen two tones anyway is owed nothing.
        const QString before = m_radio.transmitModel().tuneMode();
        if (before != kTwoTone) {
            setOwedTuneMode(before);
        }
    } else if (mode == kTwoTone) {
        m_tuneModeGivenBack = false;
        m_twoToneAnswered = false;
    }
}

void TxLinearityModel::onTuneModeReported()
{
    if (m_owedTuneMode.isEmpty()) {
        return;
    }
    if (m_radio.transmitModel().tuneMode() == kTwoTone) {
        m_twoToneReported = true;
        if (!m_keyedByUs && !m_twoToneAnswered) {
            m_twoToneAnswered = true;
            giveTuneModeBack();
        }
    } else if (m_twoToneReported && m_tuneModeGivenBack && !m_keyedByUs) {
        setOwedTuneMode(QString());   // the radio has it back
    }
}

txlin::TxLinearityController::KeyResult TxLinearityModel::key(bool on)
{
    if (on) {
        // A producer of its own: this test can end only what it started, and a
        // new click never inherits an old request.
        m_txController = std::make_shared<TxController>(&m_radio, TransmitModel::PttSource::Tune);
        const TxController::Input input = m_txController->capture(TxController::Activity::Tune);
        m_keyedByUs = true;
        {
            const QScopedValueRollback<bool> ours(m_settingTuneMode, true);
            if (input.start(/*twoTone=*/true)) {
                return {true, {}};
            }
        }
        m_keyedByUs = false;
        m_txController->invalidate();
        m_txController.reset();
        giveTuneModeBack();
        return {false, m_radioRefusal};
    }
    m_keyedByUs = false;
    if (m_txController) {
        const TxController::Input input = m_txController->current(TxController::Activity::Tune);
        input.stop();
        m_txController->invalidate();   // releases whatever a refused stop left
        m_txController.reset();
        giveTuneModeBack();
    }
    return {true, {}};
}

txlin::TxLinearityController::TelemetrySnapshot TxLinearityModel::telemetry() const
{
    const MeterModel& meters = m_radio.meterModel();
    txlin::TxLinearityController::TelemetrySnapshot out;
    if (const auto swr = meters.swrIfLive()) {
        out.telemetry.swr = *swr;
    }
    if (const auto watts = meters.fwdPowerIfLive()) {
        out.telemetry.forwardWatts = *watts;
    }
    // The radio's own stamps. Power without SWR is as blind as no meters.
    const qint64 stamp = std::min(meters.fwdPowerUpdatedAtMs(), meters.swrUpdatedAtMs());
    if (stamp > 0) {
        const qint64 age = QDateTime::currentMSecsSinceEpoch() - stamp;
        out.lastSampleMs = m_controller.nowMs() - std::max<qint64>(0, age);
    }
    const auto current = [](bool fed, qint64 ageMs) { return fed && ageMs >= 0 && ageMs < kTestVitalsMs; };
    if (current(meters.hasPaTemp(), meters.paTempAgeMs())) {
        out.telemetry.paTempC = meters.paTemp();
    }
    if (current(meters.hasSupplyVoltage(), meters.supplyVoltsAgeMs())) {
        out.telemetry.supplyVolts = meters.supplyVolts();
    }
    return out;
}

void TxLinearityModel::onResult(const txlin::LinearityResult& result)
{
    TestResult entry;
    entry.measurement = result;
    entry.limits = txlin::checkCsiLimits(result);
    entry.correction = correctionState();
    entry.conditions = m_runConditions;
    entry.measuredAtMs = epochMs();
    entry.bandEdge = m_runBandEdge;
    if (!sameCorrection(entry.correction, m_runCorrection)) {
        entry.correction.applied = false;
        entry.correction.text = tr("Changed during the test");
    }
    m_diagnostic.latest = entry;
    m_diagnostic.measured = m_diagnostic.measured || result.valid;
    m_runCorrection = correctionState();   // where the next result begins
    // An overloaded capture is never valid, and must not replace a good one.
    if (result.valid && !result.clipped && entry.correction.available) {
        if (!entry.correction.enabled) {
            m_diagnostic.correctionOff = entry;
        } else {
            m_diagnostic.correctionOn = entry;
        }
    }
    if (m_recordingSlot && result.valid && !result.clipped) {
        noteRunSetup();
        m_recording.tones = result;
        m_recording.limits = entry.limits;
        m_recording.tonesAtMs = entry.measuredAtMs;
        m_recording.bandEdge = entry.bandEdge;
        emit runsChanged();
    }
    updateComparison();
    updateDiagnostic();
}

// ── Runs to compare ────────────────────────────────────────────────────────

TxLinearityRun::Setup TxLinearityModel::setup() const
{
    TxLinearityRun::Setup out;
    const TransmitModel& tx = m_radio.transmitModel();
    if (const SliceModel* slice = m_radio.txSlice()) {
        out.carrierHz = carrierHz(*slice);
        out.mode = slice->mode();
        out.output = slice->txAntenna();
    }
    out.input = feedbackInput();
    out.rfPower = tx.rfPower();
    out.tunePower = tx.tunePower();
    if (const CorrectionState correction = correctionState(); correction.available) {
        out.correction = correction.enabled;
    }
    if (m_chain) {
        out.chain = m_chain();
    }
    return out;
}

void TxLinearityModel::recordRun(RunSlot slot)
{
    finishRun();
    if (m_views.isEmpty()) {
        return;
    }
    m_recording = {};
    m_recording.startedAtMs = epochMs();
    m_recordingSlot = slot;
    m_runKeyedAtMs = 0;
    m_runSampledAtMs = 0;
    ++m_runNumber;   // nothing said before counts
    updateLiveConfig();
    if (!m_clock) {
        m_runTimer->start();
    }
    emit runsChanged();
}

void TxLinearityModel::finishRun()
{
    if (!m_recordingSlot) {
        return;
    }
    m_runTimer->stop();
    if (!m_recording.empty()) {
        m_runs[std::size_t(*m_recordingSlot)] = std::move(m_recording);
    }
    m_recording = {};
    m_recordingSlot.reset();
    emit runsChanged();
}

const TxLinearityRun* TxLinearityModel::run(RunSlot slot) const
{
    if (m_recordingSlot == slot && !m_recording.empty()) {
        return &m_recording;
    }
    const auto& stored = m_runs[std::size_t(slot)];
    return stored ? &*stored : nullptr;
}

bool TxLinearityModel::hasResults() const
{
    return m_live->figuresValid || run(RunSlot::A) || run(RunSlot::B)
        || (m_diagnostic.latest && m_diagnostic.latest->measurement.valid);
}

void TxLinearityModel::clearResults()
{
    if (m_controller.running()) {
        return;
    }
    m_runTimer->stop();
    m_recording = {};
    m_recordingSlot.reset();
    m_runs = {};
    // The live figures start again too, also those of a held transmission.
    auto none = std::make_shared<txlin::LiveSnapshot>(*m_live);
    none->figuresValid = false;
    none->events.clear();
    m_live = std::move(none);
    ++m_runNumber;
    updateLiveConfig();
    clearTestResults();
    emit liveChanged();
    emit runsChanged();
}

void TxLinearityModel::noteRunSetup()
{
    TxLinearityRun::Setup now = setup();
    if (!m_recording.setup) {
        m_recording.setup = std::move(now);
    } else if (*m_recording.setup != now) {
        m_recording.setupChanged = true;
    }
}

// The power that goes out, ten times a second while it does.
void TxLinearityModel::sampleRun()
{
    // The meters need this long to follow the key.
    constexpr qint64 kMeterSettleMs = 400;
    const qint64 now = epochMs();
    if (!transmitting()) {
        m_runKeyedAtMs = 0;
        m_runSampledAtMs = 0;
        return;
    }
    if (m_runKeyedAtMs == 0) {
        m_runKeyedAtMs = now;
    }
    const bool tones = m_controller.running();
    if (m_runSampledAtMs > 0 && !tones) {
        m_recording.voiceSeconds += 0.001 * static_cast<double>(std::clamp<qint64>(now - m_runSampledAtMs, 0, 1000));
    }
    m_runSampledAtMs = now;
    if (now - m_runKeyedAtMs < kMeterSettleMs) {
        return;
    }
    TxLinearityRun::Powers& powers = tones ? m_recording.tonePower : m_recording.voicePower;
    for (const PowerSource& source : powerSources()) {
        if (const PowerReading reading = power(source.id); reading.watts) {
            TxLinearityRun::addPower(powers, source.id, source.name, *reading.watts, reading.peakWatts);
        }
    }
}

void TxLinearityModel::updateComparison()
{
    Comparison& out = m_diagnostic.comparison;
    out = {};
    const auto& off = m_diagnostic.correctionOff;
    const auto& on = m_diagnostic.correctionOn;
    if (!off || !on) {
        out.reason = !off && !on ? tr("Test once with APD off and once with it on")
            : !off               ? tr("Now test with APD off")
                                 : tr("Now test with APD on");
        return;
    }
    if (!on->correction.applied) {
        out.reason = tr("APD was not correcting");
        return;
    }
    if (off->conditions != on->conditions) {
        out.reason = tr("Conditions changed. Run both tests again");
        return;
    }
    const auto worst = [](const txlin::LinearityResult& r, int order) -> std::optional<double> {
        std::optional<double> level;
        for (const txlin::ImdProduct& p : r.products) {
            if (p.order == order) {
                if (p.limitedByNoiseFloor) {
                    return std::nullopt;   // never quote the floor as a level
                }
                level = std::max(level.value_or(-300.0), p.dbcPerTone);
            }
        }
        return level;
    };
    const auto delta = [&](int order) -> std::optional<double> {
        const auto a = worst(off->measurement, order);
        const auto b = worst(on->measurement, order);
        return a && b ? std::optional<double>(*b - *a) : std::nullopt;
    };
    out.imd3Db = delta(3);
    out.imd5Db = delta(5);
    out.imd7Db = delta(7);
    out.valid = out.imd3Db || out.imd5Db || out.imd7Db;
    if (!out.valid) {
        out.reason = tr("Below the noise in both tests");
    }
}

void TxLinearityModel::clearTestResults()
{
    m_diagnostic.latest.reset();
    m_diagnostic.correctionOff.reset();
    m_diagnostic.correctionOn.reset();
    m_refusal.clear();
    updateComparison();
    updateDiagnostic();
}

bool TxLinearityModel::setCorrectionEnabled(bool on)
{
    TransmitModel& tx = m_radio.transmitModel();
    if (!m_radio.isConnected() || !tx.apdConfigurable() || m_controller.running()) {
        return false;
    }
    tx.setApdEnabled(on);
    return true;
}

double TxLinearityModel::tunerScaleWatts() const
{
    return m_radio.amplifier().present() ? kPgxlWatts : kBarefootWatts;
}

QList<TxLinearityModel::PowerSource> TxLinearityModel::powerSources() const
{
    QList<PowerSource> out;
    for (const PowerFeed& feed : m_powerFeeds) {
        out << feed.source;
    }
    std::ranges::sort(out, {}, [](const PowerSource& s) { return std::pair(s.kind, s.name); });
    out.prepend({kRadioPower, tr("Radio"), PowerKind::Radio});
    return out;
}

QString TxLinearityModel::powerSource() const
{
    return m_powerFeeds.contains(m_powerChoice) ? m_powerChoice : kRadioPower;
}

void TxLinearityModel::setPowerSource(const QString& id)
{
    if (id == m_powerChoice) {
        return;
    }
    m_powerChoice = id;
    TxLinearitySettings settings = TxLinearitySettings::load();
    settings.powerSource = id;
    settings.save();
}

void TxLinearityModel::setPowerDevice(const PowerSource& device)
{
    m_powerFeeds[device.id].source = device;
}

void TxLinearityModel::removePowerDevice(const QString& id)
{
    m_powerFeeds.remove(id);
}

void TxLinearityModel::reportPower(const QString& id, double watts, double fullScaleWatts,
                                   std::optional<double> devicePeakWatts)
{
    const auto it = m_powerFeeds.find(id);
    if (it == m_powerFeeds.end()) {
        return;
    }
    if (!std::isfinite(watts)) {
        return;
    }
    watts = std::max(0.0, watts);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    PowerFeed& feed = *it;
    double steady = watts;
    double peak = watts;
    if (devicePeakWatts) {
        const qint64 since = now - feed.atMs;
        if (feed.watts && since >= 0 && since <= MeterModel::kTxMeterStaleMs) {
            steady = watts + (*feed.watts - watts) * std::exp(-double(since) / kPowerAverageMs);
        }
        if (std::isfinite(*devicePeakWatts)) {
            peak = std::max(peak, *devicePeakWatts);
        }
    }
    feed = {feed.source, steady, watts, peak, fullScaleWatts, now};
}

TxLinearityModel::PowerReading TxLinearityModel::power(const QString& id) const
{
    PowerReading out;
    if (id == kRadioPower) {
        const MeterModel& meters = m_radio.meterModel();
        out.connected = m_radio.isConnected();
        out.fullScaleWatts = m_radio.transmitModel().maxPowerLevel();
        if (const auto watts = meters.fwdPowerIfLive(); watts && out.connected) {
            out.watts = *watts;
            out.nowWatts = meters.fwdPowerInstant();
            out.peakWatts = std::max(*watts, meters.fwdPowerInstant());
        }
        return out;
    }
    const auto feed = m_powerFeeds.constFind(id);
    if (feed == m_powerFeeds.cend()) {
        return out;
    }
    out.connected = true;
    out.fullScaleWatts = feed->fullScaleWatts;
    if (feed->watts && QDateTime::currentMSecsSinceEpoch() - feed->atMs <= MeterModel::kTxMeterStaleMs) {
        out.watts = feed->watts;
        out.nowWatts = feed->nowWatts;
        out.peakWatts = feed->peakWatts;
    }
    return out;
}

void TxLinearityModel::updateDiagnostic()
{
    Diagnostic& d = m_diagnostic;
    const QString blocked = testUnavailable();
    const bool running = m_controller.running() || m_startWaiting;   // with its Stop from the click on
    const bool connected = m_feedback.state == FeedbackState::Connected;
    const TransmitModel& tx = m_radio.transmitModel();

    d.tunePower = tx.tunePower();
    d.correction = correctionState();
    d.limitMs = m_controller.safety().limits().maxTransmitMs;
    d.remainingMs = m_startWaiting && !m_controller.running() ? d.limitMs : m_controller.remainingMs();
    d.state = running            ? TestState::Running
        : !blocked.isEmpty()     ? TestState::Unavailable
        : connected              ? TestState::Ready
                                 : TestState::SettingUp;
    d.reason = running           ? QString()
        : !blocked.isEmpty()     ? blocked
        : !m_refusal.isEmpty()   ? m_refusal
        : !connected             ? tr("Choose a sampler input")
                                 : QString();

    // Those of the running test, else of the one that would start here.
    d.bandEdge = running ? m_runBandEdge
        : blocked.isEmpty() && active()
            ? bandWarnings(testRequest(TxLinearitySettings::load().maxOrder))
            : QStringList();
    d.warnings.clear();
    // The app's own limits run in the app.
    if (blocked.isEmpty() && tx.interlockTimeout() <= 0) {
        d.warnings.append(tr("The radio's transmit time-out is off"));
    }
    // A sampler on INTERNAL shares the receiver port with the feedback.
    const SliceModel* slice = m_radio.txSlice();
    if (d.correction.enabled && connected && slice && m_target
        && m_target->antenna != slice->txAntenna()
        && tx.apdSampler(slice->txAntenna()).selected == QLatin1String("INTERNAL")) {
        d.warnings.append(tr("APD samples INTERNAL: listen on the transmit antenna"));
    }
    emit diagnosticChanged();
}

} // namespace AetherSDR
