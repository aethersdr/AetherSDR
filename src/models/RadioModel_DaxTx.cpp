#include "RadioModel.h"

#include "core/LogManager.h"
#include "core/backends/IRadioBackend.h"
#include "models/ModeVocabulary.h"
#include "models/SliceModel.h"

#include <QPointer>
#include <QTimer>
#include <QThread>
#include <QDateTime>
#include <algorithm>
#include <atomic>
#include <memory>
#include <optional>
#include <utility>

namespace AetherSDR {
namespace {
// A selection counts only once a status shows it (completeDaxTxOwnership), and over
// SmartLink a FLEX-6500 reports an existing dax_tx stream's tx= on a 5 s cycle, up to
// 4.7 s after the command (#8066). This is that cycle plus a margin.
constexpr int kOwnershipTimeoutMs = 8000;
// A TCI key-up waits this long for the stream it creates. Kept short: the over starts
// when the wait ends, and a new stream's status comes at once.
constexpr int kTciStreamWaitMs = 3000;
constexpr qsizetype kMaxRetiredStreams = 256;

QString streamToken(quint32 id)
{
    return QStringLiteral("0x%1").arg(id, 8, 16, QLatin1Char('0'));
}
}

TxCoordinator::Context RadioModel::captureDaxTxMedia(const TxCoordinator::Request& request) const
{
    const TxCoordinator::Context context = captureTxMedia(request);
    if (!backendCapabilities().hasDaxStreams) { return context; }
    const DaxTxAudioPermit permit = m_daxTxAudioPermit;
    return context.withMediaPermit([permit] { return permit.permits(); });
}

TxCoordinator::Context RadioModel::captureDaxTxMedia(const TxCoordinator::Producer& producer) const
{
    const TxCoordinator::Context context = captureTxMedia(producer);
    if (!backendCapabilities().hasDaxStreams) { return context; }
    const DaxTxAudioPermit permit = m_daxTxAudioPermit;
    return context.withMediaPermit([permit] { return permit.permits(); });
}

void RadioModel::bindDaxTxBridge(QObject* endpoint, std::function<void(const TxCoordinator::Context&)> publish)
{
    if (!endpoint || !publish || QThread::currentThread() != thread() || endpoint->thread() != thread()) {
        return;
    }
    retireHardwareDax();
    m_daxBridgeProducer.invalidate();
    disconnect(m_daxBridgeConnection);
    m_daxBridgeProducer = registerTxProducer(endpoint);
    m_daxBridgeConnection = connect(this, &RadioModel::daxBridgeMediaReady, endpoint, std::move(publish));
}

void RadioModel::retireHardwareDax()
{
    if (m_hardwareDaxLive) {
        m_hardwareDaxLive->store(false, std::memory_order_release);
        m_hardwareDaxLive.reset();
        m_hardwareDaxSlice = -1;
        m_hardwareDaxSource.clear();
    }
}

void RadioModel::beginHardwareDax(const QString& source)
{
    if (!m_radioTransmitting || !m_daxBridgeProducer.valid() || m_txSessionClosing || profileLoadRadioStateWritesHeld()
        || txTimeoutLatched() || m_txTimeoutStopping || m_txRequested || m_cwKeyActive || m_cwxActive
        || m_transmitModel.isTuning() || !m_transmitModel.havePttMicOverride() || m_transmitModel.pttMicOverride()
        || !m_transmitModel.daxSettled() || !m_transmitModel.daxOn() || !m_transmitModel.reportedDax().value_or(false)
        || m_daxTxOwnershipIntent || !daxTxStreamReady()) {
        return;
    }
    const SliceModel* target = txSlice();
    if (!target || !sliceOwnedByUs(target->sliceId()) || !isDaxTxMode(target->mode())
        || !transmitInhibitMessageForTxSlice().isEmpty()
        || std::count_if(m_slices.cbegin(), m_slices.cend(),
                         [](const SliceModel* s) { return s && s->isTxSlice(); }) != 1) {
        return;
    }

    // Queued audio checks the original stream grant and this single over.
    // Neither predicate reaches back into the model on the audio thread.
    const auto live = std::make_shared<std::atomic_bool>(true);
    const TxCoordinator::Context context = m_txCoordinator.hardwareDaxContext(
        {}, m_desktopTxActor, m_daxBridgeProducer, [live, permit = m_daxTxAudioPermit, id = m_daxTxStreamId] {
            return live->load(std::memory_order_acquire) && permit.permitsStream(id);
        });
    if (context.permitsDispatch(m_txCoordinator.currentTimeMs())) {
        m_hardwareDaxLive = live;
        m_hardwareDaxSlice = target->sliceId();
        m_hardwareDaxSource = source;
        emit daxBridgeMediaReady(context);
    }
}

bool RadioModel::daxTxStreamReady() const
{
    return isConnected() && m_daxTxStreamId != 0 && m_daxTxClientHandle != 0
        && m_daxTxClientHandle == ourClientHandle() && m_daxTxKnown && m_daxTxActive
        && !m_daxTxUncertain && m_daxTxAudioPermit.permitsStream(m_daxTxStreamId);
}

bool RadioModel::noticeDaxTxKeyRefused(const QString& requester, bool createdForThisKeyUp)
{
    // The stream this key-up created can report tx=0 before its create reply,
    // and that report already decided the refusal.
    const bool confirmedDeselected = isConnected() && m_daxTxStreamId != 0
        && m_daxTxClientHandle != 0 && m_daxTxClientHandle == ourClientHandle()
        && m_daxTxKnown && !m_daxTxActive && !m_daxTxUncertain
        && (createdForThisKeyUp || !m_daxTxCreatePending) && !m_daxTxOwnershipIntent;
    if (!confirmedDeselected) {
        return false;
    }
    // One line per notice: emitInterlockNotification() holds a repeat of this
    // key back for 5 s, so a client retrying in a loop logs no faster.
    const QString key = QStringLiteral("dax-tx-not-selected");
    if (key != m_lastInterlockNotificationKey
        || QDateTime::currentMSecsSinceEpoch() - m_lastInterlockNotificationMs >= 5000) {
        qCWarning(lcDax).noquote()
            << "RadioModel: DAX-audio key-up refused, this client's DAX TX stream is not selected"
            << QStringLiteral("requester=%1").arg(requester)
            << QStringLiteral("stream=%1").arg(streamToken(m_daxTxStreamId));
    }
    emitInterlockNotification(
        tr("%1 transmit refused: AetherSDR's DAX TX stream is not selected. "
           "Select TX stream in DAX Audio, then transmit again.").arg(requester),
        key, txSlice() ? txSlice()->panId() : QString());
    return true;
}

bool RadioModel::prepareTciDaxTxStream(const TxCoordinator::Request& input,
                                      const DaxTxAudioPermit& captured,
                                      std::function<void(const DaxTxAudioPermit&)> completion)
{
    if (!input.valid() || !m_txCoordinator.ownsRequest(input) || !completion
        || !captured.allowsStreamCreation() || !captured.sameGrant(m_daxTxAudioPermit)
        || !isConnected() || m_txSessionClosing || m_daxTxStreamId != 0
        || m_daxTxUncertain || m_daxTxOwnershipIntent || m_wsprTxInput.originalSessionCurrent()
        || profileLoadRadioStateWritesHeld()) {
        return false;
    }
    const quint64 session = m_daxTxSession;
    const quint64 ticket = m_daxTxCreatePending ? m_daxTxCreateTicket : m_daxTxCreateTicket + 1;
    auto* timer = new QTimer(this);
    timer->setSingleShot(true);
    timer->setTimerType(Qt::PreciseTimer);
    const QPointer<QTimer> waiter(timer);
    const QPointer<RadioModel> self(this);
    const std::shared_ptr<bool> finished = std::make_shared<bool>(false);
    const auto finish = [self, waiter, finished, completion = std::move(completion)](
                            const DaxTxAudioPermit& permit) {
        if (!waiter || std::exchange(*finished, true)) { return; }
        waiter->stop();
        if (self) { QObject::disconnect(self, nullptr, waiter, nullptr); }
        waiter->deleteLater();
        completion(permit);
    };
    const auto inspect = [this, input, session, ticket, finish] {
        if (!input.valid() || !isConnected() || m_txSessionClosing
            || session != m_daxTxSession || ticket != m_daxTxCreateTicket
            || m_daxTxUncertain || m_daxTxOwnershipIntent || m_wsprTxInput.originalSessionCurrent()
            || profileLoadRadioStateWritesHeld() || (m_daxTxKnown && !m_daxTxActive)) {
            finish(DaxTxAudioPermit::blocked());
        } else if (!m_daxTxCreatePending) {
            if (m_daxTxStreamId == 0) {
                finish(DaxTxAudioPermit::blocked());
            } else if (m_daxTxKnown) {
                finish(daxTxStreamReady() ? m_daxTxAudioPermit : DaxTxAudioPermit::blocked());
            }
        }
    };
    connect(this, &RadioModel::daxTxOwnershipChanged, timer, inspect);
    connect(this, &RadioModel::txAudioStreamReady, timer, inspect);
    connect(timer, &QTimer::timeout, timer, [finish] { finish(DaxTxAudioPermit::blocked()); });
    timer->start(kTciStreamWaitMs);
    if (!ensureDaxTxStream(DaxTxRequestReason::TciTxAudio)) {
        finish(DaxTxAudioPermit::blocked());
    } else if (self) {
        inspect();
    }
    return true;
}

bool RadioModel::localTxCompletionDrained() const
{
    return m_txCoordinator.hasUnconfirmedLocalCompletion()
        && m_pendingTxDeliveries == 0 && !m_txCoordinator.hasInFlightDispatches();
}

void RadioModel::observePttForSelection(bool keyed)
{
    // An accepted PTT poll can confirm RX without a change in MOX. A poll
    // received before the local unkey drains cannot authorize later selection.
    const bool settled = !keyed && localTxCompletionDrained() && !m_txSessionClosing
        && isConnected() && !m_txRequested && !m_transmitModel.txOffDelayPending()
        && !stationAntennaSwitchBlocked();
    if (settled != m_daxTxSelectionRxObserved) {
        m_daxTxSelectionRxObserved = settled;
        emit daxTxOwnershipChanged();
    }
}

bool RadioModel::transmitIdleForSelection() const
{
    // A locally completed over retains its TX actor until qualified stop
    // evidence. Non-keying selection may use fresh RX without clearing it.
    return !transmitOwnershipPending()
        || (m_daxTxSelectionRxObserved && localTxCompletionDrained());
}

QString RadioModel::daxTxOwnershipUnavailableReason(bool take) const
{
    if (!isConnected() || m_txSessionClosing) {
        return tr("Connect to a radio before changing DAX TX stream selection.");
    }
    if (!m_backend || !backendCapabilities().canTransmit || !backendCapabilities().hasDaxStreams) {
        return tr("This radio does not support DAX TX stream selection.");
    }
    if (ourClientHandle() == 0) {
        return tr("Waiting for this client's radio identity.");
    }
    if (profileLoadRadioStateWritesHeld()) {
        return tr("Wait for the profile load to finish.");
    }
    const bool preparingDax = std::any_of(m_daxTxInputs.cbegin(), m_daxTxInputs.cend(),
        [](const TxCoordinator::Request::Weak& input) { return input.lock().valid(); });
    if (!radioReceivingForTransmitDax() || !transmitIdleForSelection() || preparingDax || m_daxTxCreatePending
        || m_wsprTxInput.originalSessionCurrent()) {
        return tr("Finish the current transmission or transmit preparation before changing DAX TX stream selection.");
    }
    if (m_daxTxOwnershipIntent) {
        return tr("Waiting for the current DAX TX stream selection request.");
    }
    if (m_daxTxUncertain) {
        return tr("Waiting for fresh radio status after an unconfirmed request; no retry was sent.");
    }
    if (m_daxTxStreamId != 0
        && (m_daxTxClientHandle == 0 || m_daxTxClientHandle != ourClientHandle() || !m_daxTxKnown)) {
        return tr("Waiting for confirmed identity and TX status of this app's stream.");
    }
    if (take) {
        for (const SliceModel* slice : slices()) {
            if (slice && slice->isTxSlice() && sliceOwnedByUs(slice->sliceId())) {
                return {};
            }
        }
        return tr("Select a TX slice belonging to this app before selecting its DAX TX stream.");
    }
    if (m_daxTxStreamId == 0) {
        return tr("This app has no DAX TX stream to deselect.");
    }
    return {};
}

QJsonObject RadioModel::daxTxOwnershipSnapshot() const
{
    const bool owned = m_daxTxStreamId != 0 && m_daxTxClientHandle != 0
        && m_daxTxClientHandle == ourClientHandle() && m_daxTxKnown && m_daxTxActive;
    const bool available = isConnected() && m_backend && backendCapabilities().canTransmit
        && backendCapabilities().hasDaxStreams;
    QString state;
    if (!available) {
        state = QStringLiteral("unavailable");
    } else if (m_daxTxOwnershipIntent) {
        state = m_daxTxOwnershipIntent->streamId == 0
            ? QStringLiteral("creating")
            : (m_daxTxOwnershipIntent->take ? QStringLiteral("taking") : QStringLiteral("releasing"));
    } else if (m_daxTxUncertain) {
        state = m_daxTxOutcome.isEmpty() ? QStringLiteral("unknown") : m_daxTxOutcome;
    } else if (!m_daxTxOutcome.isEmpty()) {
        state = m_daxTxOutcome;
    } else if (m_daxTxStreamId == 0) {
        state = QStringLiteral("no-stream");
    } else if (!m_daxTxKnown || m_daxTxClientHandle == 0) {
        state = QStringLiteral("unknown");
    } else {
        state = owned ? QStringLiteral("owned") : QStringLiteral("released");
    }
    const QString takeReason = daxTxOwnershipUnavailableReason(true);
    const QString releaseReason = daxTxOwnershipUnavailableReason(false);
    return {
        {QStringLiteral("available"), available},
        {QStringLiteral("streamId"), streamToken(m_daxTxStreamId)},
        {QStringLiteral("clientHandle"), streamToken(m_daxTxClientHandle)},
        {QStringLiteral("txKnown"), m_daxTxKnown},
        {QStringLiteral("uncertain"), m_daxTxUncertain},
        {QStringLiteral("owned"), owned},
        {QStringLiteral("ready"), daxTxStreamReady()},
        {QStringLiteral("pending"), m_daxTxOwnershipIntent.has_value()},
        {QStringLiteral("state"), state},
        {QStringLiteral("error"), m_daxTxError},
        {QStringLiteral("canTake"), takeReason.isEmpty()},
        {QStringLiteral("canRelease"), releaseReason.isEmpty()},
        {QStringLiteral("takeReason"), takeReason},
        {QStringLiteral("releaseReason"), releaseReason}
    };
}

QJsonObject RadioModel::daxTxChainState() const
{
    const quint32 ours = ourClientHandle();
    const std::optional<bool> reportedDax = m_transmitModel.reportedDax();
    const bool ownerKnown = m_daxTxClientHandle != 0;
    const bool ownedByUs = ownerKnown && m_daxTxClientHandle == ours;
    // Another client's selected stream: our id reported with a foreign owner,
    // or a second dax_tx stream the radio reports as tx=1.
    quint32 foreign = ownerKnown && !ownedByUs ? m_daxTxClientHandle : 0;
    for (auto it = m_daxStreamDebug.cbegin(); foreign == 0 && it != m_daxStreamDebug.cend(); ++it) {
        const DaxStreamDebugState& stream = it.value();
        if (stream.type == QLatin1String("dax_tx") && stream.clientHandle != 0
            && stream.clientHandle != ours && stream.txKnown && stream.tx) {
            foreign = stream.clientHandle;
        }
    }
    return {
        {QStringLiteral("connected"), isConnected()},
        {QStringLiteral("applicable"), m_backend && backendCapabilities().canTransmit
            && backendCapabilities().hasDaxStreams},
        {QStringLiteral("can_transmit"), m_backend && backendCapabilities().canTransmit},
        {QStringLiteral("stream_id"), streamToken(m_daxTxStreamId)},
        {QStringLiteral("stream_created"), m_daxTxStreamId != 0},
        {QStringLiteral("create_pending"), m_daxTxCreatePending},
        {QStringLiteral("selection_known"), ownerKnown && m_daxTxKnown},
        {QStringLiteral("selection_pending"), m_daxTxOwnershipIntent.has_value()},
        {QStringLiteral("uncertain"), m_daxTxUncertain},
        {QStringLiteral("stream_selected"), m_daxTxStreamId != 0 && ownedByUs && m_daxTxKnown
            && m_daxTxActive && !m_daxTxUncertain},
        {QStringLiteral("foreign_owner"), foreign != 0 ? streamToken(foreign) : QString()},
        {QStringLiteral("dax_on"), reportedDax ? QJsonValue(*reportedDax) : QJsonValue()},
        {QStringLiteral("dax_request_pending"), !m_transmitModel.daxSettled()},
        {QStringLiteral("producer_requires_dax"), m_transmitDaxHolders != 0},
        {QStringLiteral("radio_transmitting"), isRadioTransmitting()},
    };
}

void RadioModel::publishDaxTxOwnership()
{
    const QPointer<RadioModel> self(this);
    const quint64 session = m_daxTxSession;
    const quint64 incarnation = m_daxTxIncarnation;
    const quint64 revision = m_daxTxObservationRevision;
    const bool releasing = m_wsprTxReleaseWhenReady
        || (m_daxTxOwnershipIntent && !m_daxTxOwnershipIntent->take);
    const bool ready = isConnected() && m_daxTxStreamId != 0 && m_daxTxClientHandle != 0
        && m_daxTxClientHandle == ourClientHandle() && m_daxTxKnown && m_daxTxActive
        && !m_daxTxUncertain && !releasing;
    const bool unallocated = isConnected() && !m_txSessionClosing
        && backendCapabilities().hasDaxStreams && ourClientHandle() != 0
        && m_daxTxStreamId == 0 && !m_daxTxUncertain && !releasing && !m_daxTxOwnershipIntent;
    if (!(ready && m_daxTxAudioPermit.permitsStream(m_daxTxStreamId))
        && !(unallocated && m_daxTxAudioPermit.allowsStreamCreation())) {
        // Only losing a stream retires the transmits waiting on it. Leaving
        // unallocated() is the stream they asked for being created (#8069).
        const bool hadStream = m_daxTxAudioPermit.forStream();
        m_daxTxAudioPermit.revoke();
        m_daxTxAudioPermit = DaxTxAudioPermit::blocked();
        if (hadStream) { retireDaxTxInputs(); }
        if (!self || session != m_daxTxSession || incarnation != m_daxTxIncarnation
            || revision != m_daxTxObservationRevision) { return; }
        if (ready) { m_daxTxAudioPermit = DaxTxAudioPermit::confirmed(m_daxTxStreamId); }
        else if (unallocated) { m_daxTxAudioPermit = DaxTxAudioPermit::unallocated(); }
    }
    emit daxTxAudioRouteChanged(ready ? m_daxTxStreamId : 0, m_daxTxAudioPermit);
    if (self) { emit daxTxOwnershipChanged(); }
}

void RadioModel::noteDaxTxInput(const TxCoordinator::Request& request)
{
    if (!backendCapabilities().hasDaxStreams || !m_txCoordinator.ownsRequest(request) || !request.valid()) {
        return;
    }
    std::erase_if(m_daxTxInputs, [](const TxCoordinator::Request::Weak& input) {
        return !input.lock().valid();
    });
    for (const TxCoordinator::Request::Weak& input : m_daxTxInputs) {
        if (input.lock().sameRequest(request)) { return; }
    }
    if (m_daxTxInputs.size() < static_cast<size_t>(TxCoordinator::kMaximumRequests)) {
        m_daxTxInputs.push_back(request.weak());
    }
    emit daxTxOwnershipChanged();
}

void RadioModel::retireDaxTxInputs()
{
    const std::vector<TxCoordinator::Request::Weak> inputs = std::move(m_daxTxInputs);
    m_daxTxInputs.clear();
    const QPointer<RadioModel> self(this);
    for (const TxCoordinator::Request::Weak& reference : inputs) {
        const TxCoordinator::Request input = reference.lock();
        const auto bound = m_txCoordinator.requestsFrom(input);
        (void)m_txCoordinator.closeRequest(input);
        for (const TxCoordinator::Request& request : bound) {
            if (!self) { return; }
            abortProducerPtt(request, input.sameRequest(m_wsprTxInput)
                ? TransmitModel::PttSource::Wspr : TransmitModel::PttSource::Dax);
        }
        if (!self) { return; }
    }
}

void RadioModel::refreshDaxTxOwnershipGuards()
{
    const QPointer<RadioModel> self(this);
    const quint64 session = m_daxTxSession;
    m_daxTxGuardTimer.stop();
    if (profileLoadRadioStateWritesHeld()) {
        retireHardwareDax();
        const qint64 remaining = m_profileLoadRadioStateWriteHoldUntilMs
            - QDateTime::currentMSecsSinceEpoch();
        m_daxTxGuardTimer.start(static_cast<int>(std::clamp<qint64>(remaining + 1, 1, 60000)));
        interruptDaxTxOwnership(tr("The profile load interrupted DAX TX stream selection. Waiting for fresh radio status."));
    }
    if (self && session == m_daxTxSession) { emit daxTxOwnershipChanged(); }
}

// Uncertainty is a write the radio has not reported on yet: a dispatched
// selection or a pending create. Ending an intent before either leaves the
// observed state exact, and only fresh status could clear the flag otherwise.
bool RadioModel::daxTxOwnershipWritten() const
{
    return (m_daxTxOwnershipIntent && m_daxTxOwnershipIntent->dispatched) || m_daxTxCreatePending;
}

void RadioModel::interruptDaxTxOwnership(const QString& reason)
{
    if (!m_daxTxOwnershipIntent) { return; }
    const bool written = daxTxOwnershipWritten();
    m_daxTxOwnershipIntent->guard.revoke();
    m_daxTxCreateGuard.revoke();
    ++m_daxTxCreateTicket;
    m_daxTxCreatePending = false;
    m_daxTxUncertain = m_daxTxUncertain || written;
    finishDaxTxOwnership(false, reason, written);
}

void RadioModel::resetDaxTxOwnership()
{
    retireHardwareDax();
    m_daxTxGuardTimer.stop();
    m_daxTxSelectionRxObserved = false;
    retireDaxTxInputs();
    m_daxTxAudioPermit.revoke();
    ++m_daxTxSession;
    ++m_daxTxIncarnation;
    ++m_daxTxCreateTicket;
    if (m_daxTxOwnershipIntent) { m_daxTxOwnershipIntent->guard.revoke(); }
    m_daxTxCreateGuard.revoke();
    m_daxTxOwnershipIntent.reset();
    m_daxTxRetiredAt.clear();
    m_daxTxStreamId = 0;
    m_daxTxClientHandle = 0;
    m_daxTxKnown = false;
    m_daxTxActive = false;
    m_daxTxCreatePending = false;
    m_daxTxUncertain = false;
    m_daxTxOutcome.clear();
    m_daxTxError.clear();
    m_wsprTxOwnershipRequested = false;
    m_wsprTxReleaseWhenReady = false;
    publishDaxTxOwnership();
}

void RadioModel::observeDaxTxStream(const DaxTxStreamDelta& delta)
{
    if (!isConnected() || m_txSessionClosing || delta.streamId == 0 || ourClientHandle() == 0) {
        return;
    }
    const QPointer<RadioModel> self(this);
    const quint64 session = m_daxTxSession;
    ++m_daxTxObservationRevision;
    if (delta.removed) {
        m_daxTxRetiredAt.insert(delta.streamId, m_daxTxObservationRevision);
        if (m_daxTxRetiredAt.size() > kMaxRetiredStreams) {
            // A create whose retirement evidence overflowed is ambiguous.
            if (m_daxTxCreatePending) {
                ++m_daxTxCreateTicket;
                m_daxTxCreatePending = false;
                finishDaxTxOwnership(false, tr("Stream history changed while creation was pending."));
                if (!self || session != m_daxTxSession) { return; }
            }
            m_daxTxRetiredAt.clear();
            m_daxTxRetiredAt.insert(delta.streamId, m_daxTxObservationRevision);
        }
        if (delta.streamId != m_daxTxStreamId) {
            return;
        }
        m_daxTxAudioPermit.revoke();
        ++m_daxTxIncarnation;
        ++m_daxTxCreateTicket;
        m_daxTxStreamId = 0;
        m_daxTxClientHandle = 0;
        m_daxTxKnown = false;
        m_daxTxActive = false;
        m_daxTxCreatePending = false;
        m_wsprTxReleaseWhenReady = false;
        finishDaxTxOwnership(false, tr("The radio removed this client's DAX TX stream."));
        return;
    }
    if (m_daxTxStreamId == 0) {
        if (delta.invalidOwner || !delta.clientHandle || *delta.clientHandle != ourClientHandle()) {
            return;
        }
        // A retired numeric ID needs a fresh complete identity, not an old
        // owner-only/tx-only delta, before it can represent another stream.
        if (m_daxTxRetiredAt.contains(delta.streamId) && (!delta.tx || delta.invalidTx)) {
            return;
        }
        m_daxTxStreamId = delta.streamId;
        ++m_daxTxIncarnation;
        m_daxTxClientHandle = 0;
        m_daxTxKnown = false;
        m_daxTxActive = false;
    }
    if (delta.streamId != m_daxTxStreamId) {
        return;
    }
    if (delta.invalidOwner || (delta.clientHandle && *delta.clientHandle != ourClientHandle())) {
        m_daxTxAudioPermit.revoke();
        ++m_daxTxIncarnation;
        m_daxTxRetiredAt.insert(delta.streamId, m_daxTxObservationRevision);
        m_daxTxStreamId = 0;
        m_daxTxClientHandle = 0;
        m_daxTxKnown = false;
        m_daxTxActive = false;
        m_wsprTxReleaseWhenReady = false;
        finishDaxTxOwnership(false, tr("The stream's client identity changed or became unknown."));
        return;
    }
    if (delta.clientHandle) {
        if (m_daxTxClientHandle != *delta.clientHandle) {
            m_daxTxKnown = false;
            m_daxTxActive = false;
        }
        m_daxTxClientHandle = *delta.clientHandle;
    }
    if (delta.invalidTx) {
        const bool maybeSelected = !m_daxTxOwnershipIntent || daxTxOwnershipWritten();
        m_daxTxKnown = false;
        m_daxTxActive = false;
        ++m_daxTxIncarnation;
        finishDaxTxOwnership(false, tr("The radio's DAX TX status was malformed."), maybeSelected);
        if (!self || session != m_daxTxSession) { return; }
    } else if (delta.tx && m_daxTxClientHandle == ourClientHandle()) {
        m_daxTxKnown = true;
        m_daxTxActive = *delta.tx;
        // Once the radio has deselected the stream, the beacon has nothing
        // left to return. A later selection of this same ID belongs to its
        // new owner, even if cleanup was deferred until receive.
        if (!m_daxTxActive && !m_daxTxOwnershipIntent) {
            m_wsprTxOwnershipRequested = false;
            m_wsprTxYieldAfterUse = false;
            m_wsprTxReleaseWhenReady = false;
        }
        if (m_daxTxUncertain) {
            m_daxTxUncertain = false;
            m_daxTxOutcome.clear();
            m_daxTxError.clear();
        }
    }
    updateOperatorTransmit();
    if (!self || session != m_daxTxSession) { return; }
    continueDaxTxOwnership();
    if (!self || session != m_daxTxSession) { return; }
    completeDaxTxOwnership();
    if (!self || session != m_daxTxSession) { return; }
    finishWsprDaxTxRelease();
    if (self && session == m_daxTxSession) { publishDaxTxOwnership(); }
}

bool RadioModel::acceptDaxTxCreate(quint32 id, quint64 startRevision)
{
    if (id == 0 || m_daxTxRetiredAt.value(id, 0) > startRevision
        || (m_daxTxStreamId != 0 && m_daxTxStreamId != id)) {
        finishDaxTxOwnership(false, tr("The create reply no longer identifies a current local stream."));
        return false;
    }
    if (m_daxTxStreamId == 0) {
        m_daxTxStreamId = id;
        ++m_daxTxIncarnation;
        m_daxTxClientHandle = 0;
        m_daxTxKnown = false;
        m_daxTxActive = false;
    }
    publishDaxTxOwnership();
    return true;
}

bool RadioModel::requestDaxTxOwnership(bool take)
{
    return beginDaxTxOwnership(take, false);
}

bool RadioModel::beginDaxTxOwnership(bool take, bool wspr)
{
    if (m_daxTxOwnershipIntent && m_daxTxOwnershipIntent->take == take) {
        return true;
    }
    QString reason = daxTxOwnershipUnavailableReason(take);
    if (wspr && isConnected() && m_backend && backendCapabilities().hasDaxStreams
        && backendCapabilities().canTransmit && ourClientHandle() != 0
        && !m_daxTxUncertain && !m_daxTxOwnershipIntent && !profileLoadRadioStateWritesHeld()
        && !isRadioTransmitting()) {
        reason.clear();
    }
    if (!reason.isEmpty()) {
        m_daxTxError = reason;
        publishDaxTxOwnership();
        return false;
    }
    if (m_daxTxStreamId != 0 && m_daxTxClientHandle == ourClientHandle()
        && m_daxTxKnown && m_daxTxActive == take) {
        m_daxTxError.clear();
        m_daxTxOutcome.clear();
        publishDaxTxOwnership();
        return true;
    }
    const quint64 ticket = ++m_daxTxTicket;
    DaxTxOwnershipIntent intent;
    intent.ticket = ticket;
    intent.session = m_daxTxSession;
    intent.take = take;
    intent.guard = DaxTxRequestGuard::create(kOwnershipTimeoutMs);
    m_daxTxOwnershipIntent = intent;
    m_daxTxError.clear();
    m_daxTxOutcome.clear();
    const quint64 session = m_daxTxSession;
    const QPointer<RadioModel> self(this);
    QTimer::singleShot(kOwnershipTimeoutMs, this, [this, ticket] { expireDaxTxOwnership(ticket); });
    publishDaxTxOwnership();
    if (!self || session != m_daxTxSession || !m_daxTxOwnershipIntent
        || ticket != m_daxTxOwnershipIntent->ticket) {
        return false;
    }
    if (m_daxTxStreamId == 0) {
        if (!take || !ensureDaxTxStream(wspr ? DaxTxRequestReason::WsprBeacon
                                           : DaxTxRequestReason::ExplicitOwnership)) {
            finishDaxTxOwnership(false, tr("A local DAX TX stream could not be created."));
            return false;
        }
    }
    continueDaxTxOwnership();
    return true;
}

void RadioModel::continueDaxTxOwnership()
{
    if (!m_daxTxOwnershipIntent || m_daxTxOwnershipIntent->dispatched || m_daxTxCreatePending
        || m_daxTxStreamId == 0 || !m_daxTxKnown || m_daxTxClientHandle != ourClientHandle()) {
        return;
    }
    if (m_daxTxActive == m_daxTxOwnershipIntent->take) {
        finishDaxTxOwnership(true, {});
        return;
    }
    if (!m_daxTxOwnershipIntent->guard.permits()) {
        expireDaxTxOwnership(m_daxTxOwnershipIntent->ticket);
        return;
    }
    DaxTxOwnershipIntent& pending = *m_daxTxOwnershipIntent;
    pending.streamId = m_daxTxStreamId;
    pending.incarnation = m_daxTxIncarnation;
    pending.startRevision = m_daxTxObservationRevision;
    pending.dispatched = true;
    const DaxTxOwnershipIntent request = pending;
    const QPointer<RadioModel> self(this);
    const QPointer<IRadioBackend> origin(m_backend.get());
    publishDaxTxOwnership();
    if (!self || !origin || !m_daxTxOwnershipIntent
        || request.ticket != m_daxTxOwnershipIntent->ticket) {
        return;
    }
    const ReceiveDispatch dispatch = origin->requestDaxTxOwnership(
        {request.streamId, request.take, request.guard},
        [self, origin, request](bool accepted, const QString& reason) {
            if (!self || !origin || self->m_backend.get() != origin
                || request.session != self->m_daxTxSession
                || request.incarnation != self->m_daxTxIncarnation
                || !self->m_daxTxOwnershipIntent
                || request.ticket != self->m_daxTxOwnershipIntent->ticket) {
                return;
            }
            if (!accepted) {
                self->finishDaxTxOwnership(false, reason.isEmpty()
                    ? tr("The radio refused the DAX TX stream selection request.") : reason);
                return;
            }
            self->m_daxTxOwnershipIntent->accepted = true;
            self->completeDaxTxOwnership();
        });
    if (self && m_daxTxOwnershipIntent && request.ticket == m_daxTxOwnershipIntent->ticket
        && dispatch != ReceiveDispatch::Dispatched) {
        finishDaxTxOwnership(false, tr("This backend could not dispatch DAX TX stream selection."));
    }
}

void RadioModel::completeDaxTxOwnership()
{
    if (!m_daxTxOwnershipIntent || !m_daxTxOwnershipIntent->accepted) {
        return;
    }
    const DaxTxOwnershipIntent& request = *m_daxTxOwnershipIntent;
    if (request.session == m_daxTxSession && request.incarnation == m_daxTxIncarnation
        && request.streamId == m_daxTxStreamId && m_daxTxKnown
        && m_daxTxClientHandle == ourClientHandle()
        && m_daxTxObservationRevision > request.startRevision && m_daxTxActive == request.take) {
        finishDaxTxOwnership(true, {});
    }
}

void RadioModel::finishDaxTxOwnership(bool success, const QString& reason, bool maybeSelected)
{
    const QPointer<RadioModel> self(this);
    const quint64 session = m_daxTxSession;
    if (m_daxTxOwnershipIntent) { m_daxTxOwnershipIntent->guard.revoke(); }
    if (!success) {
        // A refused take or a retired stream leaves nothing to hand back,
        // even if a new stream has the same numeric ID.
        if (!maybeSelected) { m_wsprTxYieldAfterUse = false; }
        m_daxTxCreateGuard.revoke();
        ++m_daxTxCreateTicket;
        m_daxTxCreatePending = false;
        if (m_wsprTxInput.originalSessionCurrent()) { (void)m_txCoordinator.closeRequest(m_wsprTxInput); }
    }
    m_daxTxOwnershipIntent.reset();
    m_daxTxOutcome = success ? QString() : QStringLiteral("refused");
    m_daxTxError = reason;
    publishDaxTxOwnership();
    if (self && session == m_daxTxSession && success) {
        finishWsprDaxTxRelease();
    }
}

void RadioModel::expireDaxTxOwnership(quint64 ticket)
{
    if (!m_daxTxOwnershipIntent || ticket != m_daxTxOwnershipIntent->ticket) { return; }
    const QPointer<RadioModel> self(this);
    const quint64 session = m_daxTxSession;
    const TxCoordinator::Request wsprInput = m_wsprTxInput;
    const bool written = daxTxOwnershipWritten();
    m_daxTxOwnershipIntent->guard.revoke();
    m_daxTxCreateGuard.revoke();
    ++m_daxTxCreateTicket;
    m_daxTxCreatePending = false;
    m_daxTxOwnershipIntent.reset();
    m_daxTxUncertain = m_daxTxUncertain || written;
    // The radio can still apply a take that was sent. Uncertainty keeps the
    // operator from selecting this stream until the next report, so a late
    // tx=1 is the beacon's own and goes back.
    if (!written) { m_wsprTxYieldAfterUse = false; }
    m_wsprTxReleaseWhenReady = false;
    m_daxTxOutcome = QStringLiteral("timed-out");
    m_daxTxError = tr("DAX TX stream selection was not confirmed. No retry or rollback was sent.");
    m_daxTxAudioPermit.revoke();
    retireDaxTxInputs();
    if (!self || session != m_daxTxSession) { return; }
    if (wsprInput.originalSessionCurrent()) { (void)m_txCoordinator.closeRequest(wsprInput); }
    publishDaxTxOwnership();
}

void RadioModel::releaseWsprDaxTxOwnership()
{
    const QPointer<RadioModel> self(this);
    const quint64 session = m_daxTxSession;
    m_wsprTxReleaseWhenReady = true;
    if (m_daxTxOwnershipIntent) {
        // Sink admission can precede the actual network write. Cancellation
        // revokes that exact queued mutation even when the sink accepted it.
        const bool written = daxTxOwnershipWritten();
        m_daxTxOwnershipIntent->guard.revoke();
        m_daxTxCreateGuard.revoke();
        ++m_daxTxCreateTicket;
        ++m_daxTxTicket;
        m_daxTxCreatePending = false;
        m_daxTxOwnershipIntent.reset();
        m_wsprTxReleaseWhenReady = written;
        if (written) {
            m_daxTxUncertain = true;
            m_daxTxOutcome = QStringLiteral("unknown");
            m_daxTxError = tr("The beacon ended before ownership settled. Waiting for fresh radio status.");
        }
    }
    finishWsprDaxTxRelease();
    if (self && session == m_daxTxSession) { publishDaxTxOwnership(); }
}

void RadioModel::finishWsprDaxTxRelease()
{
    if (!m_wsprTxReleaseWhenReady || isRadioTransmitting() || m_daxTxUncertain) {
        return;
    }
    if (m_daxTxOwnershipIntent) {
        return;
    }
    if (m_daxTxStreamId == 0 || m_daxTxClientHandle != ourClientHandle() || !m_daxTxKnown) {
        return;
    }
    m_wsprTxReleaseWhenReady = false;
    (void)beginDaxTxOwnership(false, true);
}

} // namespace AetherSDR
