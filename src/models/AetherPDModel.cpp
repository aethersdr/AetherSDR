#include "models/AetherPDModel.h"

#include "core/LogManager.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TxLinearityModel.h"

#include <QScopedValueRollback>

#include <cmath>
#include <utility>

namespace AetherSDR {

AetherPDModel::AetherPDModel(RadioModel& radio, TxLinearityModel& linearity, QObject* parent)
    : QObject(parent), m_radio(radio), m_linearity(linearity)
{
    connect(&radio, &RadioModel::predistortionStatusChanged, this, &AetherPDModel::onStatus);
    connect(&radio, &RadioModel::connectionStateChanged, this, [this](bool connected) {
        m_why.clear();
        if (!connected) { turnOff({}); }
        emit changed();
    });
    // While it runs, the status arrives ten times a second and is the clock for
    // review(). These are for the time before, and for what should not wait.
    connect(&linearity, &TxLinearityModel::feedbackChanged, this, &AetherPDModel::review);
    connect(&radio.transmitModel(), &TransmitModel::apdStateChanged, this, &AetherPDModel::review);
    connect(&radio.transmitModel(), &TransmitModel::micStateChanged, this, &AetherPDModel::review);
    linearity.setFeedbackTap([this](std::span<const float> iq, double fullScale, bool gap) {
        m_radio.submitPredistortionFeedback(iq, fullScale, gap);
    });
}

AetherPDModel::~AetherPDModel()
{
    m_linearity.setFeedbackTap({});
    if (m_on) {
        (void)m_radio.requestPredistortion({});
        m_linearity.holdForPredistortion(false);
    }
}

bool AetherPDModel::offered() const
{
    return m_radio.isConnected() && m_radio.backendCapabilities().desktopPredistortion.has_value();
}

QString AetherPDModel::problem() const
{
    if (!m_radio.isConnected()) { return tr("Connect a radio"); }
    const auto host = m_radio.backendCapabilities().desktopPredistortion;
    if (!host) { return tr("AetherPD needs a FlexRadio on the local network"); }
    if (!host->built) { return tr("AetherPD is available on Linux only for now"); }
    const SliceModel* slice = m_radio.txSlice();
    if (!slice) { return tr("Choose a transmit slice"); }
    const QString mode = slice->mode();
    if (mode != QLatin1String("USB") && mode != QLatin1String("LSB")) {
        return tr("AetherPD works in USB and LSB");
    }
    const TransmitModel& tx = m_radio.transmitModel();
    if (tx.apdEnabled()) { return tr("Turn the radio's own predistortion (APD) off first"); }
    for (const SliceModel* other : m_radio.slices()) {
        if (other->mode() == QLatin1String("RAD2")) { return tr("Close the RADE V2 slice first"); }
        if (other->mode() == QLatin1String("PD")) { return tr("Take the slice out of the radio's PD mode first"); }
    }
    if (tx.micSelection() != QLatin1String("PC")) {
        return tr("Choose the PC microphone: the audio has to pass through this computer");
    }
    return {};
}

QString AetherPDModel::about() const
{
    QString text = tr("AetherPD listens to your transmitted signal through the sampler input and"
                      " bends the audio the other way, so that the amplifier's distortion cancels out.");
    const auto host = m_radio.backendCapabilities().desktopPredistortion;
    if (host && host->built && !host->measured) {
        text += QLatin1Char('\n') + tr("Experimental: not yet measured on this radio model.");
    }
    return text;
}

void AetherPDModel::setOn(bool on)
{
    if (!on) {
        m_why.clear();
        turnOff({});
        emit changed();
        return;
    }
    if (m_on) { return; }
    m_why = problem();
    if (m_why.isEmpty() && m_radio.isRadioTransmitting()) { m_why = tr("Stop transmitting first"); }
    if (m_why.isEmpty() && m_linearity.diagnostic().state == TxLinearityModel::TestState::Running) {
        m_why = tr("Stop the two-tone test first");
    }
    if (m_why.isEmpty()) {
        m_on = true;
        m_bypassed = false;
        m_linearity.holdForPredistortion(true);
        review();
    }
    emit changed();
}

void AetherPDModel::setBypassed(bool bypassed)
{
    if (!m_on || bypassed == m_bypassed) { return; }
    m_bypassed = bypassed;
    (void)m_radio.requestPredistortion({PredistortionRequest::Action::Correct, {}, !bypassed});
    emit changed();
}

void AetherPDModel::relearn()
{
    if (m_on) { (void)m_radio.requestPredistortion({PredistortionRequest::Action::Relearn, {}, true}); }
}

// The radio's path is let go first: the feedback is held until nothing uses it.
void AetherPDModel::turnOff(const QString& why)
{
    if (!m_on) { return; }
    m_on = m_bypassed = false;
    m_why = why;
    if (!why.isEmpty()) { qCInfo(lcTransmit) << "AetherPD turned off:" << why; }
    if (m_status.engaged()) { (void)m_radio.requestPredistortion({}); }
    m_linearity.holdForPredistortion(false);
    emit changed();
}

void AetherPDModel::onStatus(const PredistortionStatus& status)
{
    const bool ended = m_status.engaged() && !status.engaged();
    m_status = status;
    if (ended && m_on) {
        turnOff(status.reason.isEmpty() ? tr("The radio ended it") : status.reason);
    } else {
        review();
    }
    emit changed();
}

AetherPDModel::Station AetherPDModel::station() const
{
    const SliceModel* slice = m_radio.txSlice();
    const TransmitModel& tx = m_radio.transmitModel();
    const AmpModel& amp = m_radio.amplifier();
    const TunerModel& tuner = m_radio.tunerModel();
    return {slice ? std::llround(slice->frequency() * 1e6) + (slice->xitOn() ? slice->xitFreq() : 0) : 0,
            slice ? slice->txAntenna() : QString(), m_linearity.feedbackInput(), tx.rfPower(), amp.operate(),
            tuner.isOperate(), tuner.isBypass(), tuner.relayC1(), tuner.relayL(), tuner.relayC2()};
}

PredistortionPath AetherPDModel::path() const
{
    PredistortionPath out;
    const SliceModel* slice = m_radio.txSlice();
    if (!slice) { return out; }
    const TransmitModel& tx = m_radio.transmitModel();
    out.sliceId = slice->sliceId();
    out.lower = slice->mode() == QLatin1String("LSB");
    out.rxLowHz = slice->filterLow();
    out.rxHighHz = slice->filterHigh();
    out.txLowHz = tx.txFilterLow();
    out.txHighHz = tx.txFilterHigh();
    if (const auto offset = m_linearity.carrierOffsetHz()) {
        // The whole signal and its products have to be inside.
        const int rate = m_linearity.feedback().sampleRateHz;
        if (std::abs(*offset) <= rate / 2 - 10000) {
            out.txMinusCenterHz = *offset;
            out.feedbackRateHz = rate;
        }
    }
    return out;
}

void AetherPDModel::review()
{
    if (!m_on || m_reviewing) { return; }
    const QScopedValueRollback<bool> guard(m_reviewing, true);
    using Action = PredistortionRequest::Action;
    if (const QString why = problem(); !why.isEmpty()) {
        turnOff(why);
        return;
    }
    const auto feedback = m_linearity.feedback().state;
    const PredistortionPath now = path();
    m_outside = now.feedbackRateHz == 0 && m_linearity.carrierOffsetHz().has_value();
    if (!m_status.engaged()) {
        if (feedback == TxLinearityModel::FeedbackState::Unsupported
            || (feedback == TxLinearityModel::FeedbackState::NotSetUp && m_linearity.feedbackInput().isEmpty())) {
            turnOff(tr("Choose a sampler input first"));
        } else if ((now.feedbackRateHz > 0 || m_outside) && !m_radio.isRadioTransmitting()) {
            m_path = now;
            m_station = station();
            if (m_radio.requestPredistortion({Action::Engage, now, true}) == ReceiveDispatch::Unsupported) {
                turnOff(tr("AetherPD could not start: no free network port or no answer from the radio"));
            }
        }
        return;
    }
    if (now.sliceId != m_status.sliceId) {
        turnOff(tr("Another slice transmits now"));
        return;
    }
    if (const Station at = station(); at != m_station) {
        m_station = at;
        (void)m_radio.requestPredistortion({Action::Relearn, {}, true});
    }
    if (now != m_path && now.valid()
        && m_radio.requestPredistortion({Action::Move, now, true}) == ReceiveDispatch::Dispatched) {
        m_path = now;
    }
}

bool AetherPDModel::fault() const
{
    using State = PredistortionStatus::State;
    return (!m_on && !m_why.isEmpty()) || m_status.state == State::Fault || m_status.state == State::Lost;
}

QString AetherPDModel::text() const
{
    using State = PredistortionStatus::State;
    const PredistortionStatus& s = m_status;
    if (!m_on) {
        return s.engaged() ? tr("AetherPD goes off after this transmission") : m_why;
    }
    const auto level = [&s] {
        return s.peakFeedback > 0
            ? tr("sampler %1 dB below full").arg(-20 * std::log10(s.peakFeedback), 0, 'f', 0) : tr("no sample yet");
    };
    switch (s.state) {
    case State::Off: return tr("AetherPD waits for the sampler input");
    case State::Starting: return tr("AetherPD starts");
    case State::Waiting:
        return m_outside ? tr("Cannot correct here: move the panadapter's center closer to your frequency")
            : m_path.feedbackRateHz == 0 ? tr("AetherPD has no sampler input and cannot correct")
            : m_bypassed                  ? tr("AetherPD ready, correction bypassed")
                                          : tr("AetherPD ready: transmit to calibrate");
    case State::Uncorrected:
        return m_bypassed ? tr("AetherPD bypassed: your signal is not corrected")
            : m_outside   ? tr("Not corrected: move the panadapter's center closer to your frequency")
                          : tr("Not corrected: the path changed during this transmission");
    case State::Searching:
        if (s.peakFeedback >= 0.99) { return tr("Not corrected: the sampler input is overloaded. Add attenuation"); }
        return s.held ? tr("Correcting as before, checking (%1)").arg(level())
                      : tr("Looking for your signal (%1)").arg(level());
    case State::Learning:
        return s.held          ? tr("Correcting as before, calibrating")
            : s.loudEnough     ? tr("Calibrating (%1)").arg(level())
                               : tr("Calibrating: your loudest syllables do not reach full drive yet");
    case State::Correcting: return tr("Correcting (%1)").arg(level());
    case State::Lost:
        return s.peakFeedback >= 0.99 ? tr("Not corrected: the sampler input is overloaded. Add attenuation")
                                      : tr("Not corrected: the sampler signal was lost");
    case State::Fault: return tr("AetherPD stopped the audio after an error. Turn it off and on");
    }
    return {};
}

QString AetherPDModel::details() const
{
    const PredistortionStatus& s = m_status;
    const auto host = m_radio.backendCapabilities().desktopPredistortion;
    return QStringLiteral("AetherPD %1, %2, firmware %3, measured model %4\n"
                          "state %5 (%6), bypassed %7, %8\n"
                          "transmit filter %9 to %10 Hz, carrier %11 Hz from the sampler's center, %12 Hz I/Q\n")
               .arg(m_on ? "on" : "off", m_radio.model(), m_radio.softwareVersion(),
                    host && host->measured ? "yes" : "no")
               .arg(int(s.state)).arg(text()).arg(m_bypassed ? "yes" : "no", m_path.lower ? "LSB" : "USB")
               .arg(m_path.txLowHz).arg(m_path.txHighHz).arg(m_path.txMinusCenterHz, 0, 'f', 0)
               .arg(m_path.feedbackRateHz)
        + QStringLiteral("delay %1 ms, coherence %2, fits %3, started over %4, held %5\n"
                         "peak drive %6, peak sampler %7, sampler gaps %8, blocks without audio %9,"
                         " worst answer %10 ms\n")
               .arg(s.delayMs, 0, 'f', 1).arg(s.coherence, 0, 'f', 4).arg(s.fits).arg(s.relearned)
               .arg(s.held ? "yes" : "no").arg(s.peakDrive, 0, 'f', 2).arg(s.peakFeedback, 0, 'f', 3)
               .arg(s.feedbackGaps).arg(s.missingAudio).arg(s.worstAnswerMs, 0, 'f', 2);
}

} // namespace AetherSDR
