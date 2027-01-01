#include "RadioModel.h"
#include "SliceModel.h"

#include <QDateTime>
#include <QPointer>
#include <QScopeGuard>
#include <QThread>

namespace AetherSDR {

void RadioModel::initializeObservedSlice(SliceModel* slice)
{
    wireSliceObservationsAndTxIntentToBackend(slice);
    wireSliceReceiveIntentsToBackend(slice);
}

void RadioModel::retireObservedSlice(int id, bool keepForeign)
{
    QPointer<SliceModel> retired = slice(id);
    if (retired) { m_slices.removeAll(retired); }
    else { retired = m_staleSlices.take(id); }
    m_ownedSliceIds.remove(id);
    m_unpublishedSlices.remove(id);
    const bool foreignRemoved = !keepForeign && m_foreignSliceOwners.remove(id);
    const QPointer<RadioModel> alive(this);
    const RadioControlSession session = controlSession();
    if (retired) {
        // The lifecycle binding records retirement on this edge exactly once.
        retired->deleteLater();
        retired->retireDigitalVoiceClaim();
        if (!alive || session != controlSession()) { return; }
        emit sliceRemoved(id);
    } else {
        noteSliceRetirement(id);
    }
    if (!alive || session != controlSession()) { return; }
    m_meterModel.setActiveTxSlice(activeTxSliceNum());
    syncDigitalVoiceTxSelection();
    if (!alive || session != controlSession()) { return; }
    if (!keepForeign && (retired || foreignRemoved)) { emit slotOccupancyChanged(id); }
}

// Turning diversity on, a Flex pans the pair hard left and hard right. Turning
// it off, it can leave the remaining slice there. Its reports come in a short
// burst that disagrees with itself (FLEX-8600: 50 then 0, 0 then 50, or 0
// throughout), so each one that is off center is answered until the burst is over.
// Keyed on the radio's own parent and child flags: our DIV button changes only
// diversity(), before the radio has acted.
void RadioModel::centerPanAfterDiversity(SliceModel* slice, bool wasPaired, const SliceDelta& values)
{
    constexpr qint64 kBurstMs = 1000;
    if (slice->isDiversityParent() || slice->isDiversityChild()) {
        if (m_diversityLeftover == slice) { m_diversityLeftover.clear(); }
        return;
    }
    if (wasPaired) {
        m_diversityLeftover = slice;
        m_diversityLeftoverSince.start();
    }
    if (m_diversityLeftover != slice || !values.audioPan) { return; }
    // A profile being loaded brings its own pan.
    if (m_diversityLeftoverSince.elapsed() > kBurstMs || profileLoadRadioStateWritesHeld()) {
        m_diversityLeftover.clear();
        return;
    }
    slice->centerAudioPan();
}

void RadioModel::applySliceObservation(const SliceObservation& observation, bool fenced)
{
    const auto sessionCurrent = [&] { return !fenced || observationSessionCurrent(observation.statusEpoch); };
    if (QThread::currentThread() != thread() || observation.sliceId < 0 || !sessionCurrent()) { return; }
    const int id = observation.sliceId;
    const quint64 revision = ++m_sliceObservationRevision;
    const SliceDelta& values = observation.values;
    const bool removed = values.inUse && !*values.inUse;
    const QPointer<RadioModel> alive(this);
    const RadioControlSession session = controlSession();
    m_activeSliceObservations.insert(id, revision);
    const auto release = qScopeGuard([this, alive, id, revision] {
        if (alive && m_activeSliceObservations.value(id) == revision) {
            m_activeSliceObservations.remove(id);
        }
    });
    const auto current = [&] {
        return alive && session == controlSession() && sessionCurrent()
            && m_activeSliceObservations.value(id) == revision;
    };
    // The raw mode list and another client's TX report are kept for every
    // slot, a reserved one included.
    if (!removed && observation.reportedModeList
        && m_rawSliceModeLists.value(id) != *observation.reportedModeList) {
        m_rawSliceModeLists.insert(id, *observation.reportedModeList);
        emit rawSliceModeListsChanged();
        if (!current()) { return; }
    }
    if (observation.ownerHandle && values.txSlice.value_or(false)) {
        auto client = m_clientInfoMap.find(*observation.ownerHandle);
        if (client != m_clientInfoMap.end()) {
            if (values.txAntenna) { client->txAntenna = *values.txAntenna; }
            if (values.frequency) { client->txFreqMhz = *values.frequency; }
        }
    }
    const bool modesRemoved = removed && m_rawSliceModeLists.remove(id) > 0;
    // A slot reserved for a program on the radio is never ours, whatever
    // client_handle the radio reports for it (reserveSlice).
    if (m_reservedSlices.contains(id)) {
        if (removed) {
            m_reservedSlices.remove(id);
            const bool hadDax = m_reservedDax.remove(id) > 0;
            noteSliceRetirement(id);
            emit slotOccupancyChanged(id);
            if (hadDax && current()) { emit reservedDaxChanged(); }
        } else {
            ReservedSlice& receiver = m_reservedSlices[id];
            if (values.panId) { receiver.panId = *values.panId; }
            if (values.frequency) { receiver.frequencyMhz = *values.frequency; }
            if (values.daxChannel && m_reservedDax.value(id, -1) != *values.daxChannel) {
                m_reservedDax.insert(id, *values.daxChannel);
                emit reservedDaxChanged();
            }
        }
        if (modesRemoved && current()) { emit rawSliceModeListsChanged(); }
        return;
    }
    if (removed) {
        retireObservedSlice(id, false);
        if (current() && modesRemoved) { emit rawSliceModeListsChanged(); }
        return;
    }
    bool ownershipChanged = false;
    if (observation.ownerHandle && *observation.ownerHandle != 0) {
        const quint32 owner = *observation.ownerHandle;
        if (owner == clientHandle()) {
            ownershipChanged = !m_ownedSliceIds.contains(id);
            m_ownedSliceIds.insert(id);
            ownershipChanged = m_foreignSliceOwners.remove(id) || ownershipChanged;
        } else {
            const bool changed = m_foreignSliceOwners.value(id) != owner;
            m_foreignSliceOwners.insert(id, owner);
            if (slice(id) || m_staleSlices.contains(id) || changed) {
                retireObservedSlice(id, true);
            }
            if (current() && changed) { emit slotOccupancyChanged(id); }
            return;
        }
    }
    if (m_foreignSliceOwners.contains(id)
        || (!m_ownedSliceIds.isEmpty() && !m_ownedSliceIds.contains(id))) { return; }

    QPointer<SliceModel> s = slice(id);
    bool reclaimed = false;
    bool creating = !s;
    // A report nested inside the one creating this slice finishes publishing it.
    if (const auto pending = m_unpublishedSlices.constFind(id);
        s && pending != m_unpublishedSlices.cend() && pending->first == s) {
        creating = true;
        reclaimed = pending->second;
    }
    if (!s) {
        // A partial report cannot materialize a receiver. Frequency may follow
        // presence in a later report; only the radio's in-use observation gates it.
        if (!values.inUse.value_or(false)) {
            if (ownershipChanged) { emit slotOccupancyChanged(id); }
            return;
        }
        if (auto it = m_staleSlices.find(id); it != m_staleSlices.end() && it.value()) {
            s = it.value();
            m_staleSlices.erase(it);
            reclaimed = true;
        } else {
            s = new SliceModel(id, this);
            if (values.squelchLevel) { s->setManualSquelchLevel(*values.squelchLevel); }
            // Initial lock observation and selection intents, wired at EVERY
            // construction site rather than only the backend-materialising one.
            initializeObservedSlice(s);
            connect(s, &SliceModel::digitalVoiceSliceDisplaced,
                    this, [this](int sliceId, const QString& previousMode, quint64 instance) {
                restoreDigitalVoiceSlice(sliceId, instance, previousMode);
            });
            connect(s, &SliceModel::txSliceChanged, this, [this](bool) {
                m_meterModel.setActiveTxSlice(activeTxSliceNum());
            });

        }
        m_slices.append(s);
        m_unpublishedSlices.insert(id, {s, reclaimed});
        s->setNrsLevelMaximum(backendCapabilities().nrsLevelControl
            .value_or(RadioCapabilities::NrsLevelControl{}).levelMaximum);
        if (!current() || !s || slice(id) != s) { return; }
        s->setRttyMarkDefault(m_rttyMarkDefault);
        if (!current() || !s || slice(id) != s) { return; }
    }
    const auto currentSlice = [&] { return current() && s && slice(id) == s; };
    s->setControlPolicy(m_backend ? m_backend->receiveControlPolicy() : ReceiveControlPolicy::Optimistic);
    if (!currentSlice()) { return; }   // a newer report for this slice ran meanwhile
    const bool wasPaired = s->isDiversityParent() || s->isDiversityChild();
    s->applyChanges(values);
    if (!currentSlice()) { return; }
    centerPanAfterDiversity(s, wasPaired, values);
    if (!currentSlice()) { return; }
    selectSoleValidTxAntennaIfNeeded(s, values.txAntenna.has_value());
    if (!currentSlice()) { return; }
    m_meterModel.setActiveTxSlice(activeTxSliceNum());
    enforceTransmitInhibitForSlice(s);
    if (!currentSlice()) { return; }
    syncDigitalVoiceTxSelection();
    if (!currentSlice()) { return; }
    if (creating) {
        m_unpublishedSlices.remove(id);
        if (!reclaimed) { emit sliceAdded(s); }
        else if (s->isTxSlice() && transmitInhibitMessageForSlice(s).isEmpty()
                 && QDateTime::currentMSecsSinceEpoch() >= m_profileLoadRadioStateWriteHoldUntilMs) {
            requestTxSlice(s);
        }
        if (currentSlice()) { emit slotOccupancyChanged(id); }
        return;
    }
    if (ownershipChanged) {
        emit slotOccupancyChanged(id);
        if (!currentSlice()) { return; }
    }
    if (observation.internalPaPower
        && *observation.internalPaPower > m_transmitModel.maxPowerLevel()) {
        m_transmitModel.setMaxPowerLevel(*observation.internalPaPower);
        if (!currentSlice()) { return; }
    }

}

} // namespace AetherSDR
