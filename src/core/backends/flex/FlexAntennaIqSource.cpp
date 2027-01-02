#include "FlexAntennaIqSource.h"
#include "FlexCreateReply.h"

#include "core/LogManager.h"

#include <algorithm>
#include <utility>

namespace AetherSDR {

namespace {
// Its slice came 0.07 s after the panadapter. Without a free slice none comes.
constexpr int kSliceWindowMs = 1500;
// Frames of the old size and range still come for a moment after the radio has
// accepted new ones.
constexpr int kSwapMs = 300;
} // namespace

FlexAntennaIqSource::FlexAntennaIqSource(QObject* parent) : QObject(parent)
{
    m_sliceWindow.setSingleShot(true);
    m_sliceWindow.setInterval(kSliceWindowMs);
    connect(&m_sliceWindow, &QTimer::timeout, this, &FlexAntennaIqSource::releaseActive);
    m_swapTimer.setSingleShot(true);
    m_swapTimer.setInterval(kSwapMs);
    connect(&m_swapTimer, &QTimer::timeout, this, [this] {
        if (m_state == State::On && !m_shownPan.isEmpty() && !m_waterfalls.isEmpty()) {
            emit swapped(m_shownPan, m_shownWaterfall, m_panId, *m_waterfalls.cbegin());
        }
    });
}

bool FlexAntennaIqSource::send(const QString& command, const RadioControlCompletion& reply)
{
    return m_sink && m_sink(command, reply);
}

bool FlexAntennaIqSource::start(const AntennaIqRequest& request, AntennaIqCompletion completion)
{
    if (m_state != State::Off || !request.valid() || !m_sink || !m_handle || m_handle() == 0) {
        return false;
    }
    ++m_run;
    m_request = request;
    m_completion = std::move(completion);
    m_state = State::Waiting;
    if (m_otherCreations == 0) {
        create();
    }
    return true;
}

void FlexAntennaIqSource::create()
{
    m_state = State::Creating;
    m_awaiting = true;
    const quint64 run = m_run;
    if (!send(QStringLiteral("display panafall create x=100 y=100"),
              [this, run](const RadioControlReply& result) {
                  if (run == m_run) { created(result); }
              })
        && m_state == State::Creating && run == m_run) {
        created({RadioControlReply::Kind::Failed, -1, QStringLiteral("not sent")});
    }
}

void FlexAntennaIqSource::claim(const QString& panId)
{
    m_panId = panId;
    m_known.insert(panId);
    m_sliceWindow.start();
    releaseHeld();
}

void FlexAntennaIqSource::created(const RadioControlReply& result)
{
    if (m_state != State::Creating && m_state != State::Stopping) { return; }
    const QString id = result.kind == RadioControlReply::Kind::Accepted
        ? FlexCreateReply::parsePanafallCreatePanId(result.message) : QString();
    // Without a name it is the one that came meanwhile, if one did. Refused,
    // there is none, and what came is somebody else's.
    const bool refused = result.kind == RadioControlReply::Kind::Refused;
    const QString ours = id.isEmpty() && !refused ? m_guess : id;
    if (!ours.isEmpty()) { claim(ours); }
    if (m_state == State::Off) { return; }  // removed again already
    if (m_panId.isEmpty()) {
        gone();
        finish({RadioControlReply::Kind::Failed, result.code, result.message});
        return;
    }
    if (m_state == State::Stopping || id.isEmpty()) {
        remove();
        finish({RadioControlReply::Kind::Failed, result.code, result.message});
        return;
    }
    setUp();
}

void FlexAntennaIqSource::setUp()
{
    m_state = State::SettingUp;
    const quint64 run = m_run;
    // Nobody looks at it, so it needs no frames.
    const QStringList commands{
        // First: the radio remembers how it was when it left a band.
        QStringLiteral("center=%1 bandwidth=%2").arg(m_request.centerMhz, 0, 'f', 6)
            .arg(m_request.bandwidthMhz, 0, 'f', 6),
        QStringLiteral("rxant=%1").arg(m_request.antenna),
        QStringLiteral("rfgain=%1").arg(m_request.rfGain),
        QStringLiteral("fps=1"),
        QStringLiteral("daxiq_channel=%1").arg(m_request.iqChannel)};
    // In whatever order the answers come.
    const auto isNeeded = [](const QString& command) { return !command.startsWith(QLatin1String("fps")); };
    m_unanswered = static_cast<int>(std::count_if(commands.cbegin(), commands.cend(), isNeeded));
    for (const QString& command : commands) {
        const auto answered = [this, run, needed = isNeeded(command)](const RadioControlReply& result) {
            if (!needed || run != m_run || m_state != State::SettingUp) { return; }
            if (result.kind != RadioControlReply::Kind::Accepted) {
                remove();
                finish(result);
            } else if (--m_unanswered == 0) {
                m_state = State::On;
                finish(result);
            }
        };
        if (!send(QStringLiteral("display pan set %1 %2").arg(m_panId, command), answered)) {
            answered({RadioControlReply::Kind::Failed, -1, QStringLiteral("not sent")});
        }
        if (run != m_run || m_state == State::Stopping || m_state == State::Off) { return; }
    }
}

bool FlexAntennaIqSource::retune(double centerMhz)
{
    if (!std::isfinite(centerMhz) || centerMhz <= 0.0) { return false; }
    if (m_state == State::Waiting || m_state == State::Creating) {
        m_request.centerMhz = centerMhz;  // setUp() sends it
        return true;
    }
    return (m_state == State::On || m_state == State::SettingUp)
        && send(QStringLiteral("display pan set %1 center=%2").arg(m_panId).arg(centerMhz, 0, 'f', 6));
}

bool FlexAntennaIqSource::show(const QString& panId, const QString& waterfallId,
                               const QStringList& panLook, const QStringList& waterfallLook)
{
    if (panId.isEmpty() || waterfallId.isEmpty()) {
        if (!m_shownPan.isEmpty() && m_state == State::On) {
            send(QStringLiteral("display pan set %1 fps=1").arg(m_panId));
        }
        hide();
        return true;
    }
    if (m_state != State::On || m_waterfalls.isEmpty() || panId == m_panId) { return false; }
    hide();
    m_shownPan = panId;
    m_shownWaterfall = waterfallId;
    for (const QString& fields : waterfallLook) { alsoSet(waterfallId, fields); }
    for (const QString& fields : panLook) { alsoSet(panId, fields); }
    m_swapTimer.start();
    return true;
}

void FlexAntennaIqSource::alsoSet(const QString& id, const QString& fields)
{
    if (m_state != State::On || id.isEmpty() || fields.isEmpty()) { return; }
    if (id == m_shownPan) {
        send(QStringLiteral("display pan set %1 %2").arg(m_panId, fields));
    } else if (id == m_shownWaterfall && !m_waterfalls.isEmpty()) {
        send(QStringLiteral("display panafall set %1 %2").arg(*m_waterfalls.cbegin(), fields));
    }
}

void FlexAntennaIqSource::hide()
{
    m_swapTimer.stop();
    if (m_shownPan.isEmpty()) { return; }
    m_shownPan.clear();
    m_shownWaterfall.clear();
    emit swapped({}, {}, {}, {});
}

void FlexAntennaIqSource::finish(const RadioControlReply& result)
{
    if (const AntennaIqCompletion completion = std::exchange(m_completion, {})) {
        completion(result, result.kind == RadioControlReply::Kind::Accepted ? m_panId : QString());
    }
}

void FlexAntennaIqSource::stop()
{
    m_completion = {};
    switch (m_state) {
    case State::Off:
    case State::Stopping:
        return;
    case State::Waiting:
        gone();
        return;
    case State::Creating:
        // The reply names what there is to remove.
        m_state = State::Stopping;
        return;
    case State::SettingUp:
    case State::On:
        remove();
        return;
    }
}

void FlexAntennaIqSource::remove()
{
    hide();
    // Until the radio reports it gone its reports are still kept back.
    m_state = State::Stopping;
    const quint64 run = m_run;
    const auto answered = [this, run](const RadioControlReply& result) {
        if (run != m_run || result.kind == RadioControlReply::Kind::Accepted) { return; }
        qCWarning(lcProtocol) << "FlexAntennaIqSource: could not remove" << m_panId << result.message;
        gone();
    };
    if (!send(QStringLiteral("display panafall remove %1").arg(m_panId), answered)) {
        answered({RadioControlReply::Kind::Failed, -1, QStringLiteral("not sent")});
    }
}

void FlexAntennaIqSource::gone()
{
    hide();
    ++m_run;
    m_state = State::Off;
    m_known.remove(m_panId);
    m_panId.clear();
    m_waterfalls.clear();
    m_slices.clear();
    releaseHeld();
    releaseActive();
}

void FlexAntennaIqSource::sessionEnded()
{
    const bool was = active();
    m_known.clear();
    m_held.clear();
    m_heldSlices.clear();
    m_active.clear();
    m_otherCreations = 0;
    m_queued.clear();
    gone();
    if (was) {
        finish({RadioControlReply::Kind::Cancelled, -1, QStringLiteral("disconnected")});
        emit lost();
    }
}

void FlexAntennaIqSource::whenPanIdsAreClear(std::function<void()> create)
{
    if ((m_state == State::Creating || m_state == State::Stopping) && m_panId.isEmpty()) {
        m_queued.append(std::move(create));
    } else {
        create();
    }
}

void FlexAntennaIqSource::panCreationEnded()
{
    if (m_otherCreations > 0 && --m_otherCreations == 0 && m_state == State::Waiting) {
        create();
    }
}

void FlexAntennaIqSource::releaseHeld()
{
    m_awaiting = false;
    m_guess.clear();
    m_candidates.clear();
    m_fallOf.clear();
    m_sliceOf.clear();
    // Now it is clear whose each of them is.
    const QList<DisplayObservation> held = std::exchange(m_held, {});
    const QList<SliceObservation> slices = std::exchange(m_heldSlices, {});
    for (const DisplayObservation& observation : held) { filter(observation); }
    for (const SliceObservation& observation : slices) { filter(observation); }
    const auto queued = std::exchange(m_queued, {});
    for (const auto& create : queued) { create(); }
}

void FlexAntennaIqSource::leave(const QString& panId)
{
    m_candidates.remove(panId);
    m_known.insert(panId);
    QList<DisplayObservation> displays;
    QList<SliceObservation> slices;
    m_held.removeIf([&](const DisplayObservation& held) {
        const bool its = held.id == panId || m_fallOf.value(held.id) == panId;
        if (its) { displays.append(held); }
        return its;
    });
    m_heldSlices.removeIf([&](const SliceObservation& held) {
        const bool its = m_sliceOf.value(held.sliceId) == panId;
        if (its) { slices.append(held); }
        return its;
    });
    m_fallOf.removeIf([&](const auto& entry) { return entry.value() == panId; });
    m_sliceOf.removeIf([&](const auto& entry) { return entry.value() == panId; });
    for (const DisplayObservation& observation : displays) { filter(observation); }
    for (const SliceObservation& observation : slices) { filter(observation); }
}

void FlexAntennaIqSource::filter(const DisplayObservation& observation)
{
    const QString& id = observation.id;
    if (observation.kind == DisplayObservation::Kind::Waterfall) {
        if (m_awaiting && observation.pairedId && m_candidates.contains(*observation.pairedId)) {
            m_fallOf.insert(id, *observation.pairedId);
        }
        if (m_awaiting && m_fallOf.contains(id)) { m_held.append(observation); return; }
        const bool ours = m_waterfalls.contains(id)
            || (!m_panId.isEmpty() && observation.pairedId == m_panId);
        if (!ours) { emit displayObserved(observation); return; }
        if (observation.removed) { m_waterfalls.remove(id); } else { m_waterfalls.insert(id); }
        return;
    }
    if (!m_panId.isEmpty() && id == m_panId) {
        if (observation.pairedId && !observation.pairedId->isEmpty()) {
            m_waterfalls.insert(*observation.pairedId);
        }
        if (observation.removed) {
            const bool wanted = m_state != State::Stopping;
            gone();
            if (wanted) {
                finish({RadioControlReply::Kind::Failed, -1, QStringLiteral("removed")});
                emit lost();
            }
        }
        return;
    }
    if (m_awaiting && !m_known.contains(id) && (m_candidates.contains(id) || !observation.removed)) {
        if (!observation.ownerHandle || *observation.ownerHandle == m_handle()) {
            m_candidates.insert(id);
            if (observation.pairedId && !observation.pairedId->isEmpty()) {
                m_fallOf.insert(*observation.pairedId, id);
            }
            m_held.append(observation);
            if (observation.ownerHandle && m_guess.isEmpty()) {
                m_guess = id;
                m_sliceWindow.start();
            }
            return;
        }
        leave(id);  // what was held about it goes first
    }
    if (observation.removed) { m_known.remove(id); } else { m_known.insert(id); }
    emit displayObserved(observation);
}

void FlexAntennaIqSource::removeSlice(int sliceId)
{
    if (!m_slices.contains(sliceId)) {
        m_slices.insert(sliceId);
        // At once, without muting first: every command takes its time.
        send(QStringLiteral("slice remove %1").arg(sliceId));
    }
}

void FlexAntennaIqSource::filter(const SliceObservation& observation)
{
    const int id = observation.sliceId;
    const SliceDelta& values = observation.values;
    const bool removed = values.inUse && !*values.inUse;
    if (m_awaiting && values.panId && m_candidates.contains(*values.panId)) {
        m_sliceOf.insert(id, *values.panId);
    }
    if (m_awaiting && m_sliceOf.contains(id)) { m_heldSlices.append(observation); return; }
    if (m_slices.contains(id)) {
        if (removed) {
            m_slices.remove(id);
            if (m_slices.isEmpty()) { releaseActive(); }
        }
        return;
    }
    if (!m_panId.isEmpty() && values.panId == m_panId && !removed) {
        removeSlice(id);
        return;
    }
    if (values.active && m_sliceWindow.isActive()) {
        // Its slice takes over as the active one and gives it back: only what
        // is true in the end is reported.
        SliceObservation rest = observation;
        rest.values.active.reset();
        SliceObservation& active = m_active[id];
        active.sliceId = id;
        active.statusEpoch = observation.statusEpoch;
        active.values.active = values.active;
        emit sliceObserved(rest);
        return;
    }
    if (removed) { m_active.remove(id); }
    emit sliceObserved(observation);
}

void FlexAntennaIqSource::releaseActive()
{
    m_sliceWindow.stop();
    const auto active = std::exchange(m_active, {});
    for (const SliceObservation& observation : active) { emit sliceObserved(observation); }
}

} // namespace AetherSDR
