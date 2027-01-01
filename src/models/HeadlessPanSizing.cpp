#include "models/HeadlessPanSizing.h"

#include "core/GuiClientRegistrationState.h"
#include "core/backends/DisplayObservation.h"
#include "core/backends/PanDisplayRequest.h"
#include "models/PanadapterModel.h"
#include "models/RadioModel.h"

#include <QThread>
#include <cmath>

namespace AetherSDR {
namespace {
int axis(std::optional<int> value)
{
    return value && *value > 0 && *value <= 65535 ? *value : 0;
}
}

HeadlessPanSizing::HeadlessPanSizing(RadioModel& radio) : m_radio(radio)
{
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
    s.firstRowNs = s.rowNs = 0;
    s.samples = 0;
    s.lowMhz = s.highMhz = 0;
    s.timecode = 0;
    if (child) { m_parents.insert(child, stream); }
}

void HeadlessPanSizing::reported(PanadapterModel* pan, const DisplayValues& values)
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
        entry->session = m_radio.controlSession();
        entry->intent = pan->displayIntentRevision(PanDisplayField::Pixels);
        entry->since = m_now();
        m_pans.insert(stream, entry);
        connect(pan, &QObject::destroyed, entry.get(), [this, stream] { retire(stream); });
        connect(pan, &PanadapterModel::geometryObservationChanged, entry.get(), [this, stream] {
            const auto held = m_pans.value(stream);
            if (!current(*held)) { retire(stream); }
        });
        connect(pan, &PanadapterModel::waterfallIdChanged, entry.get(), [this, stream] {
            const auto held = m_pans.value(stream);
            if (current(*held)) { pair(stream, *held); }
        });
    }
    pair(stream, *entry);
    entry->geometry = pan->geometryRevision();
    if (const int x = axis(values.xPixels)) { entry->data.x = x; }
    if (const int y = axis(values.yPixels)) { entry->data.y = y; }
}

void HeadlessPanSizing::spectrum(const ReceiveSpectrumFrame& frame)
{
    const auto e = m_pans.value(frame.streamId);
    const qint64 ns = frame.receipt.monotonicNs;
    if (!e || !current(*e) || !frame.current() || frame.binsDbm.isEmpty()
        || ns <= e->since || ns <= e->data.frameNs || ns > m_now()) { return; }
    e->spectrumLease = frame.lease;
    e->data.frameNs = ns;
    e->data.bins = int(frame.binsDbm.size());
    e->data.scale = frame.decodeScale;
}

void HeadlessPanSizing::waterfall(const ReceiveWaterfallRow& row)
{
    const auto e = m_pans.value(m_parents.value(row.streamId));
    const qint64 ns = row.receipt.monotonicNs;
    if (!e || !current(*e) || !row.current() || e->pan->wfStreamId() != row.streamId
        || row.intensity.isEmpty() || !(row.highMhz > row.lowMhz)
        || !std::isfinite(row.lowMhz) || !std::isfinite(row.highMhz)
        || ns <= e->childSince || ns <= e->data.rowNs || ns > m_now()) { return; }
    Snapshot& s = e->data;
    if (e->rowLease != row.lease) {
        e->rowLease = row.lease;
        s.firstRowNs = ns;
    }
    s.rowNs = ns;
    s.samples = int(row.intensity.size());
    s.lowMhz = row.lowMhz;
    s.highMhz = row.highMhz;
    s.timecode = row.timecode;
}

std::optional<HeadlessPanSizing::Snapshot> HeadlessPanSizing::snapshot(quint32 stream) const
{
    const auto e = m_pans.value(stream);
    if (!e || !current(*e) || !e->pan->lifecyclePublished()) { return {}; }
    return e->data;
}

} // namespace AetherSDR
