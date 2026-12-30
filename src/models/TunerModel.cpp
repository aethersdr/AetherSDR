#include "TunerModel.h"
#include "core/TgxlConnection.h"
#include "core/LogManager.h"

#include <QDebug>
#include <cmath>
#include <optional>

namespace AetherSDR {

TunerModel::TunerModel(QObject* parent)
    : QObject(parent)
{
}

// ── Status parsing ──────────────────────────────────────────────────────────

void TunerModel::resetModeSource()
{
    ++m_modeSourceGeneration;
    m_reportedOperate.reset();
    m_reportedBypass.reset();
}

void TunerModel::setHandle(const QString& handle)
{
    if (m_handle == handle) return;
    bool wasPres = isPresent();
    resetModeSource();
    // The variant described the tuner this handle named. A radio that only went
    // away leaves that same tuner on a live direct link.
    if (!m_handle.isEmpty() && !(handle.isEmpty() && hasDirectConnection())) {
        m_oneByThree = false;
    }
    m_handle = handle;
    bool nowPres = isPresent();
    if (!nowPres) {
        m_modeReported = false;
    }
    qCDebug(lcTuner) << "TunerModel: handle set to" << m_handle;
    // An empty handle means the relayed side lost the tuner; a tune reported before
    // that would stay latched and let abortTune() start a tune on an idle tuner, so
    // clear it. Not while a direct connection is up: it still watches the tune and
    // reports the end itself (clearing would flip the key to TUNE mid-tune).
    if (m_handle.isEmpty() && !hasDirectConnection()) {
        clearTuning();
    }
    if (wasPres != nowPres)
        emit presenceChanged(nowPres);
    emit stateChanged();
}

// Only a device removal reported by the connected radio is a relay loss.
// Radio teardown clears the same handle without signalling a device fault.
void TunerModel::removeRadioRelay()
{
    if (m_handle.isEmpty()) {
        return;
    }
    setHandle({});
    if (!hasDirectConnection()) {
        emit relayConnectionLost();
    }
}

void TunerModel::applyChanges(const TunerDelta& d)
{
    // Apply only the present fields, change-gated — faithful to the prior
    // applyStatus (which iterated the wire kv-set). The SmartSDR key names and
    // "1"/toInt parsing now live in FlexStatusIngress::decodeTunerStatus; informational
    // fields (nickname/version/dhcp/netmask/gateway) are dropped there.
    // Edge-signal emit order matches the old QMap key-sorted iteration:
    // antennaAChanged (key "antA") precedes tuningChanged (key "tuning").
    // pttChanged is new, so it has no legacy position to preserve; it is
    // emitted where its keys sort ("pttA"/"pttB", between the two) to keep
    // that one rule describing the whole function rather than most of it.
    const bool wasPresent = isPresent();
    bool changed = false;
    std::optional<int> pendingAntennaA;
    std::optional<bool> pendingTuning;
    bool pttMoved = false;

    if ((d.handle && m_handle != *d.handle)
        || (d.serialNum && !m_serialNum.isEmpty() && m_serialNum != *d.serialNum)) {
        resetModeSource();
        // Naming a tuner that had no handle yet does not replace it.
        if (m_oneByThree && !d.oneByThree && !m_handle.isEmpty()) {
            m_oneByThree = false;   // it described the previous tuner
            changed = true;
        }
    }
    if (d.operate) {
        m_reportedOperate = *d.operate;
    }
    if (d.bypass) {
        m_reportedBypass = *d.bypass;
    }
    if (d.handle && m_handle != *d.handle)           { m_handle = *d.handle;       changed = true; }
    if (d.serialNum && m_serialNum != *d.serialNum) { m_serialNum = *d.serialNum; changed = true; }
    if (d.model && m_model != *d.model)             { m_model = *d.model;         changed = true; }
    if (d.operate && m_operate != *d.operate)       { m_operate = *d.operate;     changed = true; }
    if (d.bypass && m_bypass != *d.bypass)          { m_bypass = *d.bypass;       changed = true; }
    if (d.antennaA && m_antennaA != *d.antennaA) {
        m_antennaA = *d.antennaA;
        changed = true;
        pendingAntennaA = m_antennaA;
    }
    if (d.tuning && m_tuning != *d.tuning) {
        m_tuning = *d.tuning;
        changed = true;
        pendingTuning = m_tuning;
    }
    if (d.relayC1 && m_relayC1 != *d.relayC1) { m_relayC1 = *d.relayC1; changed = true; }
    if (d.relayC2 && m_relayC2 != *d.relayC2) { m_relayC2 = *d.relayC2; changed = true; }
    if (d.relayL && m_relayL != *d.relayL)    { m_relayL = *d.relayL;   changed = true; }
    if (d.oneByThree && m_oneByThree != *d.oneByThree) { m_oneByThree = *d.oneByThree; changed = true; }
    if (d.ip && m_tgxlIp != *d.ip)                     { m_tgxlIp = *d.ip;              changed = true; }
    if (d.portAAnt && m_portAAnt != *d.portAAnt) { m_portAAnt = *d.portAAnt; changed = true; }
    if (d.portBAnt && m_portBAnt != *d.portBAnt) { m_portBAnt = *d.portBAnt; changed = true; }
    if (d.pttA && m_pttA != *d.pttA) { m_pttA = *d.pttA; changed = true; pttMoved = true; }
    if (d.pttB && m_pttB != *d.pttB) { m_pttB = *d.pttB; changed = true; pttMoved = true; }

    const bool nowPresent = isPresent();
    const bool reported = nowPresent && (m_modeReported || d.operate || d.bypass);
    if (reported != m_modeReported) {
        m_modeReported = reported;
        changed = true;
    }
    if (wasPresent != nowPresent) {
        emit presenceChanged(nowPresent);
    }
    if (pendingAntennaA) {
        emit antennaAChanged(*pendingAntennaA);  // "antA" sorts before "tuning"
    }
    if (pttMoved) {
        emit pttChanged(m_pttA, m_pttB);
    }
    if (pendingTuning) {
        emit tuningChanged(*pendingTuning);
    }
    if (changed) {
        emit stateChanged();
    }
}

// ── Commands ─────────────────────────────────────────────────────────────────

void TunerModel::applyDirectState(const QMap<QString, QString>& kvs)
{
    const auto readInt = [&kvs](const QString& key, int maximum) -> std::optional<int> {
        const auto it = kvs.constFind(key);
        if (it == kvs.cend()) {
            return std::nullopt;
        }
        bool ok = false;
        const int value = it->toInt(&ok);
        if (!ok || value < 0 || value > maximum) {
            qCWarning(lcTuner) << "TunerModel: invalid direct TGXL field" << key << *it;
            return std::nullopt;
        }
        return value;
    };

    // The relay owns mode commands when present and updates these fields
    // optimistically. A direct poll may have been answered before a relayed
    // command reaches the tuner, so only direct-only tuners take mode readback
    // from this connection.
    TunerDelta delta;
    if (m_handle.isEmpty()) {
        if (const auto state = readInt(QStringLiteral("state"), 1)) {
            delta.operate = *state == 1;
        }
        if (const auto bypass = readInt(QStringLiteral("bypass"), 1)) {
            delta.bypass = *bypass == 1;
        }
    }
    // Unknown tuning disarms abortTune(): autotune on an idle device starts TX.
    if (const auto it = kvs.constFind(QStringLiteral("tuning")); it != kvs.cend()) {
        if (*it != QLatin1String("0") && *it != QLatin1String("1")) {
            qCWarning(lcTuner) << "TunerModel: invalid direct TGXL field" << it.key() << *it;
        }
        delta.tuning = *it == QLatin1String("1");
    }
    delta.relayC1 = readInt(QStringLiteral("relayC1"), 255);
    delta.relayL = readInt(QStringLiteral("relayL"), 255);
    delta.relayC2 = readInt(QStringLiteral("relayC2"), 255);
    // On an SO2R tuner antA is the Antenna Genius antenna, not the ANT 1-3 switch.
    if (hasAntennaSwitch()) {
        delta.antennaA = readInt(QStringLiteral("antA"), 2);
    }
    applyChanges(delta);
}

void TunerModel::clearAntennaIfNoSwitch()
{
    if (m_directConn && m_directConn->isThreeWay() == false && m_antennaA != -1) {
        m_antennaA = -1;
        emit antennaAChanged(m_antennaA);
    }
}

void TunerModel::clearTuning()
{
    if (!m_tuning) return;
    m_tuning = false;
    emit tuningChanged(false);
    emit stateChanged();
}

// A command that repeats the reported mode keeps the report: the tuner may not
// send a field that did not change.
void TunerModel::setOperate(bool on)
{
    if (m_handle.isEmpty() && hasDirectConnection()) {
        if (m_reportedOperate != on) {
            m_reportedOperate.reset();
        }
        m_directConn->sendCommand(QStringLiteral("operate set=%1").arg(on ? 1 : 0));
        return; // the tuner reports the resulting state in its status
    }
    if (m_handle.isEmpty()) {
        qCDebug(lcTuner) << "TunerModel::setOperate: no handle yet, ignoring";
        // Defensive against a connection-presence/readiness transition racing
        // a command; normally disconnect clears presence with readiness.
        if (m_directPresence) {
            emit relayedCommandRefused(QStringLiteral("operate"));
        }
        return;
    }
    // Neutral intent → Flex "tgxl set handle=<h> mode=" wire (via RadioModel).
    if (m_reportedOperate != on) {
        m_reportedOperate.reset();
    }
    emit operateRequested(on);
    // Optimistic update: reflect the commanded state immediately so the
    // button label stays in sync even before the radio echoes back.
    if (m_operate != on) { m_operate = on; emit stateChanged(); }
}

void TunerModel::setBypass(bool on)
{
    if (m_handle.isEmpty() && hasDirectConnection()) {
        if (m_reportedBypass != on) {
            m_reportedBypass.reset();
        }
        m_directConn->sendCommand(QStringLiteral("bypass set=%1").arg(on ? 1 : 0));
        return;
    }
    if (m_handle.isEmpty()) {
        qCDebug(lcTuner) << "TunerModel::setBypass: no handle yet, ignoring";
        // Defensive against a connection-presence/readiness transition racing
        // a command; normally disconnect clears presence with readiness.
        if (m_directPresence) {
            emit relayedCommandRefused(QStringLiteral("bypass"));
        }
        return;
    }
    // Neutral intent → Flex "tgxl set handle=<h> bypass=" wire (via RadioModel).
    if (m_reportedBypass != on) {
        m_reportedBypass.reset();
    }
    emit bypassRequested(on);
    // Optimistic update: reflect the commanded state immediately so the
    // button label stays in sync even before the radio echoes back.
    if (m_bypass != on) { m_bypass = on; emit stateChanged(); }
}

void TunerModel::setOperateAndBypass(bool operate, bool bypass, bool operateFirst)
{
    if (!hasDirectConnection() && m_handle.isEmpty()) {
        qCDebug(lcTuner) << "TunerModel::setOperateAndBypass: no handle yet, ignoring";
        // One press, one refusal: the two setters below would each refuse.
        if (m_directPresence) {
            emit relayedCommandRefused(operateFirst ? QStringLiteral("operate")
                                                    : QStringLiteral("bypass"));
        }
        return;
    }
    if (operateFirst) {
        setOperate(operate);
        setBypass(bypass);
    } else {
        setBypass(bypass);
        setOperate(operate);
    }
}

void TunerModel::autoTune()
{
    // Prefer the direct port-9010 channel when available: bypasses the radio's
    // `tgxl autotune` command path, which broke for some users in firmware 4.2.
    // The TGXL drives radio PTT via its hardware interlock cable, so we don't
    // need to key the radio from the client.
    const bool direct = m_directConn && m_directConn->isConnected();
    if (!direct && m_handle.isEmpty()) {
        qCDebug(lcTuner) << "TunerModel::autoTune: no direct conn and no handle, ignoring";
        return;
    }
    // Either route keys the radio, so a start is a key-on of this client. While
    // tuning the same verb aborts, and an abort is never refused.
    if (m_autotuneAdmission && !m_tuning) {
        if (const QString refusal = m_autotuneAdmission().trimmed(); !refusal.isEmpty()) {
            emit autotuneRefused(refusal);
            return;
        }
    }
    if (direct) {
        qCDebug(lcTuner) << "TunerModel::autoTune: using direct TGXL path";
        emit directAutotuneStarted();
        m_directConn->requestAutotune();
        return;
    }
    // Neutral intent → Flex "tgxl autotune handle=<h>" wire. RadioModel applies
    // the TX interlock gate before dispatching (was a commandReady string-sniff).
    emit autotuneRequested();
}

void TunerModel::abortTune()
{
    if (!m_tuning) return;

    // `autotune` is a toggle: idle it starts a cycle; with tuning=1 it aborts, and
    // the tuner acks with a bare R<seq>|0| instead of a state push (captured from
    // 4O3A TunerGeniusDesk; FlexLib does not document it). The m_tuning guard above
    // is what makes this an abort and never a start. The tuner stays in OPERATE
    // across an abort, so nothing needs restoring.
    qCDebug(lcTuner) << "TunerModel::abortTune: re-sending autotune to abort";
    if (m_directConn && m_directConn->isConnected()) {
        m_directConn->requestAutotune();
        return;
    }
    if (m_handle.isEmpty()) {
        qCDebug(lcTuner) << "TunerModel::abortTune: no direct conn and no handle, ignoring";
        return;
    }
    // Relayed path: the radio passes `tgxl autotune` to the same firmware,
    // which has no separate notion of start-vs-abort to lose in translation.
    emit autotuneRequested();
}

bool TunerModel::hasAntennaSwitch() const
{
    if (hasDirectConnection()) {
        return m_directConn->isThreeWay().value_or(m_oneByThree);
    }
    // Relay-only identification is informational; antenna commands require a direct link.
    return m_oneByThree;
}

void TunerModel::setAntennaA(int ant)
{
    if (!m_directConn || !m_directConn->isConnected()) {
        qCDebug(lcTuner) << "TunerModel::setAntennaA: no direct connection";
        return;
    }
    if (!hasAntennaSwitch()) {
        qCDebug(lcTuner) << "TunerModel::setAntennaA: no confirmed 3-way switch";
        return;
    }
    if (ant < 1 || ant > 3) return;
    qCDebug(lcTuner) << "TunerModel: activate ant=" << ant;
    m_directConn->sendCommand(QString("activate ant=%1").arg(ant));
}

// ── Direct TGXL connection (port 9010) ──────────────────────────────────────

void TunerModel::applyDirectMeters(const QMap<QString, QString>& kvs)
{
    bool meters = false;
    if (kvs.contains("fwd")) {
        const float dBm = kvs.value("fwd").toFloat();
        m_fwdPower = std::pow(10.0f, dBm / 10.0f) / 1000.0f;
        meters = true;
    }
    if (kvs.contains("peak")) {
        const float dBm = kvs.value("peak").toFloat();
        m_fwdPeak = std::pow(10.0f, dBm / 10.0f) / 1000.0f;
        meters = true;
    }
    if (kvs.contains("max")) {
        // Firmware 1.2.17 reported 0.00 fresh and 62.43 after TX (about
        // 1,750 W). That observation does not establish MAX's display meaning.
        bool ok = false;
        const float dBm = kvs.value("max").toFloat(&ok);
        const float watts = std::pow(10.0f, dBm / 10.0f) / 1000.0f;
        if (!ok || !std::isfinite(dBm) || !std::isfinite(watts)) {
            qCWarning(lcTuner) << "TunerModel: invalid direct TGXL max field" << kvs.value("max");
        } else {
            m_maxPower = dBm > 0.0f ? watts : 0.0f;
            meters = true;
        }
    }
    if (kvs.contains("swr")) {
        bool ok = false;
        const float rl = kvs.value("swr").toFloat(&ok);
        if (!ok || !std::isfinite(rl)) {
            qCWarning(lcTuner) << "TunerModel: invalid direct TGXL swr field" << kvs.value("swr");
        } else {
            const float rho = std::pow(10.0f, rl / 20.0f);
            m_swr = rl <= -60.0f ? 1.0f
                : (rho < 0.999f) ? (1.0f + rho) / (1.0f - rho) : 99.9f;
            meters = true;
        }
    }
    if (meters) {
        emit metersChanged(m_fwdPower, m_swr, m_fwdPeak, m_maxPower);
    }
}

void TunerModel::setDirectConnection(TgxlConnection* conn)
{
    if (m_directConn == conn) return;
    if (m_directConn) {
        disconnect(m_directConn, nullptr, this, nullptr);
        emit antennaNamesChanged(QString(), QString(), QString());
        if (m_handle.isEmpty()) {
            m_oneByThree = false;   // kept only for the link being detached
        }
        if (m_directConn->isConnected() && m_antennaA != -1) {
            m_antennaA = -1;
            emit antennaAChanged(m_antennaA);
        }
    }
    if (m_handle.isEmpty()) {
        resetModeSource();
    }
    m_directConn = conn;
    if (m_directConn) {
        connect(m_directConn, &TgxlConnection::connected, this, [this]() {
            qCDebug(lcTuner) << "TunerModel: direct TGXL connection established";
            bool wasPres = isPresent();
            if (m_handle.isEmpty()) {
                resetModeSource();
            }
            m_directPresence = true;
            if (!wasPres)
                emit presenceChanged(true);
            emit directConnectionChanged(true);
        });
        connect(m_directConn, &TgxlConnection::disconnected, this, [this]() {
            qCDebug(lcTuner) << "TunerModel: direct TGXL connection lost";
            m_maxPower = 0.0f;
            if (m_handle.isEmpty()) {
                resetModeSource();
                m_oneByThree = false;   // no relay left to vouch for the next tuner
            }
            m_directPresence = false;
            if (m_antennaA != -1) {
                m_antennaA = -1;
                emit antennaAChanged(m_antennaA);
            }
            if (!isPresent()) {
                m_modeReported = false;
                emit presenceChanged(false);
            }
            emit directConnectionChanged(false);
        });
        connect(m_directConn, &TgxlConnection::connectionLost, this, &TunerModel::directConnectionLost);
        // Alerts are pushed to every client, so this arrives whether or not
        // it was this client that asked for the tune. Emit alertReceived for
        // every non-empty frame so rapid identical completions are not dropped.
        connect(m_directConn, &TgxlConnection::alertChanged, this,
                [this](const QString& text) {
            if (m_alert != text) {
                m_alert = text;
                emit alertChanged(m_alert);
            }
            if (!text.isEmpty()) {
                emit alertReceived(text);
            }
        });
        connect(m_directConn, &TgxlConnection::antennaNamesChanged,
                this, &TunerModel::antennaNamesChanged);
        connect(m_directConn, &TgxlConnection::variantChanged, this, [this](bool) {
            clearAntennaIfNoSwitch();
            emit stateChanged();
        });
        // Clear a stale alert on disconnect — it describes a tuner we can no
        // longer see, and the tuner's own clear can never reach us now.
        connect(m_directConn, &TgxlConnection::disconnected, this, [this]() {
            if (!m_alert.isEmpty()) {
                m_alert.clear();
                emit alertChanged(m_alert);
            }
            // And the tune: a latched `tuning` is not merely stale display,
            // it is what unlocks abortTune() — which on this transport sends
            // `autotune`, and `autotune` on an idle tuner starts one.
            clearTuning();
            // Same for the port readings: without the direct connection they
            // stop being refreshed, and a frozen frequency is worse than
            // falling back to what the radio can still tell us.
            if (m_havePortInfo) {
                m_havePortInfo = false;
                m_portA = {};
                m_portB = {};
                m_activePort = 1;
                emit portsChanged();
            }
        });

        // State fields are shared with the status poll below.
        connect(m_directConn, &TgxlConnection::stateUpdated, this,
                [this](const QMap<QString, QString>& kvs) {
            applyDirectState(kvs);
            applyDirectMeters(kvs);
        });
        // Also parse state + meters + the per-port block from status
        // poll responses. The port fields appear only in `status`, never in
        // the `state` push, so this is their one arrival point.
        connect(m_directConn, &TgxlConnection::statusUpdated, this,
                [this](const QMap<QString, QString>& kvs) {
            applyDirectState(kvs);
            if (kvs.contains(QStringLiteral("modeA"))
                || kvs.contains(QStringLiteral("modeB"))
                || kvs.contains(QStringLiteral("freqA"))
                || kvs.contains(QStringLiteral("freqB"))) {
                auto readPort = [&kvs](QChar side) {
                    TunerPortInfo p;
                    bool modeOk = false;
                    const int mode = kvs.value(QStringLiteral("mode%1").arg(side)).toInt(&modeOk);
                    p.mode = (modeOk && mode >= 0) ? mode : 0;
                    p.source = kvs.value(QStringLiteral("flex%1").arg(side));
                    bool freqOk = false;
                    const double freqKhz = kvs.value(QStringLiteral("freq%1").arg(side)).toDouble(&freqOk);
                    p.freqKhz = (freqOk && std::isfinite(freqKhz) && freqKhz > 0.0) ? freqKhz : 0.0;
                    // modeX==1 is Flex LAN integration. Non-Flex band sources
                    // (e.g. CAT/CI-V) report a different modeX while still
                    // supplying a live freqX in kHz.
                    p.live = (p.mode == 1) || p.freqKhz > 0.0;
                    p.ptt = kvs.value(QStringLiteral("ptt%1").arg(side)) == QLatin1String("1");
                    p.bypassed = kvs.value(QStringLiteral("bypass%1").arg(side)) == QLatin1String("1");
                    return p;
                };
                const TunerPortInfo a = readPort(QLatin1Char('A'));
                const TunerPortInfo b = readPort(QLatin1Char('B'));
                int activePort = m_activePort;
                if (const auto it = kvs.constFind(QStringLiteral("active")); it != kvs.cend()) {
                    bool ok = false;
                    const int parsed = it->toInt(&ok);
                    if (ok && (parsed == 1 || parsed == 2)) {
                        activePort = parsed;
                    }
                }
                const bool first = !m_havePortInfo;
                if (first || a != m_portA || b != m_portB || activePort != m_activePort) {
                    m_portA = a;
                    m_portB = b;
                    m_activePort = activePort;
                    m_havePortInfo = true;
                    qCDebug(lcTuner) << "TunerModel: direct ports"
                                     << "active=" << m_activePort
                                     << "A(mode=" << a.mode
                                     << "band=" << kvs.value(QStringLiteral("bandA"))
                                     << "freqKhz=" << a.freqKhz
                                     << "byp=" << a.bypassed
                                     << "flex=" << (a.source.trimmed().isEmpty() ? "empty" : "set")
                                     << "ptt=" << a.ptt << ")"
                                     << "B(mode=" << b.mode
                                     << "band=" << kvs.value(QStringLiteral("bandB"))
                                     << "freqKhz=" << b.freqKhz
                                     << "byp=" << b.bypassed
                                     << "flex=" << (b.source.trimmed().isEmpty() ? "empty" : "set")
                                     << "ptt=" << b.ptt << ")";
                    emit portsChanged();
                }
                // The direct status carries keying for both ports too, so the
                // lamps track without waiting on the radio to relay it.
                if (m_pttA != a.ptt || m_pttB != b.ptt) {
                    m_pttA = a.ptt;
                    m_pttB = b.ptt;
                    emit pttChanged(m_pttA, m_pttB);
                    emit stateChanged();
                }
            }
            applyDirectMeters(kvs);
        });
    }
    if (m_directConn && m_directConn->isConnected()) {
        // An already-handshaken replacement sent its names before we subscribed.
        m_directConn->sendCommand(QStringLiteral("antenna read"));
        clearAntennaIfNoSwitch();
    }
    emit stateChanged();
}

bool TunerModel::hasDirectConnection() const
{
    return m_directConn && m_directConn->isConnected();
}

void TunerModel::adjustRelay(int relay, int direction)
{
    if (!m_directConn || !m_directConn->isConnected()) {
        qCDebug(lcTuner) << "TunerModel::adjustRelay: no direct connection";
        return;
    }
    m_directConn->adjustRelay(relay, direction);
}

} // namespace AetherSDR
