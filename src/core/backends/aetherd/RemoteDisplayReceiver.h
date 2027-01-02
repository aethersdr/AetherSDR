#pragma once

#include "core/ReceiveData.h"
#include "core/control/RemoteDisplayCodec.h"
#include <QElapsedTimer>
#include <QMap>
#include <QPointer>
#include <QTimer>
#include <array>
#include <memory>

namespace AetherSDR::aetherd {

class RemoteEngineBackend;

class RemoteDisplayReceiver final : public std::enable_shared_from_this<RemoteDisplayReceiver> {
public:
    explicit RemoteDisplayReceiver(RemoteEngineBackend& backend);
    ~RemoteDisplayReceiver();
    void welcome(const QJsonObject& result);
    void baseline(const QString& subscription);
    void reset();
    void reconcile();
    void response(const QString& method, const QJsonObject& params,
                  const QJsonObject& result, const QString& code);
    void event(const QJsonObject& message);
    void receive(const QByteArray& payload);
    QJsonObject summary() const;
    void configure(std::optional<control::RemoteView> view, const QString& pan, int delay);

private:
    struct Plane {
        quint64 source = 0;
        quint64 count = 0;
        quint64 gaps = 0;
        qint64 last = -1;
        qint64 longest = 0;
        qint64 staleAfter = 1000;
        qint64 first = -1;
        quint64 throttles = 0;
        quint32 input = 0;
        quint32 output = 0;
        QString state = QStringLiteral("waiting");
        std::shared_ptr<ReceiveDataEpoch> lease;
        std::shared_ptr<quint64> presented;
    };
    struct View {
        quint64 alias = 0;
        quint64 epoch = 0;
        quint64 scale = 0;
        quint64 minimumRevision = 0;
        quint64 sequence = 0;
        qint64 boundAt = 0;
        qint64 center = 0;
        qint64 span = 0;
        control::RemoteView options;
        std::array<Plane, 2> planes;
        bool pending = false;
        bool refused = false;
        bool retry = false;
        bool renew = false;
        QString error;
        void invalidate();
    };
    void tick();
    void request(const QString& method, const QJsonObject& params);
    void checkPause();
    RemoteEngineBackend& m_owner;
    QTimer m_timer;
    QElapsedTimer m_clock;
    QMap<QString, View> m_views;
    QString m_subscription;
    QString m_pan;
    std::optional<control::RemoteView> m_options;
    int m_delay = 0;
    bool m_enabled = false;
    quint64 m_received = 0;
    quint64 m_ack = 0;
    quint64 m_lastAlias = 0;
    qint64 m_lastTick = 0;
    qint64 m_lastAck = 0;
    qint64 m_progress = 0;
    qint64 m_bytes = 0;
    quint64 m_consumed = 0;
    quint64 m_discarded = 0;
    int m_uncreditedBytes = 0;
    int m_outstanding = 0;
};

} // namespace AetherSDR::aetherd
