#include "RemoteDisplayReceiver.h"
#include "RemoteEngineBackend.h"
#include "core/PerfTelemetry.h"
#include "core/LogManager.h"
#include <QByteArrayView>
#include <QJsonArray>
#include <algorithm>
#include <utility>

namespace AetherSDR::aetherd {

using control::displayId;
using control::RemoteDisplayFrame;
using control::RemoteView;

RemoteDisplayReceiver::RemoteDisplayReceiver(RemoteEngineBackend& backend)
    : m_owner(backend), m_options(RemoteView::fromEnvironment())
{
    m_clock.start();
    m_timer.setTimerType(Qt::PreciseTimer);
    QObject::connect(&m_timer, &QTimer::timeout, &backend, [this] {
        const auto keep = shared_from_this();
        tick();
    });
}

RemoteDisplayReceiver::~RemoteDisplayReceiver()
{
    reset();
}

void RemoteDisplayReceiver::View::invalidate()
{
    for (auto& p : planes) {
        if (p.lease) {
            p.lease->active = false;
            p.lease.reset();
        }
    }
}

void RemoteDisplayReceiver::reset()
{
    for (auto& v : m_views) {
        v.invalidate();
    }
    m_views.clear();
    m_subscription.clear();
    m_outstanding = 0;
    m_ack = 0;
}

void RemoteDisplayReceiver::welcome(const QJsonObject& result)
{
    const QJsonArray methods = result["capabilities"].toArray();
    m_enabled = methods.contains("display.remote.open") && methods.contains("display.remote.close")
        && methods.contains("display.remote.ack");
    if (m_enabled) {
        m_lastTick = m_clock.elapsed();
        m_timer.start(25);
    }
}

void RemoteDisplayReceiver::baseline(const QString& subscription)
{
    m_subscription = subscription;
}

void RemoteDisplayReceiver::configure(std::optional<RemoteView> view, const QString& pan, int delay)
{
    if (view && !view->valid()) { return; }
    m_options = view;
    m_pan = pan;
    m_delay = std::clamp(delay, 0, 5000);
    for (auto& v : m_views) {
        v.refused = false;
        v.retry = false;
    }
    reconcile();
}

void RemoteDisplayReceiver::request(const QString& method, const QJsonObject& params)
{
    if (!m_owner.m_scheduler.enqueueDisplay(method, params)) { return; }
    if (!m_outstanding++) {
        m_progress = m_clock.elapsed();
    }
}

void RemoteDisplayReceiver::reconcile()
{
    if (!m_enabled || m_subscription.isEmpty() || !m_owner.m_snapshotReady || m_owner.m_subscribePending) {
        return;
    }
    for (auto it = m_views.begin(); it != m_views.end();) {
        const auto* pan = m_owner.cached("panadapter", it.key());
        if (!m_options || (!m_pan.isEmpty() && it.key() != m_pan)
            || !pan || !pan->value["owned"].toBool()) {
            it->invalidate();
            if (it->pending || m_outstanding >= 16) {
                it->renew = true;
                ++it;
                continue;
            }
            if (it->alias) {
                request("display.remote.close", {{"binding", QString::number(it->alias)}});
            }
            it = m_views.erase(it);
        } else {
            ++it;
        }
    }
    if (m_options) {
        for (const auto& cached : std::as_const(m_owner.m_cache)) {
            if (cached.address["type"] != "panadapter" || !cached.value["owned"].toBool()
                || cached.address["radioSession"] != "radio-1") {
                continue;
            }
            const QString id = cached.address["id"].toString();
            if (id.isEmpty() || (!m_pan.isEmpty() && id != m_pan)
                || (!m_views.contains(id) && m_views.size() >= 8)) {
                continue;
            }
            View& v = m_views[id];
            const qint64 center = cached.value["centerHz"].toInteger(-1);
            const qint64 span = cached.value["bandwidthHz"].toInteger();
            if (v.center != center || v.span != span) {
                v.invalidate();
                v.renew = true;
                v.refused = false;
                v.center = center;
                v.span = span;
            }
            if (v.pending || v.refused || m_outstanding >= 16 || center < 0 || span <= 0
                || (v.alias && !v.renew && *m_options == v.options)) {
                continue;
            }
            QJsonObject params{{"subscription", m_subscription}, {"radioSession", "radio-1"},
                {"pan", id}, {"revision", QString::number(cached.revision)}, {"version", 1},
                {"format", "f32le"}, {"view", m_options->json()}};
            if (v.alias) {
                params.insert("replace", QString::number(v.alias));
            }
            // A refused rate or width change leaves the original binding live.
            // Geometry changes and suspend already invalidated the old lease.
            v.pending = true;
            request("display.remote.open", params);
        }
    }
    if (m_outstanding && m_owner.m_scheduler.queuedCount()) {
        m_owner.schedulePump();
    }
}

void RemoteDisplayReceiver::response(const QString& method, const QJsonObject& params,
                                     const QJsonObject& result, const QString& code)
{
    m_outstanding = std::max(0, m_outstanding - 1);
    m_progress = m_clock.elapsed();
    if (method == "resource.get") {
        const QJsonObject address = params["resource"].toObject();
        auto it = m_views.find(address["id"].toString());
        if (it == m_views.end() || !it->retry || !it->pending) { return; }
        it->pending = false;
        const qint64 revision = result["revision"].toInteger();
        if (code.isEmpty() && revision > 0 && result["resource"] == address) {
            m_owner.applyResource(address, quint64(revision), result["value"].toObject());
        } else {
            it->refused = true;
            it->error = "request.conflict";
        }
        return;
    }
    if (method == "display.remote.ack") {
        const auto ordinal = displayId(result["ordinal"]);
        if (!code.isEmpty() || !ordinal || ordinal != displayId(params["ordinal"])
            || ordinal > m_received || ordinal < m_consumed) {
            m_owner.fail("Display acknowledgement refused");
            return;
        }
        m_consumed = ordinal;
        m_uncreditedBytes = result["outstandingBytes"].toInt();
        return;
    }
    if (method != "display.remote.open" || params["subscription"] != m_subscription) {
        return;
    }
    auto it = m_views.find(params["pan"].toString());
    if (it == m_views.end() || !it->pending) { return; }
    View& v = *it;
    v.pending = false;
    if (!code.isEmpty()) {
        if (code == "request.conflict" && !v.retry) {
            // The change may still be coalesced. Refresh once independently
            // of an unrelated control's revision retry.
            v.retry = true;
            v.renew = true;
            v.pending = true;
            request("resource.get", {{"resource", QJsonObject{{"type", "panadapter"},
                {"radioSession", "radio-1"}, {"id", it.key()}}}});
        } else {
            v.refused = true;
            v.error = code;
        }
        return;
    }
    const quint64 id = displayId(result["binding"]);
    if (id <= m_lastAlias || id > UINT32_MAX || result["alias"].toInteger() != qint64(id)
        || result["view"] != params["view"] || result["format"] != "f32le"
        || result["version"] != 1 || !displayId(result["epoch"])) {
        m_owner.fail("Inconsistent display binding");
        return;
    }
    v.invalidate();
    v.options = *RemoteView::parse(result["view"].toObject());
    v.error.clear();
    v.refused = v.retry = false;
    v.renew = false;
    v.planes = {};
    v.boundAt = m_clock.elapsed();
    const QJsonObject cadence = result["cadence"].toObject();
    const int fps = std::clamp(cadence["radioReportedFps"].toInt(), 0, 1000);
    const int rowMs = std::clamp(cadence["waterfallRate"].toInt(), 0, 60000);
    v.planes[0].staleAfter = std::max({1000, 3000 / std::max(1, v.options.spectrumHz),
                                      fps ? 3000 / fps : 0});
    v.planes[1].staleAfter = std::max({1000, 3000 / std::max(1, v.options.waterfallHz), 3 * rowMs});
    v.minimumRevision = displayId(params["revision"]);
    v.epoch = displayId(result["epoch"]);
    v.sequence = 0;
    v.alias = m_lastAlias = id;
}

void RemoteDisplayReceiver::event(const QJsonObject& message)
{
    if (!m_enabled || message["v"] != 1 || message["sessionId"] != m_owner.m_sessionId) { return; }
    const quint64 id = displayId(message["binding"]);
    for (View& v : m_views) {
        if (!id || v.alias != id) { continue; }
        const QString name = message["state"].toString();
        if (name == "retired") {
            v.invalidate();
            v.alias = 0;
            v.renew = true;
            v.refused = false;
        } else {
            auto& plane = v.planes[message["plane"] == "waterfall"];
            plane.state = name;
            if (name == "throttled") { ++plane.throttles; }
        }
        return;
    }
}

void RemoteDisplayReceiver::checkPause()
{
    const qint64 now = m_clock.elapsed();
    if (now - m_lastTick > 1000) {
        for (auto& v : m_views) {
            v.invalidate();
            v.renew = true;
        }
    }
    m_lastTick = now;
}

void RemoteDisplayReceiver::tick()
{
    checkPause();
    const qint64 now = m_clock.elapsed();
    if (m_outstanding && now - m_progress > 8000) {
        m_owner.fail("Display control timed out");
        return;
    }
    if (m_received > m_ack && now - m_lastAck >= std::max(50, m_delay) && m_outstanding < 24) {
        m_ack = m_received;
        m_lastAck = now;
        request("display.remote.ack", {{"ordinal", QString::number(m_received)}});
    }
    reconcile();
}

void RemoteDisplayReceiver::receive(const QByteArray& payload)
{
    const auto decoded = RemoteDisplayFrame::decode(payload);
    if (!m_enabled || !decoded || decoded->ordinal != m_received + 1 || decoded->binding > m_lastAlias) {
        m_owner.fail("Invalid remote display sequence");
        return;
    }
    checkPause();
    const auto& f = *decoded;
    ++m_received;
    ++m_discarded;
    m_bytes += payload.size();
    for (auto it = m_views.begin(); it != m_views.end(); ++it) {
        View& v = it.value();
        if (v.alias != f.binding) { continue; }
        const auto* pan = m_owner.cached("panadapter", it.key());
        if (!pan || !pan->value["owned"].toBool() || !m_owner.m_snapshotReady
            || m_owner.m_subscribePending || v.renew || !(f.flags & RemoteDisplayFrame::Geometry)
            || f.epoch < v.epoch || f.revision < v.minimumRevision
            || f.center != v.center || qint64(f.span) != v.span) {
            return;
        }
        const int size = int(f.data.binsDbm.size());
        const bool projected = f.flags & RemoteDisplayFrame::Projected;
        Plane& p = v.planes[f.waterfall];
        if (f.source <= p.source || (f.waterfall
            ? (!v.options.waterfallHz || size > v.options.samples)
            : (!v.options.spectrumHz || f.data.sequence <= v.sequence
               || size > v.options.bins || (projected && (!v.options.peak || size != v.options.bins))))) {
            m_owner.fail("Inconsistent remote display data");
            return;
        }
        if (v.epoch != f.epoch) {
            v.invalidate();
        } else if (!f.waterfall && p.lease && v.scale != f.data.decodeScale.generation) {
            p.lease->active = false;
            p.lease.reset();
        }
        v.epoch = f.epoch;
        if (!p.lease) {
            p.lease = std::make_shared<ReceiveDataEpoch>();
            p.presented = std::make_shared<quint64>(0);
        }
        p.gaps += p.source ? f.source - p.source - 1 : 0;
        p.source = f.source;
        --m_discarded;
        const qint64 now = m_clock.elapsed();
        if (p.last < 0) {
            p.first = now - v.boundAt;
        } else {
            p.longest = std::max(p.longest, now - p.last);
        }
        p.last = now;
        p.input = f.original;
        p.output = size;
        p.state = "active";
        ++p.count;
        static const bool trace = qEnvironmentVariableIntValue("AETHERSDR_REMOTE_DISPLAY_TRACE") == 1;
        if (trace) {
            qCInfo(lcProtocol) << "display.receive" << f.binding << int(f.waterfall) << f.ordinal << f.source
                               << f.original << size << qChecksum(QByteArrayView(
                                   reinterpret_cast<const char*>(f.data.binsDbm.constData()), size * 4))
                               << payload.size() << p.gaps << m_consumed;
        }
        const ReceivePanMapping mapping{it.key(), f.center, qint64(f.span), int(f.height),
            bool(f.flags & RemoteDisplayFrame::Coherent), bool(f.flags & RemoteDisplayFrame::Black), f.ordinal, p.presented};
        if (f.waterfall) {
            emit m_owner.receiveWaterfallReady({0, f.data.binsDbm, f.low, f.high, f.timecode, f.black,
                PerfTelemetry::nowNs(), ReceiveReceipt::now(), p.lease, mapping});
        } else {
            v.sequence = f.data.sequence;
            v.scale = f.data.decodeScale.generation;
            emit m_owner.receiveSpectrumReady({0, f.data.binsDbm, f.data.decodeScale,
                PerfTelemetry::nowNs(), ReceiveReceipt::now(), p.lease, mapping});
        }
        return;
    }
}

QJsonObject RemoteDisplayReceiver::summary() const
{
    QJsonArray streams;
    for (auto it = m_views.cbegin(); it != m_views.cend(); ++it) {
        const View& v = *it;
        for (int i = 0; i < 2; ++i) {
            const Plane& p = v.planes[i];
            const int hz = i ? v.options.waterfallHz : v.options.spectrumHz;
            if (!hz) { continue; }
            const qint64 age = p.last < 0 ? -1 : m_clock.elapsed() - p.last;
            streams.append(QJsonObject{{"pan", it.key()}, {"plane", i ? "waterfall" : "spectrum"},
                {"binding", QString::number(v.alias)}, {"rate", hz}, {"native", int(p.input)},
                {"output", int(p.output)}, {"count", qint64(p.count)}, {"ageMs", age},
                {"gaps", qint64(p.gaps)}, {"source", QString::number(p.source)}, {"error", v.error},
                {"firstMs", p.first}, {"longestMs", p.longest}, {"throttles", qint64(p.throttles)},
                {"state", age > p.staleAfter && p.state == "active" ? QStringLiteral("stale") : p.state}});
        }
    }
    return {{"supported", m_enabled}, {"format", "f32le"}, {"bytes", m_bytes},
            {"messages", qint64(m_received)}, {"discarded", qint64(m_discarded)},
            {"credited", QString::number(m_consumed)}, {"outstandingAtAck", m_uncreditedBytes},
            {"pending", m_outstanding}, {"streams", streams}};
}

} // namespace AetherSDR::aetherd
