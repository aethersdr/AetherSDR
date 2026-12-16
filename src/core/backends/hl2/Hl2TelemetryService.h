#pragma once

#include "core/backends/IRadioBackend.h"
#include "core/backends/OfflineHealthSource.h"
#include "core/backends/hl2/Hl2TelemetryCadence.h"
#include "core/backends/hl2/MetisProtocol.h"

#include <QElapsedTimer>
#include <QHostAddress>
#include <QObject>
#include <QString>

#include <memory>

namespace AetherSDR::hl2 {

class Hl2TelemetryPoller;

class Hl2TelemetryService : public QObject, public IOfflineHealthSource {
    Q_OBJECT

public:
    explicit Hl2TelemetryService(QObject* parent = nullptr);
    ~Hl2TelemetryService() override;

    void setTarget(const QHostAddress& addr);
    void setAllowBroadcastFallback(bool allow);

    void setLinkState(Hl2LinkState state);
    [[nodiscard]] int linkStateUpdateCount() const noexcept;

    void noteDemand();

    [[nodiscard]] IRadioBackend::HealthSnapshot healthRows() const;

    [[nodiscard]] std::optional<DiscoveryReply> lastReply() const;

    void setOfflineTarget(const QHostAddress& addr) override { setTarget(addr); }
    [[nodiscard]] bool hasOfflineTarget() const override;
    void noteOfflineDemand() override { noteDemand(); }
    [[nodiscard]] IRadioBackend::HealthSnapshot offlineHealthRows() const override
    {
        return healthRows();
    }

private:
    friend struct Hl2TelemetryServiceTestAccess;

    struct Impl;
    std::unique_ptr<Impl> d;
};

struct Hl2TelemetryServiceTestAccess {
    static void placeReply(Hl2TelemetryService& svc, const DiscoveryReply& r);
};

}
