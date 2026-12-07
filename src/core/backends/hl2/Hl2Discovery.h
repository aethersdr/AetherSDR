#pragma once

#include "core/RadioDiscovery.h"

#include <array>
#include <cstdint>

#include <QHash>
#include <QHostAddress>
#include <QList>
#include <QObject>
#include <QSet>
#include <QString>

class QTimer;
class QUdpSocket;

namespace AetherSDR::hl2 {

class DiscoveryNotices {
public:
    static constexpr int kSilentSweepsBeforeWarning = 3;

    void bindFailed(const QString& interfaceName, const QHostAddress& address,
                    const QString& error);
    void bindSucceeded(const QString& interfaceName, const QHostAddress& address);
    void endRefresh(int socketCount);
    void sendFailed(const QHostAddress& local, const QString& error);
    void sendSucceeded(const QHostAddress& local);
    void sweepClosed(bool answered);
    void reset();

private:
    QSet<QString> m_bindFailures;
    QSet<QString> m_sendFailures;
    QHash<QString, QString> m_interfaceOf;
    QSet<QString> m_sentInterfaces;
    int m_silentSweeps = 0;
    bool m_noSocketReported = false;
};

class Hl2Discovery : public QObject {
    Q_OBJECT

public:
    explicit Hl2Discovery(QObject* parent = nullptr);
    ~Hl2Discovery() override;

    void start(int intervalMs = 5000);
    void stop();
    void sweepNow();

    void setDirectedTargets(const QList<QHostAddress>& targets);
    [[nodiscard]] QList<QHostAddress> directedTargets() const { return m_directedTargets; }

    [[nodiscard]] bool isRunning() const noexcept;

    static QString macToSerial(const std::array<std::uint8_t, 6>& mac);

    static QString nicknameSettingsKey(const QString& serial);
    static QString effectiveNickname(const QString& family, const QString& serial,
                                     const QString& fallback);
    static void setNickname(const QString& family, const QString& serial,
                            const QString& name);
    static bool hasCustomNickname(const QString& family, const QString& serial);
    static bool nicknameLivesOnRadio(const RadioInfo& info);

signals:
    void radioDiscovered(const RadioInfo& info);
    void radioUpdated(const RadioInfo& info);
    void radioLost(const QString& serial);

private slots:
    void onReadyRead();
    void onSweepTimer();

private:
    void refreshSockets();

    static constexpr int kMissedSweepsBeforeLost = 3;

    struct Seen {
        RadioInfo info;
        int missedSweeps = 0;
    };

    QList<QUdpSocket*> m_sockets;
    QTimer* m_timer = nullptr;
    QHash<QString, Seen> m_seen;
    QList<QHostAddress> m_directedTargets;
    DiscoveryNotices m_notices;
    bool m_answered = false;
};

}
