#pragma once

#include "ControlSession.h"
#include "RemoteDisplayCodec.h"

#include <QElapsedTimer>
#include <QTimer>
#include <array>
#include <functional>
#include <memory>

class QWebSocket;
namespace AetherSDR { class RadioModel; }

namespace AetherSDR::control {

// One model-thread tap per observed pan, shared by viewers. No backlog.
// Each slot records the child's lifetime at ingress, including queued rows.
struct DisplayFeed final : QObject {
    struct Slot {
        RemoteDisplayFrame frame;
        std::function<bool()> current;
        QHash<int, QVector<float>> projections;
        QString error;
        void offer(RemoteDisplayFrame next, std::function<bool()> valid);
    };
    std::array<Slot, 2> planes;
    std::function<bool()> current;
    std::function<quint64()> geometry;
};
using DisplayProvider = std::function<std::shared_ptr<DisplayFeed>(const QString&)>;
DisplayProvider modelDisplayProvider(RadioModel* model);

class RemoteDisplaySession final : public QObject {
public:
    using Notify = std::function<bool(const QJsonObject&)>;
    RemoteDisplaySession(ControlSession& session, QWebSocket& socket,
                         DisplayProvider provider, Notify notify);
    ~RemoteDisplaySession() override;
private:
    struct Plane {
        quint64 consumed = 0;
        quint64 sent = 0;
        quint64 skipped = 0;
        qint64 due = 0;
        qint64 notified = -1000;
        QString status;
    };
    struct Binding {
        quint32 alias = 0;
        QString subscription;
        ResourceAddress address;
        std::shared_ptr<DisplayFeed> feed;
        RemoteView view;
        std::array<Plane, 2> planes;
        SpectrumFrameTap tap;
    };
    QJsonObject handle(const ProtocolRequest& request);
    void flush();
    void state(Binding& binding, int index, const QString& name);
    bool deliver(Binding& binding, int index, const ResourceSnapshot& resource);
    ControlSession& m_session;
    QWebSocket& m_socket;
    DisplayProvider m_provider;
    Notify m_notify;
    DisplayCredit m_credit;
    QElapsedTimer m_clock;
    QTimer m_timer;
    quint32 m_lastAlias = 0;
    QList<std::shared_ptr<Binding>> m_bindings;
    int m_cursor = 0;
    bool m_flushing = false;
};

} // namespace AetherSDR::control
