#include "RadioModel.h"
#include "SliceModel.h"

#include <QDateTime>
#include <QPointer>
#include <QScopeGuard>
#include <QThread>
#include <QTimer>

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
// it off, it can leave the remaining slice there. Only an end asked for here is
// corrected, and only once the radio has confirmed it. Either slice may be the
// one left, so both are noted.
void RadioModel::expectDiversityEnd(SliceModel* slice)
{
    if (!slice || !(slice->isDiversityParent() || slice->isDiversityChild())) { return; }
    const auto note = [this](SliceModel* s) {
        DiversityEnd end{s, controlSession(), s->audioPanRevision(), ++m_diversityEndRequests, {}};
        end.since.start();
        m_diversityEnds.insert(s->sliceId(), end);
    };
    note(slice);
    SliceModel* partner = this->slice(slice->diversityIndex());
    if (partner && partner != slice && partner->diversityIndex() == slice->sliceId()
        && (partner->isDiversityParent() || partner->isDiversityChild())) {
        note(partner);
    }
}

// A Flex opens the second slice of a pair with its own defaults, whatever the
// first one has (FLEX-8600: AGC-T 60, level 50, not muted). One that was asked
// for here gets the first one's audio and AGC, once. Its balance stays: the radio
// puts one antenna in each ear.
void RadioModel::matchNewDiversityChild(SliceModel* child)
{
    constexpr qint64 kConfirmMs = 5000;
    if (!child->isDiversityChild()) { return; }
    const auto it = m_diversityStarts.constFind(child->diversityIndex());
    if (it == m_diversityStarts.cend()) { return; }
    const DiversityStart start = *it;
    const QPointer<SliceModel> to = child;
    const int parentId = child->diversityIndex();
    const int childId = child->sliceId();
    // A closed slice still exists for a moment, and another may have its number.
    const auto current = [&] {
        return controlSessionCurrent(start.session) && start.slice && to && start.slice != to
            && slice(parentId) == start.slice && slice(childId) == to;
    };
    if (!current() || start.since.elapsed() > kConfirmMs || profileLoadRadioStateWritesHeld()) {
        m_diversityStarts.erase(it);
        return;
    }
    // It can't be asked for before the radio has said what it is now.
    if (start.slice->agcThresholdMode() == AgcThresholdMode::Automatic && !child->agcThresholdMode()) { return; }
    m_diversityStarts.erase(it);
    const SliceModel* parent = start.slice;
    const auto set = [&](auto&& apply) { if (current()) { apply(*parent, *to); } };
    set([](const SliceModel& from, SliceModel& s) { s.setAgcMode(from.agcModeToKeep()); });
    set([](const SliceModel& from, SliceModel& s) { s.setAgcThreshold(from.flexAgcThreshold()); });
    set([](const SliceModel& from, SliceModel& s) { s.setAgcOffLevel(from.flexAgcOffLevel()); });
    set([](const SliceModel& from, SliceModel& s) {
        if (from.agcThresholdMode() == AgcThresholdMode::Automatic) {
            s.requestAgcThresholdMode(AgcThresholdMode::Automatic);
        }
    });
    set([](const SliceModel& from, SliceModel& s) { s.setManualSquelch(from.squelchOn(), from.squelchLevel()); });
    // On Auto that was the level it had found, not the operator's.
    set([](const SliceModel& from, SliceModel& s) {
        s.setManualSquelchLevel(from.manualSquelchLevel());
        if (from.displayAutoSquelchMarginDb()) { s.setDisplayAutoSquelchMarginDb(*from.displayAutoSquelchMarginDb()); }
        s.setDisplayAutoSquelch(from.displayAutoSquelch());
    });
    // Another receiver's volume isn't the slice's own, and with ESC on the radio
    // refuses the second slice's.
    if (!current() || parent->escEnabled() || parent->externalReceiveReplacementActive()
        || parent->decodedAudioReplacementActive()) {
        return;
    }
    const QPointer<RadioModel> alive(this);
    m_matchingDiversityChild = true;
    const auto matched = qScopeGuard([alive] { if (alive) { alive->m_matchingDiversityChild = false; } });
    set([](const SliceModel& from, SliceModel& s) { s.setAudioGain(from.audioGain()); });
    set([](const SliceModel& from, SliceModel& s) { s.setAudioMute(from.audioMute()); });
}

// The radio's reports about the end come in one burst that disagrees with itself
// (FLEX-8600, within 10 ms: 50 then 0, 0 then 50, or 0 throughout). Wait it out,
// then correct once, unless something newer has decided the pan.
void RadioModel::centerPanOnceReportsSettle(int sliceId)
{
    constexpr qint64 kConfirmMs = 5000;
    constexpr int kSettleMs = 250;
    const auto pending = m_diversityEnds.constFind(sliceId);
    if (pending == m_diversityEnds.cend()) { return; }
    if (pending->since.elapsed() > kConfirmMs) {
        m_diversityEnds.erase(pending);
        return;
    }
    QTimer::singleShot(kSettleMs, this, [this, sliceId, request = pending->request] {
        const auto it = m_diversityEnds.constFind(sliceId);
        if (it == m_diversityEnds.cend() || it->request != request) { return; }
        const DiversityEnd end = *it;
        m_diversityEnds.erase(it);
        SliceModel* s = end.slice;
        if (!s || slice(sliceId) != s || !controlSessionCurrent(end.session)
            || s->audioPanRevision() != end.panRevision
            || s->isDiversityParent() || s->isDiversityChild()
            || profileLoadRadioStateWritesHeld()) { return; }
        s->centerAudioPan();
    });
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
    if (wasPaired && !s->isDiversityParent() && !s->isDiversityChild()) { centerPanOnceReportsSettle(id); }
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
        if (currentSlice()) { matchNewDiversityChild(s); }
        return;
    }
    matchNewDiversityChild(s);
    if (!currentSlice()) { return; }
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
