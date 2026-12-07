#pragma once

#include "core/RadioDiscovery.h"

#include <QHash>
#include <QHostAddress>
#include <QList>
#include <QNetworkInterface>
#include <QObject>
#include <QSet>
#include <QString>

#include <array>
#include <cstdint>

class QTimer;
class QUdpSocket;

namespace AetherSDR::anan {

class AnanDiscoveryLog {
public:
    static constexpr int kSilentSweepsBeforeNotice = 3;

    void bindFailed(const QString& error);
    void bindSucceeded();
    void targetsListed(const QList<QHostAddress>& targets);
    void sendFailed(const QHostAddress& target, const QString& error);
    void sendSucceeded(const QHostAddress& target);
    void replyListed();
    void sweepClosed();
    void reset();

private:
    QSet<QString> m_sendFailures;
    QSet<QString> m_sentTargets;
    int m_silentSweeps = 0;
    bool m_answered = false;
    bool m_bindFailureReported = false;
    bool m_noSubnetReported = false;
};

class AnanDiscovery : public QObject {
    Q_OBJECT

public:
    explicit AnanDiscovery(QObject* parent = nullptr);
    ~AnanDiscovery() override;

    void start(int intervalMs = 5000);
    void stop();
    void sweepNow();

    [[nodiscard]] bool isRunning() const noexcept;

    [[nodiscard]] static QList<QHostAddress> broadcastTargets(
        const QList<QNetworkAddressEntry>& entries);

    static QString macToSerial(const std::array<std::uint8_t, 6>& mac);

    static QString effectiveNickname(const QString& family, const QString& serial,
                                     const QString& fallback);
    static void setNickname(const QString& family, const QString& serial,
                            const QString& name);

signals:
    void radioDiscovered(const RadioInfo& info);
    void radioUpdated(const RadioInfo& info);
    void radioLost(const QString& serial);

private slots:
    void onReadyRead();
    void onSweepTimer();

private:
    friend class AnanDiscoveryTestAccess;

    bool openSocket();

    static constexpr int kMissedSweepsBeforeLost = 3;

    struct Seen {
        RadioInfo info;
        int missedSweeps = 0;
    };

    QUdpSocket* m_socket = nullptr;
    QTimer* m_timer = nullptr;
    QHash<QString, Seen> m_seen;
    AnanDiscoveryLog m_log;
};

}
