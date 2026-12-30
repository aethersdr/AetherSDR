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
#include "models/TxController.h"

#include <QDateTime>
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
constexpr double kConfirmedSpanHz = 1000.0;   // "this frequency is clear" covers no more
constexpr qint64 kConfirmationMs = 5 * 60 * 1000;
const QString kTwoTone = QStringLiteral("two_tone");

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
    return TxLinearityModel::tr("To check the radio's own output, choose the sampler input that hears it.");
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
                if (!active()) {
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
                emit liveChanged();
                followCarrier();
                noteAntennas();
                // Frequency, mode, filter and panadapter all move underneath.
                updateLiveConfig();
            });

    m_controller.setKeyRequest([this](bool on) { return key(on); });
    m_controller.setTelemetryProvider([this] { return telemetry(); });
    connect(&m_controller, &txlin::TxLinearityController::refused, this,
            [this](const QString& message, const QStringList& warnings) {
                m_refusal = message;
                m_diagnostic.warnings = warnings;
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
    m_countdown = new QTimer(this);
    m_countdown->setInterval(kCountdownMs);
    connect(m_countdown, &QTimer::timeout, this, [this] {
        checkTestContext();
        const bool counting = m_controller.running()
            || m_controller.safety().cooldownRemainingMs(m_controller.nowMs()) > 0;
        if (!counting && !loadConfirmed()) {
            m_countdown->stop();
        }
        if (counting || m_diagnostic.cooldownMs > 0) {
            updateDiagnostic();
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
        if (settled) {
            setOwedTuneMode(QString());
        }
        // The radio would bring an extra panadapter back next time.
        if (m_openedPan) {
            dropFeedback(QString());
            closeFeedbackPan();
        }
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
        startFeedbackByItself();   // it waits for the end of a transmission
    });
    connect(&m_radio, &RadioModel::capabilitiesChanged, this, &TxLinearityModel::refresh);
    connect(&m_radio, &RadioModel::connectionStateChanged, this, [this](bool connected) {
        if (!connected) {
            m_controller.stopRun(txlin::AbortReason::TransmitEnded);
            dropFeedback(QString());
            m_openedPan = nullptr;   // it went with the connection
            closeFeedbackPan();
            m_feedbackTried = false;
            clearTestResults();
            setLoadConfirmed(false);
            // What is owed stays stored, for the next connection to this radio.
            m_owedSerial.reset();
            m_owedTuneMode.clear();
        }
        refresh();
    });
    m_openingDeadline = new QTimer(this);
    m_openingDeadline->setSingleShot(true);
    m_openingDeadline->setInterval(5000);
    connect(m_openingDeadline, &QTimer::timeout, this, [this] {
        const QString input = m_openingInput;
        closeFeedbackPan();
        setFeedback(FeedbackState::NotSetUp,
                    tr("The radio opened no panadapter on %1 in time.").arg(input));
    });
    connect(&m_radio, &RadioModel::panadapterAdded, this, [this] {
        startFeedbackByItself();
        emit feedbackChanged();
    });
    connect(&m_radio, &RadioModel::panadapterRemoved, this, [this](const QString& panId) {
        if (m_openedPan && m_openedPan->panId() == panId) {
            m_openedPan = nullptr;   // the operator closed it
        }
        if (m_target && m_target->panId == panId) {
            dropFeedback(tr("The feedback panadapter was closed."));
        }
        emit feedbackChanged();
    });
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
        if (!active() || view == m_runView) {
            // The Stop button is gone with the view.
            m_controller.stopRun(txlin::AbortReason::OperatorStop);
        }
    }
    updateActivity();
}

void TxLinearityModel::refresh()
{
    loadOwedTuneMode();
    restoreIqRate();
    const bool supported = m_radio.isConnected() && m_radio.hasDaxStreams()
        && !m_radio.backendCapabilities().daxIqSampleRates.isEmpty();
    if (!supported) {
        setFeedback(FeedbackState::Unsupported,
                    m_radio.isConnected()
                        ? tr("This radio gives the app no receiver to hear its own transmitter with, "
                             "so only AetherTX's output can be checked.")
                        : tr("Connect a radio first."));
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
    } else if (!active() && m_capture) {
        releaseFeedback();
        setFeedback(FeedbackState::NotSetUp,
                    tr("Feedback resumes when the linearity check is shown again."));
    }
    // Live pauses during the test; both use the same feedback.
    m_monitor.setRunning(active() && !m_controller.running());
    updateLiveConfig();
    updateKeyed();
}

void TxLinearityModel::updateKeyed()
{
    const TransmitModel& tx = m_radio.transmitModel();
    // A tune carrier is not the operator's voice.
    const bool keyed = m_radio.txOwnedByUs() && !tx.isTuning()
        && (tx.isTransmitting() || m_radio.isRadioTransmitting());
    m_monitor.setKeyed(keyed);
}

// ── Live ───────────────────────────────────────────────────────────────────

QString TxLinearityModel::liveUnavailable() const
{
    if (!m_radio.isConnected()) {
        return tr("Connect a radio to measure your signal.");
    }
    if (!m_radio.txSlice()) {
        return tr("Choose a transmit slice first.");
    }
    if (m_feedback.state == FeedbackState::Connected) {
        return passband(false) ? QString()
                               : tr("Your transmit frequency is outside the feedback panadapter. "
                                    "Center it on your frequency.");
    }
    if (isCwMode(m_radio.txSlice()->mode())) {
        return tr("CW does not pass through AetherTX. Set up feedback from the radio to measure it.");
    }
    if (!m_aetherTxInPath || !m_aetherTxInPath()) {
        return tr("Your microphone does not pass through AetherTX, and no feedback from the radio "
                  "is set up, so there is nothing to measure.");
    }
    return {};
}

std::optional<txlin::LivePassband> TxLinearityModel::passband(bool audio) const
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
    if (audio) {
        // The strip's audio looks the same whatever the radio does with it.
        out.mode = txlin::LiveMode::Voice;
        out.lowHz = low;
        out.highHz = high;
        return out;
    }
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

void TxLinearityModel::updateLiveConfig()
{
    txlin::LiveConfig config;
    const bool feedback = m_feedback.state == FeedbackState::Connected;
    if (feedback || liveUnavailable().isEmpty()) {
        if (const auto pass = passband(!feedback)) {
            config.source = feedback ? txlin::LiveSource::RadioOutput : txlin::LiveSource::AetherTxOutput;
            config.passband = *pass;
            config.conditions = conditions().toStdString();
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
                || (!ours && slice && !hearsCarrier(pan->centerMhz(), *slice))) {
                continue;
            }
            const bool free = ours || pan->daxiqChannel() == 0;
            const int rank = (ours ? 4 : 0) + (free ? 2 : 0) + (slice && pan->panId() == slice->panId() ? 1 : 0);
            if (rank <= best) {
                continue;
            }
            best = rank;
            choice.panId = pan->panId();
            choice.blocked = free ? QString()
                : tr("DAX IQ channel %1 already uses the panadapter on %2. Set its IQ channel to None first.")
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
    if (it == choices.cend() || m_controller.running() || m_feedback.state == FeedbackState::Unsupported) {
        return false;
    }
    if (!m_openedPan || m_openedPan->panId() != it->panId) {
        dropFeedback(QString());
        closeFeedbackPan();
    }
    return it->panId.isEmpty() ? openFeedbackPan(antenna) : connectFeedback(it->panId);
}

bool TxLinearityModel::openFeedbackPan(const QString& antenna)
{
    m_feedbackDeclined = false;
    m_feedbackTried = true;
    if (m_radio.isRadioTransmitting()) {
        setFeedback(FeedbackState::NotSetUp, tr("Stop transmitting first, then choose %1 again.").arg(antenna));
        return false;
    }
    m_openingInput = antenna;
    setFeedback(FeedbackState::Connecting, tr("Opening a panadapter on %1.").arg(antenna));
    m_openingDeadline->start();
    const QPointer<TxLinearityModel> alive(this);
    const RadioControlSession session = m_radio.controlSession();
    const ReceiveDispatch sent = m_radio.requestPanCreation(this,
        [alive, session, antenna](const RadioControlReply& reply, PanadapterModel* pan) {
        if (!alive || !alive->m_radio.controlSessionCurrent(session)) {
            return;
        }
        if (reply.kind != RadioControlReply::Kind::Accepted || !pan) {
            if (alive->m_openingInput == antenna) {
                alive->closeFeedbackPan();
                alive->setFeedback(FeedbackState::NotSetUp,
                                   tr("The radio could not open a panadapter on %1.").arg(antenna));
            }
            return;
        }
        const SliceModel* slice = alive->m_radio.txSlice();
        if (alive->m_openingInput != antenna || alive->m_openedPan || !slice) {
            alive->m_radio.removePanadapter(pan->panId());   // the operator chose something else meanwhile
            return;
        }
        alive->m_openedPan = pan;
        connect(pan, &PanadapterModel::rxAntennaChanged, alive, &TxLinearityModel::feedbackPanMoved);
        connect(pan, &PanadapterModel::infoChanged, alive, &TxLinearityModel::feedbackPanMoved);
        PanGeometryRequest place;
        place.centerMhz = carrierHz(*slice) * 1e-6;
        place.bandwidthMhz = 0.1;
        alive->m_radio.requestPanControl(pan, {PanControlField::ReceiveAntenna, antenna});
        if (alive && alive->m_openedPan) {
            alive->m_radio.requestPanDisplay(alive->m_openedPan, {PanDisplayField::Geometry, place});
        }
        if (alive) {
            alive->feedbackPanMoved();
        }
    });
    if (sent == ReceiveDispatch::Unsupported) {
        closeFeedbackPan();
        setFeedback(FeedbackState::NotSetUp,
                    tr("No panadapter is free for %1. Close one, or set one to %1 yourself.").arg(antenna));
        return false;
    }
    return true;
}

// The feedback starts when the radio reports the input and the frequency.
void TxLinearityModel::feedbackPanMoved()
{
    const SliceModel* slice = m_radio.txSlice();
    if (m_openingInput.isEmpty() || !m_openedPan || !slice || m_openedPan->rxAntenna() != m_openingInput
        || !hearsCarrier(m_openedPan->centerMhz(), *slice)) {
        return;
    }
    m_openingInput.clear();
    m_openingDeadline->stop();
    connectFeedback(m_openedPan->panId());
}

// A panadapter opened here goes where the transmitter goes. The operator's own
// stay where they are.
void TxLinearityModel::followCarrier()
{
    const SliceModel* slice = m_radio.txSlice();
    if (!m_openedPan || !m_target || !slice || m_controller.running() || m_radio.isRadioTransmitting()
        || hearsCarrier(m_openedPan->centerMhz(), *slice) || m_followedHz == carrierHz(*slice)) {
        return;
    }
    m_followedHz = carrierHz(*slice);
    PanGeometryRequest place;
    place.centerMhz = m_followedHz * 1e-6;
    m_radio.requestPanDisplay(m_openedPan, {PanDisplayField::Geometry, place});
}

void TxLinearityModel::closeFeedbackPan()
{
    m_followedHz = 0.0;
    m_openingInput.clear();
    m_openingDeadline->stop();
    if (const QPointer<PanadapterModel> pan = std::exchange(m_openedPan, nullptr)) {
        disconnect(pan, nullptr, this, nullptr);
        m_radio.removePanadapter(pan->panId());
    }
}

// Waits for a panadapter on the transmit antenna, a free channel and a pause.
// Over the internet the stream is too much to start unasked.
void TxLinearityModel::startFeedbackByItself()
{
    const SliceModel* slice = m_radio.txSlice();
    if (!active() || m_target || !m_openingInput.isEmpty() || m_feedbackTried || m_feedbackDeclined || !slice
        || m_feedback.state != FeedbackState::NotSetUp || m_radio.isWan()
        || m_radio.isRadioTransmitting() || freeChannel() == 0) {
        return;
    }
    QString found;
    for (const FeedbackChoice& choice : feedbackChoices()) {
        if (choice.transmitAntenna && choice.blocked.isEmpty()) {
            found = choice.panId;
        }
    }
    if (!found.isEmpty()) {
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
    if (pan->daxiqChannel() != 0) {
        setFeedback(FeedbackState::NotSetUp,
                    tr("DAX IQ channel %1 already uses the panadapter on %2. Set its IQ channel to None first.")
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
                    tr("Feedback resumes when the linearity check is shown again."));
    }
    return true;
}

int TxLinearityModel::freeChannel() const
{
    // The preferred one, else the highest: C-QUAM and WFM use channel 1.
    const DaxIqModel& iq = m_radio.daxIqModel();
    for (int candidate : {TxLinearitySettings::load().daxChannel, 4, 3, 2, 1}) {
        if (!iq.stream(candidate).exists && !iq.createPending(candidate)) {
            return candidate;
        }
    }
    return 0;
}

bool TxLinearityModel::acquireFeedback()
{
    m_feedbackPan = m_radio.panadapter(m_target->panId);
    if (!m_feedbackPan || m_feedbackPan->rxAntenna() != m_target->antenna) {
        dropFeedback(tr("The feedback panadapter changed. Choose the input again."));
        return false;
    }
    DaxIqModel& iq = m_radio.daxIqModel();
    const RadioControlSession session = m_radio.controlSession();
    const QPointer<PanadapterModel> pan = m_feedbackPan;
    const auto bind = [this, session, pan](const QString& id, int channel) {
        return pan && pan->panId() == id && m_radio.controlSessionCurrent(session)
            && m_radio.panadapter(id) == pan
            && m_radio.requestPanIqBinding(pan, channel) != ReceiveDispatch::Unsupported;
    };
    const auto take = [&] {
        m_target->previousRate = iq.requestedSampleRate(m_target->channel);
        if (m_iqRateDebt && m_iqRateDebt->channel == m_target->channel) {
            m_target->previousRate = m_iqRateDebt->rate;
            m_iqRateDebt.reset();
        }
        iq.setSampleRate(m_target->channel, iq.sampleRateForPreference(kIqRate));
        if (m_lease->acquire(m_target->panId, bind)) {
            return true;
        }
        iq.setSampleRate(m_target->channel, m_target->previousRate);
        return false;
    };
    // The lease of the last time waits for its own stream's removal. Any other
    // use of that channel means taking a free one instead.
    if (!m_lease || !take()) {
        m_target->channel = freeChannel();
        if (m_target->channel == 0) {
            dropFeedback(tr("All four DAX IQ channels are in use. Free one first."));
            return false;
        }
        makeLease();
        if (!take()) {
            dropFeedback(tr("The feedback stream could not be started."));
            return false;
        }
    }
    m_panAntennaConn = connect(m_feedbackPan, &PanadapterModel::rxAntennaChanged, this,
                               [this](const QString& antenna) {
        if (m_target && antenna != m_target->antenna) {
            dropFeedback(tr("The feedback panadapter moved to another antenna. Choose the input again."));
        }
    });
    m_capture = std::make_unique<txlin::IqStreamCapture>(
        kIqFullScale, QStringLiteral("%1 on %2").arg(m_radio.model(), m_target->antenna).toStdString());
    m_controller.setCaptureSource(m_capture.get());
    setFeedback(FeedbackState::Connecting, tr("Waiting for the feedback stream."));
    qCInfo(lcTransmit) << "TX linearity: feedback requested from pan" << m_target->panId
                       << "antenna" << m_target->antenna << "IQ channel" << m_target->channel;
    return true;
}

void TxLinearityModel::makeLease()
{
    discardLease();
    m_lease = std::make_unique<DaxIqChannelLease>(m_radio, m_target->channel);
    connect(m_lease.get(), &DaxIqChannelLease::iqSamples, this, &TxLinearityModel::onFeedbackIq);
    connect(m_lease.get(), &DaxIqChannelLease::iqGap, this, [this] {
        m_monitor.noteGap();
        if (m_capture) {
            m_capture->noteGap();
        }
    });
    connect(m_lease.get(), &DaxIqChannelLease::lost, this, [this, lease = m_lease.get()] {
        if (lease == m_lease.get()) {
            dropFeedback(tr("The radio refused the feedback stream, or something else took it."));
        }
    }, Qt::QueuedConnection);
}

void TxLinearityModel::discardLease()
{
    if (m_lease) {
        disconnect(m_lease.get(), nullptr, this, nullptr);
        m_lease.release()->deleteLater();   // may be inside its own signal
    }
}

void TxLinearityModel::releaseFeedback()
{
    // First, because its signals come back here and release the lease.
    m_controller.stopRun(txlin::AbortReason::CaptureLost);
    if (!m_capture) {
        return;
    }
    disconnect(m_panAntennaConn);
    m_controller.setCaptureSource(nullptr);
    m_capture.reset();
    // The lease removes the stream; the pan's IQ channel goes back to None and
    // the operator's own rate choice is restored.
    const bool held = m_lease->isHeld();
    if (held && m_feedbackPan && m_radio.panadapter(m_target->panId) == m_feedbackPan) {
        m_radio.requestPanIqBinding(m_feedbackPan, 0);
    }
    if (m_target->previousRate > 0) {
        m_iqRateDebt = IqRateDebt{m_target->channel, m_target->previousRate};
        restoreIqRate();
    }
    m_lease->release();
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
    if (now == iq.sampleRateForPreference(kIqRate)) {   // else the operator chose another meanwhile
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
    setFeedback(FeedbackState::NotSetUp,
                why.isEmpty() ? kChooseInput()
                              : why);
    updateLiveConfig();
}

void TxLinearityModel::disconnectFeedback()
{
    m_feedbackDeclined = true;
    const bool opening = !m_openingInput.isEmpty();
    m_controller.stopRun(txlin::AbortReason::OperatorStop);
    dropFeedback(QString());
    closeFeedbackPan();
    if (opening) {
        setFeedback(FeedbackState::NotSetUp, kChooseInput());
    }
}

void TxLinearityModel::onFeedbackIq(const QVector<float>& iq, int rate)
{
    if (m_feedback.state != FeedbackState::Connected || m_feedback.sampleRateHz != rate) {
        m_feedback.sampleRateHz = rate;
        m_feedback.state = FeedbackState::Connecting;   // force the change through
        setFeedback(FeedbackState::Connected,
                    tr("Hearing the radio's output on %1.").arg(m_target->antenna));
        updateLiveConfig();
    }
    m_monitor.submitIq(iq, rate);
    if (m_capture) {
        m_capture->feed({iq.constData(), std::size_t(iq.size())}, double(rate));
    }
}

// ── Two-tone test ──────────────────────────────────────────────────────────

TxLinearityModel::CorrectionState TxLinearityModel::correctionState() const
{
    CorrectionState out;
    const TransmitModel& tx = m_radio.transmitModel();
    out.available = m_radio.isConnected() && tx.apdConfigurable();
    if (!out.available) {
        out.text = tr("This radio reports no adaptive predistortion on this band, so there is "
                      "nothing to compare.");
        return out;
    }
    out.enabled = tx.apdEnabled();
    const std::optional<ApdLifecycleState> stage = tx.apdLifecycleState();
    out.applied = out.enabled
        && (stage ? *stage == ApdLifecycleState::Active || *stage == ApdLifecycleState::Hold
                  : tx.apdEqualizerActive());
    out.text = !out.enabled ? tr("Off")
        : out.applied       ? tr("On and correcting")
        : stage             ? tr("On, but not correcting yet: %1")
                                  .arg(TransmitModel::apdLifecycleStateName(*stage))
                            : tr("On, but not correcting yet");
    return out;
}

QString TxLinearityModel::testUnavailable() const
{
    if (!m_radio.isConnected()) {
        return tr("Connect a radio first.");
    }
    const RadioCapabilities caps = m_radio.backendCapabilities();
    if (!caps.canTransmit || !caps.twoToneGenerator) {
        return tr("This radio has no two-tone generator, so the test cannot run on it.");
    }
    if (m_feedback.state == FeedbackState::Unsupported) {
        return m_feedback.text;
    }
    const SliceModel* slice = m_radio.txSlice();
    if (!slice) {
        return tr("Choose a transmit slice first.");
    }
    if (!isUpperSideband(slice->mode()) && !isLowerSideband(slice->mode())) {
        return tr("Set the transmit slice to USB or LSB: the test tones are audio tones.");
    }
    const TransmitModel& tx = m_radio.transmitModel();
    if (tx.txFilterLow() > kToneLowHz - 100.0 || tx.txFilterHigh() < kToneHighHz + 100.0) {
        return tr("The transmit filter cuts off a test tone. It must pass 600 to 2000 Hz.");
    }
    return {};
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

void TxLinearityModel::setLoadConfirmed(bool confirmed)
{
    m_confirmedFor = confirmed ? testContext() : std::nullopt;
    if (m_confirmedFor) {
        m_confirmedAtMs = m_controller.nowMs();
        m_controller.safety().confirmDummyLoad();
        watchTestContext();
        m_countdown->start();
    } else {
        m_controller.safety().clearDummyLoadConfirmation();
    }
    m_refusal.clear();
    updateDiagnostic();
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

void TxLinearityModel::checkTestContext()
{
    const bool running = m_controller.running();
    if (!running && !loadConfirmed()) {
        return;
    }
    const std::optional<TestContext>& was = running ? m_runContext : m_confirmedFor;
    const std::optional<TestContext> now = testContext();
    const double span = running ? 1.0 : kConfirmedSpanHz;
    const bool same = was && now && was->serial == now->serial && was->sliceId == now->sliceId
        && was->mode == now->mode && was->antenna == now->antenna
        && std::abs(was->carrierHz - now->carrierHz) <= span;
    if (running) {
        if (!same) {
            m_controller.stopRun(txlin::AbortReason::ConditionsChanged);
        }
        return;
    }
    const bool expired = m_controller.nowMs() - m_confirmedAtMs >= kConfirmationMs;
    if (!same || expired) {
        setLoadConfirmed(false);
        m_refusal = expired ? tr("The confirmation is more than five minutes old. Confirm again")
                            : tr("The frequency, mode, transmit slice or transmit antenna changed. "
                                 "Confirm again");
        updateDiagnostic();
    }
}

bool TxLinearityModel::startTwoToneTest(QObject* view)
{
    checkTestContext();
    m_refusal.clear();
    m_radioRefusal.clear();
    m_diagnostic.warnings.clear();
    const auto refuse = [this](const QString& why) {
        m_refusal = why;
        updateDiagnostic();
        return false;
    };
    if (m_controller.running()) {
        return refuse(tr("A test is already running."));
    }
    const QString blocked = testUnavailable();
    if (!blocked.isEmpty()) {
        return refuse(blocked);
    }
    const TransmitModel& tx = m_radio.transmitModel();
    if (tx.isTransmitting() || tx.isTuning() || m_radio.isRadioTransmitting()
        || m_radio.isRadioUnkeying()) {
        return refuse(tr("The radio is already transmitting. Stop that first."));
    }
    if (m_feedback.state != FeedbackState::Connected || !m_feedbackPan) {
        return refuse(tr("No feedback is arriving yet. Choose the sampler input that hears the radio."));
    }
    if (!active()) {
        return refuse(tr("Open the linearity check first, so the Stop button is in reach."));
    }

    const TxLinearitySettings settings = TxLinearitySettings::load();
    txlin::RunRequest request;
    toneFrequencies(request.tone1Hz, request.tone2Hz);
    request.maxOrder = settings.maxOrder;
    request.captureReady = true;
    if (m_bandPlan) {
        const double centerMhz = 0.5e-6 * (request.tone1Hz + request.tone2Hz);
        for (const BandPlanManager::Region& region :
             m_bandPlan->contiguousRegionsForBand(centerMhz - 2.0, centerMhz + 2.0)) {
            request.allocations.push_back({region.lowMhz * 1e6, region.highMhz * 1e6});
        }
    }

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
    m_runContext = testContext();
    if (!m_controller.startRun(request, config)) {
        return false;
    }
    m_runView = view;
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
    m_controller.stopRun(txlin::AbortReason::OperatorStop);
}

void TxLinearityModel::loadOwedTuneMode()
{
    if (!m_radio.isConnected() || m_radio.isTxSessionClosing() || m_radio.serial() == m_owedSerial) {
        return;
    }
    m_owedSerial = m_radio.serial();
    m_owedTuneMode = TxLinearitySettings::owedTuneMode(*m_owedSerial);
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
    TxLinearitySettings::setOwedTuneMode(m_radio.serial(), mode);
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
    if (MeterModel::vitalIsFresh(meters.hasPaTemp(), meters.paTempAgeMs())) {
        out.telemetry.paTempC = meters.paTemp();
    }
    if (MeterModel::vitalIsFresh(meters.hasSupplyVoltage(), meters.supplyVoltsAgeMs())) {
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
    if (!sameCorrection(entry.correction, m_runCorrection)) {
        entry.correction.applied = false;
        entry.correction.text = tr("Changed during the test");
    }
    m_diagnostic.latest = entry;
    // An overloaded capture is never valid, and must not replace a good one.
    if (result.valid && !result.clipped && entry.correction.available) {
        if (!entry.correction.enabled) {
            m_diagnostic.correctionOff = entry;
        } else {
            m_diagnostic.correctionOn = entry;
        }
    }
    updateComparison();
    updateDiagnostic();
}

void TxLinearityModel::updateComparison()
{
    Comparison& out = m_diagnostic.comparison;
    out = {};
    const auto& off = m_diagnostic.correctionOff;
    const auto& on = m_diagnostic.correctionOn;
    if (!off || !on) {
        out.reason = !off && !on ? tr("Run the test once with predistortion off and once with it on.")
            : !off               ? tr("Now run the test with predistortion off.")
                                 : tr("Now run the test with predistortion on.");
        return;
    }
    if (!on->correction.applied) {
        out.reason = tr("The radio was not correcting during the test with predistortion on, so there "
                        "is no difference to show.");
        return;
    }
    if (off->conditions != on->conditions) {
        out.reason = tr("Frequency, power, mode or feedback changed between the two tests. Run both again.");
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
        out.reason = tr("No product was above the noise floor in both tests.");
    }
}

void TxLinearityModel::clearTestResults()
{
    m_diagnostic.latest.reset();
    m_diagnostic.correctionOff.reset();
    m_diagnostic.correctionOn.reset();
    m_diagnostic.warnings.clear();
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

void TxLinearityModel::updateDiagnostic()
{
    Diagnostic& d = m_diagnostic;
    const QString blocked = testUnavailable();
    const bool running = m_controller.running();
    const bool connected = m_feedback.state == FeedbackState::Connected;
    const TransmitModel& tx = m_radio.transmitModel();

    d.tunePower = tx.tunePower();
    d.correction = correctionState();
    d.remainingMs = m_controller.remainingMs();
    d.limitMs = m_controller.safety().limits().maxTransmitMs;
    d.cooldownMs = m_controller.safety().cooldownRemainingMs(m_controller.nowMs());
    d.steps = {
        {tr("Choose the sampler input that hears the radio's output"), connected},
        {tr("Connect a dummy load, or confirm that the frequency is clear"), loadConfirmed() || running},
    };
    d.state = running                       ? TestState::Running
        : !blocked.isEmpty()                ? TestState::Unavailable
        : d.cooldownMs > 0                  ? TestState::CoolingDown
        : connected && loadConfirmed()      ? TestState::Ready
        : d.latest                          ? TestState::Finished
                                            : TestState::SettingUp;
    d.reason = running ? QString() : !blocked.isEmpty() ? blocked : m_refusal;

    // A sampler on INTERNAL shares the receiver port with the feedback.
    const SliceModel* slice = m_radio.txSlice();
    static const QString kSamplerWarning =
        tr("The predistortion sampler is set to INTERNAL. A panadapter on another receive port can stop "
           "it from training; use one on the transmit antenna.");
    d.warnings.removeAll(kSamplerWarning);
    // The app's own limits run in the app.
    static const QString kNoRadioTimeout =
        tr("The radio's own transmit time-out is off. Set one in Radio Setup, Transmit: it is what ends the "
           "transmission if this app stops responding.");
    d.warnings.removeAll(kNoRadioTimeout);
    if (blocked.isEmpty() && tx.interlockTimeout() <= 0) {
        d.warnings.append(kNoRadioTimeout);
    }
    if (d.correction.enabled && connected && slice && m_target
        && m_target->antenna != slice->txAntenna()
        && tx.apdSampler(slice->txAntenna()).selected == QLatin1String("INTERNAL")) {
        d.warnings.append(kSamplerWarning);
    }
    emit diagnosticChanged();
}

} // namespace AetherSDR
