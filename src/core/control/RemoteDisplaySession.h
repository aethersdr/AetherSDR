#pragma once

#include "ControlSession.h"
#include "RemoteDisplayCodec.h"

#include <QElapsedTimer>
#include <QTimer>
#include <array>
#include <functional>
#include <memory>

namespace AetherSDR { class RadioModel; }

namespace AetherSDR::control {

// One model-thread tap per observed pan, shared by viewers. No backlog.
// Each slot records the child's lifetime at ingress, including queued rows.
struct DisplayFeed final : QObject {
    Q_OBJECT
public:
    struct Slot {
        RemoteDisplayFrame frame;
        std::function<bool()> current;
        QHash<int, QVector<float>> projections;
        QString error;
        qint64 observedNs = 0;
    };
    std::array<Slot, 2> planes;
    std::function<bool()> current;
    std::function<quint64()> geometry;
    void offer(RemoteDisplayFrame next, std::function<bool()> valid);
signals:
    void available();
};
using DisplayProvider = std::function<std::shared_ptr<DisplayFeed>(const QString&)>;
DisplayProvider modelDisplayProvider(RadioModel* model);

class RemoteDisplaySession final : public QObject {
public:
    struct Transport {
        std::function<qint64()> backlog;
        std::function<bool(const QByteArray&)> write;
        std::function<bool(const QJsonObject&)> notify;
        std::function<qint64()> clockNs;
    };
    RemoteDisplaySession(ControlSession& session, DisplayProvider provider, Transport transport);
    void flush();
    ~RemoteDisplaySession() override;
private:
    struct Plane {
        quint64 consumed = 0;
        quint64 sent = 0;
        quint64 skipped = 0;
        qint64 due = 0;
        qint64 notified = -1000;
        QString status;
        QString desired;
    };
    struct Binding {
        quint32 alias = 0;
        QString subscription;
        ResourceAddress address;
        std::shared_ptr<DisplayFeed> feed;
        RemoteView view;
        std::array<Plane, 2> planes;
        SpectrumFrameTap tap;
        QMetaObject::Connection notification;
        ~Binding() { QObject::disconnect(notification); }
    };
    QJsonObject handle(const ProtocolRequest& request);
    void state(Binding& binding, int index, const QString& name);
    bool deliver(Binding& binding, int index, const ResourceSnapshot& resource);
    ControlSession& m_session;
    qint64 nowNs() const { return m_transport.clockNs ? m_transport.clockNs() : m_clock.nsecsElapsed(); }
    DisplayProvider m_provider;
    Transport m_transport;
    DisplayCredit m_credit;
    QElapsedTimer m_clock;
    QTimer m_timer;
    quint32 m_lastAlias = 0;
    QList<std::shared_ptr<Binding>> m_bindings;
    int m_cursor = 0;
    bool m_flushing = false;
    bool m_queued = false;
};

} // namespace AetherSDR::control
