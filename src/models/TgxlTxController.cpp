#include "TgxlTxController.h"
#include "RadioModel.h"
#include "SliceModel.h"
#include "TransmitModel.h"
#include "TunerModel.h"
#include "core/LogManager.h"

#include <QScopedValueRollback>

#include <cmath>
#include <cstdlib>
#include <utility>

namespace AetherSDR {

namespace {

int transmitFrequencyKhz(RadioModel* radio)
{
    if (!radio) {
        return 0;
    }
    double mhz = radio->transmitModel().transmitFreq();
    if (!(std::isfinite(mhz) && mhz >= 0.001 && mhz < 1000.0)) {
        if (const SliceModel* tx = radio->txSlice()) {
            mhz = tx->frequency();
        }
    }
    return std::isfinite(mhz) && mhz >= 0.001 && mhz < 1000.0
        ? static_cast<int>(std::llround(mhz * 1000.0))
        : 0;
}

} // namespace

TgxlTxController::TgxlTxController(RadioModel* radio, TunerModel* tuner, QObject* parent)
    : QObject(parent)
    , m_radio(radio)
    , m_tuner(tuner)
{
    m_deadline.setParent(this);
    m_deadline.setObjectName(QStringLiteral("tgxlTxDeadline"));
    m_deadline.setSingleShot(true);
    connect(&m_deadline, &QTimer::timeout, this, &TgxlTxController::onTimeout);

    m_settleTimer.setParent(this);
    m_settleTimer.setObjectName(QStringLiteral("tgxlTxSettle"));
    m_settleTimer.setSingleShot(true);
    connect(&m_settleTimer, &QTimer::timeout, this, &TgxlTxController::triggerAutotune);

    if (m_tuner) {
        connect(m_tuner, &TunerModel::tuningChanged, this, &TgxlTxController::onTunerTuningChanged);
        connect(m_tuner, &TunerModel::alertReceived, this, &TgxlTxController::onTunerAlertReceived);
        connect(m_tuner, &TunerModel::metersChanged, this, [this](float fwdPower, float, float, float) {
            if (m_phase == Phase::StartingCarrier && fwdPower >= kMinCarrierWatts) {
                m_sawFreshFwdPower = true;
                evaluateCarrierReady();
            }
        });
        connect(m_tuner, &TunerModel::stateChanged, this, &TgxlTxController::refresh);
        connect(m_tuner, &TunerModel::directConnectionChanged, this, [this](bool connected) {
            if (!connected && busy()) {
                if (m_phase == Phase::Cancelling) {
                    finishCancel();
                } else {
                    stop(tr("TGXL disconnected; carrier stopped."), false);
                }
            }
        });
        connect(m_tuner, &TunerModel::autotuneRefused, this, [this](const QString& message) {
            if (m_phase == Phase::WaitingForTunerStart) {
                stop(message, false);
            }
        });
    }

    if (m_radio) {
        connect(m_radio, &RadioModel::connectionStateChanged, this, [this](bool connected) {
            if (!connected && busy()) {
                if (m_phase == Phase::Cancelling) {
                    finishCancel();
                } else {
                    const bool tunerActive = m_tuner && m_tuner->isTuning();
                    stop(tr("Radio disconnected; tune canceled."), tunerActive, tunerActive);
                }
            }
        });
        connect(m_radio, &RadioModel::capabilitiesChanged, this, &TgxlTxController::refresh);
        connect(m_radio, &RadioModel::radioTransmittingChanged, this, [this](bool) {
            if (m_phase == Phase::StartingCarrier) {
                evaluateCarrierReady();
            }
        });
        connect(m_radio, &RadioModel::radioTransmitConfirmed, this, [this](bool keyed) {
            if (keyed && m_phase == Phase::StartingCarrier) {
                evaluateCarrierReady();
            }
        });
        connect(&m_radio->transmitModel(), &TransmitModel::transmittingChanged, this, [this](bool) {
            if (m_phase == Phase::StartingCarrier) {
                evaluateCarrierReady();
            }
        });
        connect(&m_radio->transmitModel(), &TransmitModel::tuneChanged, this, &TgxlTxController::refresh);
        connect(&m_radio->transmitModel(), &TransmitModel::stateChanged, this, &TgxlTxController::refresh);
    }
}

TgxlTxController::~TgxlTxController()
{
    m_deadline.stop();
    m_settleTimer.stop();
    if (m_tuner) {
        disconnect(m_tuner, nullptr, this, nullptr);
    }
    if (m_radio) {
        disconnect(m_radio, nullptr, this, nullptr);
        disconnect(&m_radio->transmitModel(), nullptr, this, nullptr);
    }
    const bool active = m_phase != Phase::Idle && m_phase != Phase::Cancelling;
    m_phase = Phase::Idle;
    const auto carrier = std::exchange(m_carrier, {});
    if (active) {
        const bool abortTuner = m_tuner && m_tuner->hasDirectConnection() && m_tuner->isTuning();
        if (abortTuner) {
            m_tuner->abortTune();
        }
        carrier.stop();
    }
}

void TgxlTxController::setTimingsForTest(int fwdReadySettleMs, int txConfirmSettleMs,
                                         int carrierWaitTimeoutMs, int tunerStartTimeoutMs,
                                         int tuneTimeoutMs, int cancelSettleMs)
{
    m_fwdReadySettleMs = fwdReadySettleMs;
    m_txConfirmSettleMs = txConfirmSettleMs;
    m_carrierWaitTimeoutMs = carrierWaitTimeoutMs;
    m_tunerStartTimeoutMs = tunerStartTimeoutMs;
    m_tuneTimeoutMs = tuneTimeoutMs;
    m_cancelSettleMs = cancelSettleMs;
}

QString TgxlTxController::unavailableReason() const
{
    if (!m_radio || !m_radio->isConnected()) {
        return tr("Connect a radio first.");
    }
    if (!m_tuner || !m_tuner->hasDirectConnection()) {
        return tr("Connect TGXL directly first.");
    }
    if (!m_tuner->handle().isEmpty()) {
        return tr("Radio-relayed TGXL handles tuning directly.");
    }
    if (!m_tuner->isOperate()) {
        return tr("Switch TGXL out of STANDBY before tuning.");
    }
    if (m_tuner->hasPortInfo() && !m_tuner->isBypass()) {
        const TunerPortInfo& activePort = m_tuner->activePort() == 2
            ? m_tuner->portB() : m_tuner->portA();
        if (activePort.bypassed) {
            return tr("TGXL is bypassed on this band; disable band bypass before tuning.");
        }
    }
    if (m_tuner->isTuning() || busy()) {
        return tr("TGXL tune is already in progress.");
    }
    const TransmitModel& tx = m_radio->transmitModel();
    if (!m_radio->backendCapabilities().canTransmit || !tx.tuneAvailable()) {
        return tr("Tune carrier is unavailable for this radio or mode.");
    }
    if (tx.isTransmitting() || tx.isMox() || tx.isTuning() || m_radio->isRadioTransmitting()) {
        return tr("Stop transmitting before starting TGXL tune.");
    }
    return {};
}

bool TgxlTxController::originalIntentValid() const
{
    if (!m_radio || !m_radio->isConnected()) {
        return false;
    }
    if (!m_tuner || !m_tuner->hasDirectConnection() || !m_tuner->handle().isEmpty()
        || !m_tuner->isOperate()) {
        return false;
    }
    if (!m_carrier.valid() || !m_carrier.belongsTo(m_radio)) {
        return false;
    }
    const TransmitModel& tx = m_radio->transmitModel();
    if (!m_radio->backendCapabilities().canTransmit || !tx.tuneAvailable() || !tx.isTuning()) {
        return false;
    }
    if (m_startFreqKhz > 0) {
        const int nowKhz = transmitFrequencyKhz(m_radio);
        if (nowKhz > 0 && std::abs(nowKhz - m_startFreqKhz) > 1) {
            return false;
        }
    }
    return true;
}

bool TgxlTxController::start(const TxController::Input& carrier)
{
    if (busy()) {
        return false;
    }
    if (!carrier.valid() || !carrier.belongsTo(m_radio)) {
        emit noticeRaised(tr("Tune carrier request could not be authorized."));
        return false;
    }
    if (const QString reason = unavailableReason(); !reason.isEmpty()) {
        emit noticeRaised(reason);
        return false;
    }

    m_carrier = carrier;
    m_startFreqKhz = transmitFrequencyKhz(m_radio);
    m_sawFreshFwdPower = false;
    m_phase = Phase::StartingCarrier;
    m_deadline.start(m_carrierWaitTimeoutMs);
    emit busyChanged(true);

    qCDebug(lcTuner) << "TgxlTxController: starting radio tune carrier before TGXL autotune";
    if (!m_carrier.start()) {
        stop(tr("Radio refused the tune carrier."), false);
        return false;
    }
    evaluateCarrierReady();
    return busy();
}

void TgxlTxController::evaluateCarrierReady()
{
    if (m_phase != Phase::StartingCarrier) {
        return;
    }
    if (!originalIntentValid()) {
        stop(tr("Tune canceled: radio, tuner, frequency or authorization changed."), false);
        return;
    }
    if (m_sawFreshFwdPower) {
        scheduleAutotune(m_fwdReadySettleMs);
        return;
    }
    const TransmitModel& tx = m_radio->transmitModel();
    if (m_radio->isRadioTransmitting() || tx.isTransmitting() || tx.isMox()) {
        scheduleAutotune(m_txConfirmSettleMs);
    }
}

void TgxlTxController::scheduleAutotune(int delayMs)
{
    if (delayMs <= 0) {
        m_settleTimer.stop();
        triggerAutotune();
        return;
    }
    if (!m_settleTimer.isActive() || m_settleTimer.remainingTime() > delayMs) {
        m_settleTimer.start(delayMs);
    }
}

void TgxlTxController::triggerAutotune()
{
    if (m_phase != Phase::StartingCarrier) {
        return;
    }
    if (!originalIntentValid()) {
        stop(tr("Tune canceled: radio, tuner, frequency or authorization changed."), false);
        return;
    }
    if (m_tuner->isTuning()) {
        stop(tr("TGXL tune is already in progress."), false);
        return;
    }
    m_phase = Phase::WaitingForTunerStart;
    m_deadline.start(m_tunerStartTimeoutMs);
    qCDebug(lcTuner) << "TgxlTxController: carrier ready, sending TGXL autotune";
    m_tuner->autoTune();
}

void TgxlTxController::onTunerTuningChanged(bool tuning)
{
    if (m_phase == Phase::StartingCarrier && tuning) {
        qCDebug(lcTuner) << "TgxlTxController: TGXL entered tuning externally during carrier settle";
        stop(tr("TGXL tune is already in progress."), false);
        return;
    }
    if (m_phase == Phase::WaitingForTunerStart && tuning) {
        m_phase = Phase::Tuning;
        m_deadline.start(m_tuneTimeoutMs);
        qCDebug(lcTuner) << "TgxlTxController: TGXL confirmed tuning=1";
        return;
    }
    if (m_phase == Phase::Tuning && !tuning) {
        qCDebug(lcTuner) << "TgxlTxController: TGXL tuning finished, stopping carrier";
        stop({}, false);
        return;
    }
    if (m_phase == Phase::Cancelling && !tuning) {
        qCDebug(lcTuner) << "TgxlTxController: TGXL tuning cleared after cancel";
        finishCancel();
    }
}

void TgxlTxController::onTunerAlertReceived(const QString& text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        return;
    }
    if (m_phase == Phase::Cancelling) {
        // An M| alert does not clear the latched tuning flag, and abortTune()
        // on an idle tuner toggles a fresh tune. Keep busy() fenced until
        // tuning=0 arrives or the cancel settle deadline expires.
        if (m_tuner && m_tuner->isTuning()) {
            qCDebug(lcTuner) << "TgxlTxController: post-cancel alert" << trimmed
                             << "arrived while tuning=1 is still latched; waiting for tuning=0";
            return;
        }
        qCDebug(lcTuner) << "TgxlTxController: TGXL post-cancel alert" << trimmed
                         << "— cancel settled";
        finishCancel();
        return;
    }
    if (m_phase == Phase::WaitingForTunerStart || m_phase == Phase::Tuning) {
        // Any M| alert from the TGXL (e.g. LOW RF POWER, Tuned SWR) means the
        // tuner itself already ended its tune cycle; never re-send autotune.
        // If tuning=1 is still latched, keep busy() fenced (without overwriting
        // the real alert text) until tuning=0 clears so STOP cannot re-trigger.
        qCDebug(lcTuner) << "TgxlTxController: TGXL alert" << trimmed << "— stopping carrier";
        stop({}, /*abortTuner=*/false, /*fenceWhileTuning=*/true, /*emitCancelNotice=*/false);
    }
}

void TgxlTxController::onTimeout()
{
    switch (m_phase) {
    case Phase::StartingCarrier:
        stop(tr("Radio tune carrier did not start; tune canceled."), false);
        break;
    case Phase::WaitingForTunerStart:
        stop(tr("TGXL did not start tuning; carrier stopped."), false);
        break;
    case Phase::Tuning: {
        const bool tunerActive = m_tuner && m_tuner->isTuning();
        stop(tr("TGXL tune timed out; carrier stopped."), tunerActive, tunerActive);
        break;
    }
    case Phase::Cancelling:
        qCDebug(lcTuner) << "TgxlTxController: cancel settle window elapsed";
        finishCancel();
        break;
    case Phase::Idle:
        break;
    }
}

void TgxlTxController::refresh()
{
    if (m_refreshing || !busy() || m_phase == Phase::Cancelling) {
        return;
    }
    QScopedValueRollback guard(m_refreshing, true);
    if (!originalIntentValid()) {
        const bool tunerActive = m_tuner && m_tuner->isTuning();
        stop(tr("Tune canceled: radio, tuner, frequency or authorization changed."),
             tunerActive, tunerActive);
        return;
    }
    if (m_phase == Phase::StartingCarrier) {
        evaluateCarrierReady();
    }
}

void TgxlTxController::cancel()
{
    if (!busy() || m_phase == Phase::Cancelling) {
        return;
    }
    qCDebug(lcTuner) << "TgxlTxController: operator canceled tune";
    const bool tunerActive = m_tuner && m_tuner->hasDirectConnection() && m_tuner->isTuning();
    stop({}, tunerActive, /*fenceWhileTuning=*/tunerActive, /*emitCancelNotice=*/tunerActive);
}

void TgxlTxController::finishCancel()
{
    if (m_phase != Phase::Cancelling) {
        return;
    }
    m_phase = Phase::Idle;
    m_deadline.stop();
    m_settleTimer.stop();
    emit busyChanged(false);
}

void TgxlTxController::stop(const QString& notice, bool abortTuner,
                            bool fenceWhileTuning, bool emitCancelNotice)
{
    if (m_phase == Phase::Idle) {
        return;
    }
    QScopedValueRollback guard(m_refreshing, true);
    m_deadline.stop();
    m_settleTimer.stop();
    m_sawFreshFwdPower = false;
    m_startFreqKhz = 0;

    const auto carrier = std::exchange(m_carrier, {});
    const bool shouldAbort = abortTuner && m_tuner && m_tuner->hasDirectConnection() && m_tuner->isTuning();
    const bool willFence = fenceWhileTuning && m_tuner && m_tuner->hasDirectConnection() && m_tuner->isTuning();
    // Transition phase before calling abortTune()/carrier.stop() so synchronous
    // unkey signals (such as transmittingChanged(false)) cannot re-enter
    // evaluateCarrierReady() or stop() during teardown.
    m_phase = willFence ? Phase::Cancelling : Phase::Idle;

    // Send abortTune before dropping the carrier so the TGXL sees the abort
    // while RF/PTT is still up, then immediately stop TX.
    if (shouldAbort) {
        m_tuner->abortTune();
    }
    carrier.stop();

    if (willFence) {
        if (m_phase != Phase::Cancelling) {
            if (!emitCancelNotice && !notice.isEmpty()) {
                emit noticeRaised(notice);
            }
            return;
        }
        if (!m_tuner || !m_tuner->hasDirectConnection() || !m_tuner->isTuning()) {
            finishCancel();
            if (!emitCancelNotice && !notice.isEmpty()) {
                emit noticeRaised(notice);
            }
            return;
        }
        // Keep busy() latched while TGXL finishes exiting tuning=1 so repeated
        // STOP clicks cannot send another autotune toggle on an unwinding tuner.
        m_deadline.start(m_cancelSettleMs);
        if (emitCancelNotice) {
            emit cancelStarted();
        } else if (!notice.isEmpty()) {
            emit noticeRaised(notice);
        }
        return;
    }

    emit busyChanged(false);
    if (!notice.isEmpty()) {
        emit noticeRaised(notice);
    }
}

} // namespace AetherSDR
