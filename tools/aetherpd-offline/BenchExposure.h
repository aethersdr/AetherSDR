#pragma once

#include <QJsonArray>
#include <QLockFile>
#include <QString>
#include <QtGlobal>

namespace AetherSDR {
// Offline model only. The caller supplies monotonic milliseconds. No PTT,
// routing or control endpoint is reachable from this class.
class BenchExposure final {
public:
    enum class State { Unknown, Ready, Monitoring, StopRequested, Cooling };
    struct Limits {
        int durationMs{}, reserveMs{}, timeoutMs{}, maxAgeMs{};
        double frequencyHz{}, forwardW{}, reflectedW{}, swr{};
    };
    struct Observation {
        qint64 stampMs{};
        int port{};
        double upperBoundW{}, forwardW{}, reflectedW{}, swr{};
        bool exclusive{}, bypass{}, feedbackSafe{}, thermalSafe{}, control{}, watchdog{};
    };
    explicit BenchExposure(const QString& path, qint64 now);
    bool confirmRecoveryStop(qint64 now, bool rfAbsent);
    // `evidence`: what says the load is cold, kept in the journal.
    bool confirmCold(qint64 now, const QString& evidence, bool rfAbsent);
    bool begin(qint64 now, const Limits& limits, const Observation& proof, bool operatorIntent);
    State poll(qint64 now, const Observation& proof, bool abort);
    bool ceased(qint64 now, bool confirmed);
    State state() const { return m_state; }
    qint64 remainingMs(qint64 now) const;
    qint64 exposureMs() const { return m_used; }

private:
    bool valid(qint64 now, const Observation& proof) const;
    bool persist();
    QString m_path;
    QLockFile m_lock;
    QJsonArray m_events;
    bool m_unresolved{};
    State m_state{State::Unknown};
    Limits m_limits{};
    Observation m_last{}, m_stop{};
    bool m_operatorAbort{};
    qint64 m_used{}, m_start{}, m_clock{}, m_end{};
    double m_energy{}, m_peak{};
};
}
