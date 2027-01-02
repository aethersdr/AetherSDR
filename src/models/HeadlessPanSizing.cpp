#include "models/HeadlessPanSizing.h"

#include "core/GuiClientRegistrationState.h"
#include "core/LogManager.h"
#include "core/backends/DisplayObservation.h"
#include "core/backends/PanDisplayRequest.h"
#include "models/PanadapterModel.h"
#include "models/RadioModel.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <utility>

namespace AetherSDR {
namespace {
constexpr int kStartupLimit = 100;
constexpr qint64 kMs = 1'000'000;
constexpr qint64 kSettle = 250 * kMs;
constexpr qint64 kBudget = 3000 * kMs;
constexpr qint64 kSpacing = 5000 * kMs;

bool tiny(int value)
{
    return value > 0 && value <= kStartupLimit;
}

int axis(std::optional<int> value)
{
    return value && *value > 0 && *value <= 65535 ? *value : 0;
}
}

HeadlessPanSizing::HeadlessPanSizing(RadioModel& radio) : m_radio(radio)
{
    const QByteArray mode = qgetenv("AETHERD_DISPLAY_DIAGNOSTICS");
    m_observeOnly = mode == "observe";
    m_diagnostics = m_observeOnly || mode == "1";
    m_summary.setInterval(5000);
    m_summary.setTimerType(Qt::PreciseTimer);
    connect(&m_summary, &QTimer::timeout, this, [this] {
        for (const auto& entry : std::as_const(m_pans)) { summary(*entry, false); }
    });
    connect(&radio, &RadioModel::profileLoadStarted, this, [this](const QString& type) {
        if (type != QStringLiteral("global")) { return; }
        for (const auto& e : std::as_const(m_pans)) { suspend(*e); }
    });
    connect(&radio, &RadioModel::panDimensionsNeeded, this, [this](const QString& id) {
        reported(m_radio.panadapter(id), {});
    });
    const auto published = [this](PanadapterModel* pan) { reported(pan, {}); };
    connect(&radio, &RadioModel::panadapterAdded, this, published);
    connect(&radio, &RadioModel::panadapterReclaimed, this, published);
    connect(&radio, &RadioModel::panadapterRemoved, this, [this](const QString& id) {
        for (quint32 stream : m_pans.keys()) {
            const auto entry = m_pans.value(stream);
            if (!entry->pan || entry->pan->panId() == id) { retire(stream); }
        }
    });
}

HeadlessPanSizing::~HeadlessPanSizing()
{
    reset();
}

void HeadlessPanSizing::reset()
{
    m_registered.reset();
    m_summary.stop();
    for (const auto& entry : std::as_const(m_pans)) { summary(*entry, true); }
    m_pans.clear();
    m_parents.clear();
}

void HeadlessPanSizing::registered()
{
    m_registered = m_radio.controlSession();
    for (PanadapterModel* pan : m_radio.m_panadapters) {
        reported(pan, {});
    }
}

bool HeadlessPanSizing::current(const Entry& e) const
{
    return e.pan && e.session == m_radio.controlSession() && e.owner == e.pan->ownershipRevision()
        && e.pan->ownerHandle() && e.pan->ownerHandle() == m_radio.clientHandle()
        && m_radio.panadapter(e.pan->panId()) == e.pan;
}

bool HeadlessPanSizing::eligible(const Entry& e) const
{
    if (QThread::currentThread() != m_radio.thread() || !current(e) || m_registered != e.session
        || !m_radio.controlSessionCurrent(e.session) || !e.pan->lifecyclePublished()
        || m_radio.m_guiClientRegistrationState.phase() != GuiClientRegistrationState::Phase::Registered
        || m_radio.isRemoteSession() || m_radio.sessionOverTailscale() || m_radio.m_pathOverTailnet
        || !m_radio.receiveControlPanId(e.pan->panId())) {
        return false;
    }
    const auto control = m_radio.backendCapabilities().panDisplayControl;
    if (!control || !control->supports(PanDisplayField::Pixels)) { return false; }
    const auto diagnostics = m_radio.receiveStreamDiagnostics();
    return diagnostics && diagnostics->registered.pans.contains(e.pan->panStreamId());
}

void HeadlessPanSizing::retire(quint32 stream)
{
    const auto entry = m_pans.take(stream);
    if (m_pans.isEmpty()) { m_summary.stop(); }
    if (entry) { summary(*entry, true); }
    if (entry && m_parents.value(entry->data.child) == stream) {
        m_parents.remove(entry->data.child);
    }
}

void HeadlessPanSizing::pair(quint32 stream, Entry& e)
{
    Snapshot& s = e.data;
    const quint32 child = e.pan->wfStreamId();
    if (child == s.child) { return; }
    if (m_parents.value(s.child) == stream) { m_parents.remove(s.child); }
    s.child = child;
    e.childSince = m_now();
    e.rowLease.reset();
    e.rows = {};
    s.advancing = false;
    s.firstRowNs = s.rowNs = 0;
    s.samples = 0;
    s.lowMhz = s.highMhz = 0;
    s.timecode = 0;
    if (child) { m_parents.insert(child, stream); }
}

void HeadlessPanSizing::reported(PanadapterModel* pan, const DisplayValues& values,
                                 const SpectrumDecodeScale& syncedScale)
{
    if (!pan || !pan->panStreamId() || !pan->ownerHandle() || pan->ownerHandle() != m_radio.clientHandle()
        || m_radio.panadapter(pan->panId()) != pan) { return; }
    const quint32 stream = pan->panStreamId();
    auto entry = m_pans.value(stream);
    if (!entry || entry->pan != pan || !current(*entry)) {
        retire(stream);
        entry = std::make_shared<Entry>();
        entry->pan = pan;
        entry->owner = pan->ownershipRevision();
        entry->ordinal = ++m_started;
        entry->session = m_radio.controlSession();
        entry->intent = pan->displayIntentRevision(PanDisplayField::Pixels);
        entry->since = entry->afterSync = entry->intervalStart = m_now();
        if (m_diagnostics && !m_summary.isActive()) { m_summary.start(); }
        m_pans.insert(stream, entry);
        entry->timer.setSingleShot(true);
        entry->timer.setTimerType(Qt::PreciseTimer);
        connect(&entry->timer, &QTimer::timeout, this, [this, stream] { wake(stream); });
        // A nested status can retire and replace this ID while wake() still holds the old entry.
        const auto* identity = entry.get();
        connect(pan, &QObject::destroyed, entry.get(), [this, stream, identity] {
            if (m_pans.value(stream).get() == identity) { retire(stream); }
        });
        connect(pan, &PanadapterModel::geometryObservationChanged, entry.get(), [this, stream, identity] {
            const auto held = m_pans.value(stream);
            if (!held || held.get() != identity) { return; }
            if (!current(*held)) { retire(stream); }
        });
        connect(pan, &PanadapterModel::waterfallIdChanged, entry.get(), [this, stream, identity] {
            const auto held = m_pans.value(stream);
            if (!held || held.get() != identity) { return; }
            if (current(*held)) { pair(stream, *held); }
        });
    }
    pair(stream, *entry);
    Entry& e = *entry;
    Snapshot& s = e.data;
    if (e.intent != pan->displayIntentRevision(PanDisplayField::Pixels)) { superseded(e); }
    const int x = axis(values.xPixels);
    const int y = axis(values.yPixels);
    if (!s.initialX) { s.initialX = x; }
    if (!s.initialY) { s.initialY = y; }
    if (e.healthy && (tiny(x) || tiny(y))) {
        // A reset starts a new pair. Retain a veto against shrinking an
        // unreported working axis, but never reuse it as positive evidence.
        e.preserveWidth = s.x > kStartupLimit && s.x != RadioModel::kInitialPanPixels.width;
        e.preserveHeight = s.y > kStartupLimit && s.y != RadioModel::kInitialPanPixels.height;
        s.x = s.y = s.bins = e.smallFrames = 0;
        e.healthy = e.spent = false;
        e.searching = false;
    }
    // Compare the decoder's applied range, including any clamping, not partial status fields.
    const SpectrumDecodeScale& previous = e.syncedScale.valid() ? e.syncedScale : s.scale;
    const bool rangeChanged = syncedScale.valid()
        && (syncedScale.minDbm != previous.minDbm || syncedScale.maxDbm != previous.maxDbm
            || syncedScale.generation != previous.generation);
    if ((x && s.x != x) || (y && s.y != y) || e.geometry != pan->geometryRevision() || rangeChanged) {
        invalidate(e);
    }
    if (syncedScale.valid()) { e.syncedScale = syncedScale; }
    if (x) { s.x = x; e.preserveWidth = false; }
    if (y) { s.y = y; e.preserveHeight = false; }
    e.geometry = pan->geometryRevision();
    s.calibrated = s.y > kStartupLimit && s.y == pan->fftYPixels();
    if (!e.sending) { evaluate(e); }
}

void HeadlessPanSizing::arm(Entry& e, qint64 due)
{
    if (e.due == due) { return; }
    e.due = due;
    if (!due) {
        e.timer.stop();
        return;
    }
    const qint64 remainingMs = (due - m_now() + kMs - 1) / kMs;
    e.timer.start(static_cast<int>(std::clamp<qint64>(remainingMs, 1, 60000)));
}

void HeadlessPanSizing::suspend(Entry& e)
{
    invalidate(e);
    e.data.calibrated = false;
    e.data.x = e.data.y = e.smallFrames = 0;
    e.healthy = e.searching = false;
    e.since = m_now();
    e.settleUntil = e.confirmUntil = 0;
    e.data.qualifiedNs = 0;
    evaluate(e);
}

void HeadlessPanSizing::superseded(Entry& e)
{
    invalidate(e);
    e.data.calibrated = false;
    e.intent = e.pan->displayIntentRevision(PanDisplayField::Pixels);
    e.spent = true;
    e.healthy = false;
    e.settleUntil = e.confirmUntil = 0;
    e.data.qualifiedNs = 0;
    e.data.x = e.data.y = 0;
    e.data.decision = QStringLiteral("superseded");
    arm(e, 0);
}

void HeadlessPanSizing::evaluate(Entry& e)
{
    Snapshot& s = e.data;
    const qint64 now = m_now();
    if (!eligible(e)) {
        e.settleUntil = e.confirmUntil = 0;
        e.searching = false;
        arm(e, 0);
        return;
    }
    if (e.intent != e.pan->displayIntentRevision(PanDisplayField::Pixels)) {
        superseded(e);
        return;
    }
    if (const qint64 hold = m_radio.profileWriteHoldRemainingMs()) {
        e.settleUntil = e.confirmUntil = 0;
        s.decision = QStringLiteral("profile");
        arm(e, now + hold * kMs);
        return;
    }
    if (e.confirmUntil && now >= e.confirmUntil) {
        s.timedOut = true;
        s.decision = QStringLiteral("timeout");
        s.decisionNs = now;
        e.confirmUntil = 0;
    }
    if (e.spent) {
        const bool missing = s.x <= kStartupLimit || s.y <= kStartupLimit;
        arm(e, e.confirmUntil && !s.refreshed && missing ? s.dispatchNs + kSettle : e.confirmUntil);
        return;
    }
    if (!e.searching) {
        e.searching = true;
        e.searchUntil = now + kBudget;
    }
    const bool restored = s.x > kStartupLimit && s.y > kStartupLimit;
    const bool conflict = e.preserveWidth || e.preserveHeight
        || (!s.x && s.bins > kStartupLimit && s.bins != RadioModel::kInitialPanPixels.width);
    const bool need = tiny(s.x) || tiny(s.y) || (!s.x && !s.y && e.smallFrames >= 3);
    if (restored || conflict || !need) {
        e.settleUntil = 0;
        const bool waiting = !restored && !conflict && now < e.searchUntil;
        s.decision = restored ? QStringLiteral("preserved") : conflict ? QStringLiteral("conflict")
            : waiting ? QStringLiteral("waiting") : QStringLiteral("unknown");
        arm(e, waiting ? e.searchUntil : 0);
        return;
    }
    if (m_observeOnly) {
        s.decision = QStringLiteral("observing");
        arm(e, 0);
        return;
    }
    if (!e.settleUntil) {
        s.eligibleNs = now;
        s.decision = QStringLiteral("settling");
        e.settleUntil = qMax(now + kSettle, e.nextAllowed);
    }
    arm(e, e.settleUntil);
}

// Only the timer may dispatch. Older observation and profile callbacks
// merely change the evidence considered at this boundary.
void HeadlessPanSizing::wake(quint32 stream)
{
    const auto held = m_pans.value(stream);
    if (!held) { return; }
    Entry& e = *held;
    e.timer.stop();
    e.due = 0;
    if (!current(e)) { retire(stream); return; }
    evaluate(e);
    const qint64 now = m_now();
    // The FLEX-6700 can apply a pixel pair without echoing either axis.
    // Replay the existing status subscription once for pending writes.
    // Keep the original deadline even if the replay is refused or silent.
    if (e.confirmUntil && !e.sending && !e.data.refreshed && now >= e.data.dispatchNs + kSettle
        && (e.data.x <= kStartupLimit || e.data.y <= kStartupLimit)) {
        for (const auto& other : std::as_const(m_pans)) {
            if (other->confirmUntil && !other->sending && !other->data.refreshed
                && (other->data.x <= kStartupLimit || other->data.y <= kStartupLimit)) {
                other->data.refreshed = true;
                arm(*other, other->confirmUntil);
            }
        }
        m_radio.resyncDisplayInventory();
        return;
    }
    if (!e.settleUntil || e.settleUntil > now || e.spent || e.sending) { return; }
    arm(e, 0);
    e.settleUntil = 0;
    e.spent = true;
    e.sending = true;
    e.nextAllowed = now + kSpacing;
    Snapshot& s = e.data;
    s.refreshed = false;
    // The wire requires a pair. Retain each working radio-reported axis.
    s.requestedX = s.x > kStartupLimit ? s.x : RadioModel::kInitialPanPixels.width;
    s.requestedY = s.y > kStartupLimit ? s.y : RadioModel::kInitialPanPixels.height;
    ++s.requests;
    s.dispatchNs = now;
    s.decisionNs = now;
    s.decision = QStringLiteral("requested");
    invalidate(e);
    if (s.x != s.requestedX) { s.x = 0; }
    if (s.y != s.requestedY) { s.y = 0; s.calibrated = false; }
    e.confirmUntil = now + kBudget;
    const quint64 previousIntent = e.intent++;
    const QPointer<HeadlessPanSizing> self(this);
    const ReceiveDispatch result = m_radio.requestPanDimensions(
        e.pan, s.requestedX, s.requestedY, s.requestedX);
    if (!self || m_pans.value(stream) != held) { return; }
    e.sending = false;
    if (!current(e) || !e.confirmUntil) { return; }
    const quint64 currentIntent = e.pan->displayIntentRevision(PanDisplayField::Pixels);
    if (result != ReceiveDispatch::Dispatched && currentIntent == previousIntent) {
        // A pre-dispatch refusal does not consume a display intent.
        e.intent = previousIntent;
    } else if (currentIntent != e.intent) {
        superseded(e);
        return;
    }
    if (result != ReceiveDispatch::Dispatched) {
        s.refused = true;
        s.decision = QStringLiteral("refused");
        e.confirmUntil = 0;
    }
    evaluate(e);
}

void HeadlessPanSizing::invalidate(Entry& e)
{
    e.afterSync = m_now();
    e.consecutive = 0;
    e.data.firstMatchNs = e.data.qualifiedNs = 0;
}

void HeadlessPanSizing::qualify(Entry& e)
{
    Snapshot& s = e.data;
    if (e.sending || !s.calibrated || !s.scale.valid() || s.bins <= kStartupLimit
        || (e.syncedScale.valid() && (s.scale.minDbm != e.syncedScale.minDbm
                                       || s.scale.maxDbm != e.syncedScale.maxDbm))
        || (s.x && s.x != s.bins) || s.frameNs <= e.afterSync
        || !e.spectrumLease->current() || e.pan->fftYPixels() != s.y) {
        e.consecutive = 0;
        return;
    }
    if (e.consecutive == 0) { s.firstMatchNs = s.frameNs; }
    if (++e.consecutive != 3) { return; }
    if (!eligible(e) || m_radio.profileLoadRadioStateWritesHeld()) {
        e.consecutive = 0;
        return;
    }
    if (e.confirmUntil && m_now() >= e.confirmUntil) { evaluate(e); }
    s.qualifiedNs = s.frameNs;
    if (!s.x) {
        s.decision = QStringLiteral("observed-width");
        return;
    }
    e.healthy = true;
    if (e.confirmUntil) {
        s.decision = s.x == s.requestedX && s.y == s.requestedY
            ? QStringLiteral("confirmed") : QStringLiteral("radio-selected");
        s.decisionNs = m_now();
        e.confirmUntil = 0;
    }
    arm(e, 0);
}

void HeadlessPanSizing::spectrum(const ReceiveSpectrumFrame& frame)
{
    const auto e = m_pans.value(frame.streamId);
    const qint64 ns = frame.receipt.monotonicNs;
    if (!e || !current(*e) || !frame.current() || frame.binsDbm.isEmpty()
        || ns <= e->since || ns <= e->data.frameNs || ns > m_now()) { return; }
    Snapshot& s = e->data;
    if (e->intent != e->pan->displayIntentRevision(PanDisplayField::Pixels)) {
        superseded(*e);
        return;
    }
    const bool leaseChanged = e->spectrumLease && e->spectrumLease != frame.lease;
    if (leaseChanged || e->geometry != e->pan->geometryRevision()) {
        invalidate(*e);
        e->geometry = e->pan->geometryRevision();
        e->smallFrames = 0;
    }
    if (s.bins != frame.binsDbm.size() || s.scale.generation != frame.decodeScale.generation
        || s.scale.minDbm != frame.decodeScale.minDbm || s.scale.maxDbm != frame.decodeScale.maxDbm) {
        e->consecutive = 0;
        s.firstMatchNs = s.qualifiedNs = 0;
    }
    if (!m_diagnostics && s.qualifiedNs) { return; }
    if (m_diagnostics) { e->fft.observe(ns, frame.binsDbm); }
    e->spectrumLease = frame.lease;
    e->data.frameNs = ns;
    e->data.bins = int(frame.binsDbm.size());
    e->data.scale = frame.decodeScale;
    if (!s.qualifiedNs) { qualify(*e); }
    if (!e->spent && !e->data.x && !e->data.y) {
        const int before = e->smallFrames;
        e->smallFrames = tiny(e->data.bins) ? qMin(3, before + 1) : 0;
        if ((before == 3) != (e->smallFrames == 3)) { evaluate(*e); }
    }
}

void HeadlessPanSizing::waterfall(const ReceiveWaterfallRow& row)
{
    const auto e = m_pans.value(m_parents.value(row.streamId));
    const qint64 ns = row.receipt.monotonicNs;
    if (!e || !current(*e) || !row.current() || e->pan->wfStreamId() != row.streamId
        || !m_radio.displayWaterfallOwned(e->pan->waterfallId(), e->pan->panId())
        || row.intensity.isEmpty() || !(row.highMhz > row.lowMhz)
        || !std::isfinite(row.lowMhz) || !std::isfinite(row.highMhz)
        || ns <= e->childSince || ns <= e->data.rowNs || ns > m_now()) { return; }
    Snapshot& s = e->data;
    if (e->rowLease != row.lease) {
        e->rowLease = row.lease;
        e->rows = {};
        s.advancing = false;
        s.firstRowNs = ns;
    } else if (s.timecode != row.timecode) {
        if (s.advancing && !m_diagnostics) { return; }
        s.advancing = true;
    }
    if (m_diagnostics) { e->rows.observe(ns, row.intensity); }
    s.rowNs = ns;
    s.samples = int(row.intensity.size());
    s.lowMhz = row.lowMhz;
    s.highMhz = row.highMhz;
    s.timecode = row.timecode;
}

std::optional<HeadlessPanSizing::Snapshot> HeadlessPanSizing::snapshot(quint32 stream) const
{
    const auto e = m_pans.value(stream);
    if (!e || !current(*e) || !e->pan->lifecyclePublished() || !m_radio.controlSessionCurrent(e->session)) {
        return {};
    }
    Snapshot result = e->data;
    result.spectrumState = m_diagnostics ? e->fft.state(m_now()) : QStringLiteral("unobserved");
    result.rowState = m_diagnostics ? e->rows.state(m_now()) : QStringLiteral("unobserved");
    if ((e->spectrumLease && !e->spectrumLease->current()) || e->geometry != e->pan->geometryRevision()
        || e->intent != e->pan->displayIntentRevision(PanDisplayField::Pixels)) {
        result.qualifiedNs = 0;
    }
    if (e->rowLease && !e->rowLease->current()) { result.advancing = false; }
    return result;
}

void HeadlessPanSizing::summary(Entry& e, bool final)
{
    if (!m_diagnostics) { return; }
    const qint64 now = m_now();
    const Snapshot& s = e.data;
    const auto latency = [](qint64 start, qint64 end) {
        return start && end >= start ? (end - start) / 1e6 : -1.0;
    };
    const auto traffic = m_radio.backendReceiveTelemetry();
    const bool recent = traffic && traffic->current() && traffic->receipt.monotonicNs > 0
        && traffic->receipt.monotonicNs <= now && now - traffic->receipt.monotonicNs <= 2'000'000'000;
    const QJsonObject report{
        {"trafficCurrent", recent}, {"trafficMs", recent ? traffic->receipt.monotonicNs / 1e6 : 0.0},
        {"pan", e.ordinal}, {"fps", e.pan ? e.pan->fps() : -1},
        {"waterfallRate", e.pan ? e.pan->waterfallLineDuration() : -1},
        {"final", final}, {"ms", latency(e.intervalStart, now)}, {"ageMs", latency(e.since, now)},
        {"refreshed", s.refreshed},
        {"decision", s.decision}, {"requests", s.requests}, {"timeout", s.timedOut},
        {"initialX", s.initialX}, {"initialY", s.initialY}, {"x", s.x}, {"y", s.y},
        {"settleMs", latency(s.eligibleNs, s.dispatchNs)}, {"firstMs", latency(s.dispatchNs, s.firstMatchNs)},
        {"readyMs", latency(s.dispatchNs, s.qualifiedNs)}, {"ready", s.qualifiedNs != 0},
        {"bins", s.bins}, {"calibrated", s.calibrated}, {"generation", qint64(s.scale.generation)},
        {"floor", s.scale.minDbm}, {"ceiling", s.scale.maxDbm}, {"samples", s.samples},
        {"lowMhz", s.lowMhz}, {"highMhz", s.highMhz}, {"advancing", s.advancing},
        {"fft", e.fft.interval(now, traffic ? traffic->categories[ReceiveStreamStats::Spectrum]
                                            : ReceiveStreamStats::Counters{})},
        {"rows", e.rows.interval(now, traffic ? traffic->categories[ReceiveStreamStats::Waterfall]
                                              : ReceiveStreamStats::Counters{})}};
    e.intervalStart = now;
    qCInfo(lcProtocol).noquote() << "PAN_STATS" << QJsonDocument(report).toJson(QJsonDocument::Compact);
}

} // namespace AetherSDR
