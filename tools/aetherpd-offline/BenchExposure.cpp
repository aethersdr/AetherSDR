#include "BenchExposure.h"
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <algorithm>
#include <cmath>

namespace AetherSDR {
namespace {
// Keyed time since the last confirmed cold load, or -1 unless every record from
// the first one on accounts for it and the last key has a confirmed end.
qint64 replayedUseMs(const QJsonArray& events)
{
    qint64 used = -1;
    qint64 allowed = 0;  // of the key that is open, or 0
    for (const QJsonValue& value : events) {
        const QJsonObject e = value.toObject();
        const QString event = e.value("event").toString();
        if (event == "recoveredStop") {
            used = 60000;
            allowed = 0;
            continue;
        }
        const qint64 duration = e.value("durationMs").toInteger();
        if (event == "cold" && !allowed) {
            used = 0;
        } else if (event == "pending" && used >= 0 && !allowed && duration > 0 && duration <= 10000
                   && e.value("usedMs").toInteger(-1) == used && used + duration <= 60000) {
            allowed = duration;
        } else if (event == "ceased" && used >= 0 && allowed && duration > 0 && duration <= allowed
                   && e.value("usedMs").toInteger(-1) == used + duration) {
            used += duration;
            allowed = 0;
        } else {
            used = -1;
            allowed = 1;  // only a recovered stop can follow
        }
    }
    return allowed || events.last().toObject().value("event") != "ceased" ? -1 : used;
}
}

BenchExposure::BenchExposure(const QString& path, qint64 now)
    : m_path(path), m_lock(path + QStringLiteral(".lock")), m_clock(now), m_end(now)
{
    m_lock.setStaleLockTime(0);
    if (now < 0 || !m_lock.tryLock()) {
        return;
    }
    QFile file(path);
    m_unresolved = file.exists();
    if (!file.open(QIODevice::ReadOnly)) {
        return;
    }
    m_events = QJsonDocument::fromJson(file.readAll()).array();
    if (m_events.isEmpty()) {
        return;
    }
    const qint64 used = replayedUseMs(m_events);
    if (used > 0) {
        m_used = used;
        m_unresolved = false;
        // A fresh process cannot spend time credited on a previous clock.
        m_state = State::Cooling;
    }
}

bool BenchExposure::persist()
{
    QSaveFile file(m_path);
    const QByteArray data = QJsonDocument(m_events).toJson(QJsonDocument::Compact);
    if (!m_lock.isLocked() || !file.open(QIODevice::WriteOnly)
        || file.write(data) != data.size() || !file.commit()) {
        m_unresolved = true;
        m_state = State::Unknown;
        return false;
    }
    return true;
}

bool BenchExposure::confirmRecoveryStop(qint64 now, bool rfAbsent)
{
    if (m_state != State::Unknown || !m_unresolved || !rfAbsent || now < m_clock || now < 0) {
        return false;
    }
    // Without a confirmed end, no interval on the previous clock earns cooling.
    m_end = m_clock = now;
    m_used = 60000;
    m_state = State::Cooling;
    m_unresolved = false;
    m_events.append(QJsonObject{{"event", "recoveredStop"}, {"atMs", now}});
    return persist();
}

bool BenchExposure::confirmCold(qint64 now, const QString& evidence, bool rfAbsent)
{
    if (m_unresolved || evidence.trimmed().isEmpty() || !rfAbsent || now < m_clock || now < 0
        || m_state == State::Monitoring || m_state == State::StopRequested
        || (m_state == State::Cooling && now - m_end < 30000)) {
        return false;
    }
    m_used = 0;
    m_clock = now;
    m_events.append(QJsonObject{{"event", "cold"}, {"atMs", now}, {"evidence", evidence}});
    m_state = State::Ready;
    return persist();
}

bool BenchExposure::valid(qint64 now, const Observation& p) const
{
    return now >= m_clock && p.stampMs >= 0 && p.stampMs <= now
        && now - p.stampMs <= m_limits.maxAgeMs && p.port == 5 && p.exclusive && p.bypass
        && p.control && p.watchdog && p.thermalSafe && p.feedbackSafe
        && p.forwardW >= 0 && p.forwardW <= p.upperBoundW && p.upperBoundW > 0
        && p.upperBoundW <= m_limits.forwardW && p.reflectedW >= 0
        && p.reflectedW < m_limits.reflectedW && p.swr >= 1 && p.swr < m_limits.swr;
}

bool BenchExposure::begin(qint64 now, const Limits& l, const Observation& proof, bool operatorIntent)
{
    if (!operatorIntent || now < m_clock || (m_state != State::Ready
        && !(m_state == State::Cooling && now - m_end >= 30000))) {
        return false;
    }
    m_limits = l;
    if (!(l.frequencyHz > 0 && l.frequencyHz <= 54000000 && l.forwardW > 0 && l.forwardW <= 15
          && std::isfinite(l.reflectedW) && l.reflectedW > 0 && std::isfinite(l.swr) && l.swr > 1
          && l.durationMs > 0 && l.durationMs <= 10000 && m_used + l.durationMs <= 60000
          && l.reserveMs > 0 && l.timeoutMs > l.reserveMs && l.timeoutMs <= l.durationMs
          && l.maxAgeMs > 0 && l.maxAgeMs <= l.reserveMs && valid(now, proof))) {
        return false;
    }
    m_last = proof;
    m_start = m_clock = now;
    m_peak = proof.forwardW;
    m_energy = 0;
    m_events.append(QJsonObject{{"event", "pending"}, {"atMs", now}, {"usedMs", m_used},
        {"port", proof.port}, {"frequencyHz", l.frequencyHz}, {"upperLimitW", l.forwardW},
        {"maxReflectedW", l.reflectedW}, {"maxSwr", l.swr}, {"durationMs", l.durationMs},
        {"timeoutMs", l.timeoutMs}, {"reserveMs", l.reserveMs}});
    m_state = State::Monitoring;
    return persist();
}

qint64 BenchExposure::remainingMs(qint64 now) const
{
    if (m_state != State::Monitoring || now < m_clock) {
        return 0;
    }
    return std::max<qint64>(0, m_limits.timeoutMs - m_limits.reserveMs - (now - m_start));
}

BenchExposure::State BenchExposure::poll(qint64 now, const Observation& proof, bool abort)
{
    if (m_state != State::Monitoring) {
        return m_state;
    }
    if (abort || !valid(now, proof) || !remainingMs(now) || proof.stampMs < m_last.stampMs
        || now - m_clock > m_limits.maxAgeMs) {
        // Keep the triggering observation separate from trusted power readings.
        // Defer disk I/O until cessation. A crash leaves the pending record.
        m_stop = proof;
        m_operatorAbort = abort;
        m_clock = std::max(m_clock, now);
        m_state = State::StopRequested;
        return m_state;
    }
    m_energy += (now - m_clock) * .0005 * (m_last.forwardW + proof.forwardW);
    m_clock = now;
    m_last = proof;
    m_peak = std::max(m_peak, proof.forwardW);
    return m_state;
}

bool BenchExposure::ceased(qint64 now, bool confirmed)
{
    if (!confirmed || now <= m_start || now < m_clock || m_state != State::StopRequested) {
        return false;
    }
    const qint64 duration = now - m_start;
    const QJsonObject stop{{"atMs", m_clock}, {"stampMs", m_stop.stampMs},
        {"operatorAbort", m_operatorAbort}, {"port", m_stop.port}, {"exclusive", m_stop.exclusive},
        {"bypass", m_stop.bypass}, {"feedbackSafe", m_stop.feedbackSafe},
        {"thermalSafe", m_stop.thermalSafe}, {"control", m_stop.control}, {"watchdog", m_stop.watchdog},
        {"upperBoundW", m_stop.upperBoundW}, {"forwardW", m_stop.forwardW},
        {"reflectedW", m_stop.reflectedW}, {"swr", m_stop.swr}};
    m_end = m_clock = now;
    m_used += std::min<qint64>(duration, 60001);
    const bool within = duration <= m_limits.durationMs && m_used <= 60000;
    m_events.append(QJsonObject{{"event", within ? "ceased" : "overrun"}, {"atMs", now},
        {"stop", stop}, {"durationMs", duration}, {"usedMs", m_used}, {"peakW", m_peak},
        {"lastForwardW", m_last.forwardW}, {"lastReflectedW", m_last.reflectedW},
        {"lastSwr", m_last.swr}, {"observedJ", m_energy}});
    m_unresolved = !within;
    m_state = within ? State::Cooling : State::Unknown;
    return persist() && within;
}
}
