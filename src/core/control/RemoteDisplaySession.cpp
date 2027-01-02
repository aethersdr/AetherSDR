#include "RemoteDisplaySession.h"

#include "core/LogManager.h"
#include "core/PerfTelemetry.h"
#include <QByteArrayView>
#include <QPointer>
#include <QScopeGuard>
#include <utility>
#include <algorithm>

namespace AetherSDR::control {

RemoteDisplaySession::RemoteDisplaySession(ControlSession& session, DisplayProvider provider,
                                           Transport transport)
    : m_session(session), m_provider(std::move(provider)), m_transport(std::move(transport))
{
    m_clock.start();
    m_timer.setTimerType(Qt::PreciseTimer);
    m_timer.setInterval(5);
    connect(&m_timer, &QTimer::timeout, this, &RemoteDisplaySession::flush);
    m_session.setRemoteDisplay([this](const ProtocolRequest& request) { return handle(request); });
}

RemoteDisplaySession::~RemoteDisplaySession()
{
    m_session.setRemoteDisplay({});
}

QJsonObject RemoteDisplaySession::handle(const ProtocolRequest& request)
{
    const auto reject = [&](const QString& code, const QString& why) {
        return ControlProtocolCodec::errorResponse(request.id, {code, why, {}, false});
    };
    const auto success = [&](const QJsonObject& result) {
        return ControlProtocolCodec::successResponse(request.id, result);
    };
    const auto invalid = [&] { return reject("request.invalid_params", "invalid display request"); };
    const QJsonObject& p = request.params;
    if (request.method == "display.remote.ack") {
        if (p.size() != 1 || !m_credit.acknowledge(displayId(p["ordinal"]))) {
            return invalid();
        }
        return success({{"ordinal", p["ordinal"]}, {"outstandingBytes", m_credit.bytes()}});
    }
    if (request.method == "display.remote.close") {
        const quint64 id = displayId(p["binding"]);
        if (p.size() != 1 || !m_bindings.removeIf([id](const auto& b) { return b->alias == id; })) {
            return invalid();
        }
        return success(p);
    }
    if (request.method != "display.remote.open") {
        return reject("method.not_found", "unknown display method");
    }
    const auto view = RemoteView::parse(p["view"].toObject());
    const quint64 replace = displayId(p["replace"]);
    const ResourceAddress address{"panadapter", p["radioSession"].toString(), p["pan"].toString()};
    const QString subscription = p["subscription"].toString();
    if (p.size() != (replace ? 8 : 7) || p["version"].toInt() != 1 || p["format"] != "f32le"
        || !view || address.radioSession != "radio-1" || address.id.isEmpty()
        || !displayId(p["revision"]) || (p.contains("replace") && !replace)) {
        return invalid();
    }
    const auto snapshot = m_session.observed(subscription, address);
    if (!snapshot || !snapshot->value["owned"].toBool()) {
        return reject("resource.not_found", "need a live subscription to an owned pan");
    }
    if (snapshot->revision != displayId(p["revision"])) {
        return reject("request.conflict", "refresh pan observation");
    }
    // A new snapshot can overtake a queued resync. The old subscription
    // cannot reserve this pan until the next timer tick.
    m_bindings.removeIf([this](const auto& binding) {
        return !m_session.observed(binding->subscription, binding->address);
    });
    int memory = view->memory();
    qint64 rate = view->bytesPerSecond();
    std::shared_ptr<Binding> previous;
    for (const auto& b : std::as_const(m_bindings)) {
        if (b->address == address) {
            previous = b;
        } else {
            memory += b->view.memory();
            rate += b->view.bytesPerSecond();
        }
    }
    if ((previous ? previous->alias : 0) != replace
        || (previous && previous->subscription != subscription)) {
        return reject("display.binding", "name the current binding to replace it");
    }
    if ((!previous && m_bindings.size() >= 8) || memory > 2 * 1024 * 1024
        || rate > 3 * 1024 * 1024 || m_lastAlias == UINT32_MAX) {
        return reject("transport.limit_exceeded", "reduce display capacity or rate");
    }
    auto b = std::make_shared<Binding>();
    b->feed = m_provider(address.id);
    if (!b->feed || !b->feed->current()) {
        return reject("resource.not_found", "source unavailable");
    }
    b->alias = ++m_lastAlias;
    b->address = address;
    b->subscription = subscription;
    b->view = *view;
    for (int i = 0; i < 2; ++i) {
        b->planes[i].consumed = b->feed->planes[i].frame.source;
    }
    if (previous) {
        m_bindings.removeOne(previous);
    }
    // Wake on the first observation of a turn. Encoding in the producer's
    // signal would block its other consumers. A timer still services pending
    // rate limits, backpressure and retirement without another observation.
    b->notification = connect(b->feed.get(), &DisplayFeed::available, this, [this] {
        if (m_queued) { return; }
        m_queued = true;
        QMetaObject::invokeMethod(this, [this] {
            m_queued = false;
            flush();
        }, Qt::QueuedConnection);
    });
    m_bindings.append(b);
    if (!m_timer.isActive()) {
        m_timer.start();
    }
    return success({{"binding", QString::number(b->alias)}, {"alias", qint64(b->alias)},
                    {"format", "f32le"}, {"version", 1}, {"view", view->json()},
                    {"epoch", QString::number(b->feed->geometry())},
                    {"centerHz", snapshot->value["centerHz"]}, {"bandwidthHz", snapshot->value["bandwidthHz"]},
                    {"dbmRange", snapshot->value["dbmRange"]}, {"cadence", snapshot->value["displayCadence"]}});
}

void RemoteDisplaySession::state(Binding& b, int i, const QString& name)
{
    Plane& plane = b.planes[i];
    plane.desired = name;
    const qint64 now = nowNs() / 1000000;
    if (name != "retired" && (name == plane.status || now - plane.notified < 500)) {
        return;
    }
    plane.status = name;
    plane.notified = now;
    m_transport.notify({{"v", 1}, {"sessionId", m_session.sessionId()}, {"event", "display.remote.state"}, {"binding", QString::number(b.alias)},
              {"plane", i ? "waterfall" : "spectrum"}, {"state", name},
              {"source", QString::number(b.feed->planes[i].frame.source)},
              {"sent", QString::number(plane.sent)}, {"skipped", QString::number(plane.skipped)}});
}

bool RemoteDisplaySession::deliver(Binding& b, int i, const ResourceSnapshot& resource)
{
    const int hz = i ? b.view.waterfallHz : b.view.spectrumHz;
    Plane& plane = b.planes[i];
    auto& slot = b.feed->planes[i];
    const qint64 now = nowNs();
    if (!hz || now < plane.due) {
        return false;
    }
    if (slot.frame.source <= plane.consumed) {
        if (plane.desired.isEmpty()) {
            state(b, i, "waiting");
        } else if (plane.status != plane.desired) {
            state(b, i, plane.desired);
        }
        return false;
    }
    const int capacity = i ? b.view.samples : b.view.bins;
    const int n = std::min(capacity, int(slot.frame.original));
    const int bytes = (i ? 112 : 128) + n * 4;
    const qint64 backlog = m_transport.backlog();
    if (!m_credit.fits(bytes) || backlog < 0 || backlog + bytes >
        std::min<qint64>(512 * 1024, m_session.maxQueuedOutputBytes() / 2)) {
        state(b, i, "throttled");
        return false;
    }
    plane.skipped += slot.frame.source - plane.consumed - 1;
    plane.consumed = slot.frame.source;
    if (!slot.current() || slot.frame.epoch != b.feed->geometry()) {
        return false;
    }
    if (!slot.error.isEmpty() || (slot.frame.original > quint32(n) && (i || !b.view.peak))) {
        state(b, i, slot.error.isEmpty() ? "oversize" : slot.error);
        return false;
    }
    RemoteDisplayFrame f = slot.frame;
    f.binding = b.alias;
    f.ordinal = m_credit.next();
    f.revision = resource.revision;
    if (!i) {
        if (f.original > quint32(n)) {
            auto& projected = slot.projections[n];
            if (projected.isEmpty()) {
                projected = RemoteDisplayFrame::project(f.data.binsDbm, n);
            }
            f.data.binsDbm = projected;
            f.flags |= RemoteDisplayFrame::Projected;
        }
        if (!b.tap.offer(b.alias, f.data.binsDbm, f.data.emittedNs, f.data.decodeScale)) {
            state(b, i, "invalid");
            return false;
        }
        f.data = *b.tap.take(b.alias);
    }
    const QByteArray payload = f.encode();
    if (payload.size() != bytes) {
        state(b, i, "invalid");
        return false;
    }
    if (!m_session.observed(b.subscription, b.address) || !b.feed->current() || !slot.current()) {
        return false;
    }
    const QPointer<RemoteDisplaySession> guard(this);
    const auto write = m_transport.write;
    const qint64 observedNs = slot.observedNs;
    static const bool trace = qEnvironmentVariableIntValue("AETHERSDR_REMOTE_DISPLAY_TRACE") == 1;
    const quint16 inputCheck = trace ? qChecksum(QByteArrayView(
        reinterpret_cast<const char*>(slot.frame.data.binsDbm.constData()), slot.frame.original * 4)) : 0;
    if (!write(payload) || !guard) {
        return true;
    }
    if (!m_credit.commit(bytes)) {
        m_session.revokeAuthorization();
        return true;
    }
    ++plane.sent;
    if (trace) {
        qCInfo(lcProtocol) << "display.send" << b.alias << i << f.ordinal << f.source
                           << f.original << n << inputCheck << qChecksum(QByteArrayView(payload).last(n * 4))
                           << bytes << backlog << m_credit.bytes() << plane.skipped
                           << (f.data.emittedNs > 0 ? PerfTelemetry::nowNs() - f.data.emittedNs : -1)
                           << PerfTelemetry::nowNs() - observedNs;
    }
    const qint64 period = 1000000000LL / hz;
    plane.due = std::max(now - period / 2, plane.due) + period;
    if (m_session.observed(b.subscription, b.address) && b.feed->current()) {
        state(b, i, "active");
    }
    return true;
}

void RemoteDisplaySession::flush()
{
    if (m_flushing || m_transport.backlog() < 0) {
        return;
    }
    m_flushing = true;
    const QPointer<RemoteDisplaySession> guard(this);
    const auto reset = qScopeGuard([guard] { if (guard) { guard->m_flushing = false; } });
    int left = int(m_bindings.size()) * 2;
    int budget = 4;
    while (left-- && budget && !m_bindings.isEmpty()) {
        m_cursor %= int(m_bindings.size()) * 2;
        const auto b = m_bindings.at(m_cursor / 2);
        const int i = m_cursor++ % 2;
        const auto resource = m_session.observed(b->subscription, b->address);
        if (!resource || !resource->value["owned"].toBool() || !b->feed->current()) {
            m_bindings.removeOne(b);
            if (m_session.canObserve()) {
                state(*b, i, "retired");
            }
        } else if (deliver(*b, i, *resource)) {
            --budget;
        }
        if (!guard) {
            return;
        }
    }
    if (m_bindings.isEmpty()) {
        m_timer.stop();
    }
}

} // namespace AetherSDR::control
