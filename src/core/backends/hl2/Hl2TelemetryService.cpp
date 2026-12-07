#include "core/backends/hl2/Hl2TelemetryService.h"

#include "core/backends/hl2/Hl2TelemetryPoller.h"
#include "core/backends/hl2/Hl2TelemetrySource.h"

#include <QTimer>

namespace AetherSDR::hl2 {

namespace {
constexpr qint64 kDemandWindowMs = 5000;
constexpr int kStateIntervalMs = 1000;

[[maybe_unused]] const bool kRegisteredWithOfflineHealthRegistry = [] {
    OfflineHealthRegistry::declare(
        QStringLiteral("hl2"),
        [](QObject* parent) -> std::unique_ptr<IOfflineHealthSource> {
            return std::make_unique<Hl2TelemetryService>(parent);
        });
    return true;
}();
}

struct Hl2TelemetryService::Impl {
    Hl2TelemetryPoller* poller = nullptr;
    QHostAddress target;
    Hl2LinkState state = Hl2LinkState::NotConnected;
    std::optional<DiscoveryReply> reply;
    QElapsedTimer at;
    int unanswered = 0;
    QElapsedTimer demand;
    int linkStateUpdates = 0;
};

void Hl2TelemetryServiceTestAccess::placeReply(Hl2TelemetryService& svc,
                                               const DiscoveryReply& r)
{
    svc.d->reply = r;
    svc.d->at.start();
}

Hl2TelemetryService::Hl2TelemetryService(QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Impl>())
{
    d->poller = new Hl2TelemetryPoller(this);

    connect(d->poller, &Hl2TelemetryPoller::readingReceived, this,
            [this](const DiscoveryReply& r, qint64 ) {
                d->reply = r;
                d->unanswered = 0;
                d->at.restart();
            });
    connect(d->poller, &Hl2TelemetryPoller::pollUnanswered, this,
            [this](int consecutive) { d->unanswered = consecutive; });

    auto* tick = new QTimer(this);
    tick->setInterval(kStateIntervalMs);
    connect(tick, &QTimer::timeout, this, [this] {
        const bool wanted = d->demand.isValid() && d->demand.elapsed() < kDemandWindowMs;
        d->poller->setSurfaceVisible(wanted);
        d->poller->setLinkState(d->state);
    });
    tick->start();
}

Hl2TelemetryService::~Hl2TelemetryService() = default;

void Hl2TelemetryService::setTarget(const QHostAddress& addr)
{
    if (d->target != addr) {
        d->target = addr;
        d->reply.reset();
        d->at.invalidate();
        d->unanswered = 0;
    }
    d->poller->setTarget(addr);
}

void Hl2TelemetryService::setAllowBroadcastFallback(bool allow)
{
    d->poller->setAllowBroadcastFallback(allow);
}

int Hl2TelemetryService::linkStateUpdateCount() const noexcept
{
    return d->linkStateUpdates;
}

void Hl2TelemetryService::setLinkState(Hl2LinkState state)
{
    ++d->linkStateUpdates;
    const bool leftOurOwnSession =
        (d->state == Hl2LinkState::Streaming
         || d->state == Hl2LinkState::StreamStalled)
        && state != Hl2LinkState::Streaming
        && state != Hl2LinkState::StreamStalled;
    if (leftOurOwnSession) {
        d->reply.reset();
        d->at.invalidate();
    }
    d->state = state;
    d->poller->setLinkState(state);
}

void Hl2TelemetryService::noteDemand()
{
    d->demand.restart();
    d->poller->setSurfaceVisible(true);
    d->poller->setLinkState(d->state);
}

std::optional<DiscoveryReply> Hl2TelemetryService::lastReply() const
{
    return d->reply;
}

bool Hl2TelemetryService::hasOfflineTarget() const
{
    return !d->target.isNull();
}

IRadioBackend::HealthSnapshot Hl2TelemetryService::healthRows() const
{
    IRadioBackend::HealthSnapshot h;
    QString pendingSection = QStringLiteral("Telemetry source");
    auto put = [&h, &pendingSection](const char* key, const QString& label,
                                     const QVariant& v) {
        const QString k = QString::fromLatin1(key);
        h.order.push_back(k);
        h.labels.insert(k, label);
        if (!pendingSection.isEmpty()) {
            h.sections.insert(k, pendingSection);
            pendingSection.clear();
        }
        if (v.isValid())
            h.values.insert(k, v);
    };

    const bool polling = d->poller->currentIntervalMs() > 0;

    put("telemetrySource", QStringLiteral("Source"),
        hl2TelemetrySource(false, false,
                           d->reply.has_value()));

    put("telemetryAgeMs", QStringLiteral("Stream-free reading age (ms)"),
        (d->reply && d->at.isValid())
            ? QVariant(static_cast<qlonglong>(d->at.elapsed())) : QVariant());

    put("telemetryUnanswered", QStringLiteral("Unanswered polls"),
        polling ? QVariant(d->unanswered) : QVariant());

    put("telemetryPollMs", QStringLiteral("Poll interval (ms), 0 = not polling"),
        d->poller->currentIntervalMs());

    auto reading = [&](const char* key, const QString& label, auto opt) {
        put(key, label, opt ? QVariant(*opt) : QVariant());
    };
    if (d->reply) {
        pendingSection = QStringLiteral("Stream-free readings");
        const DiscoveryReply& r = *d->reply;
        reading("temperatureRaw",  QStringLiteral("Temperature (raw counts)"), r.temperatureRaw);
        put("temperatureC", QStringLiteral("PA temperature (°C)"),
            r.temperatureRaw ? QVariant(hl2TemperatureCelsius(*r.temperatureRaw))
                             : QVariant());
        reading("forwardPowerRaw", QStringLiteral("Forward (raw counts)"),     r.forwardPowerRaw);
        reading("reversePowerRaw", QStringLiteral("Reverse (raw counts)"),     r.reversePowerRaw);
        put("paCurrentA", QStringLiteral("PA current (A)"),
            r.biasCurrentRaw ? QVariant(hl2PaCurrentAmps(*r.biasCurrentRaw))
                             : QVariant());
        reading("biasCurrentRaw",  QStringLiteral("PA bias (raw counts)"),     r.biasCurrentRaw);
        reading("txFifoFillMsbs",  QStringLiteral("TX FIFO fill (0-127, coarse)"),
                r.txFifoFillMsbs);
        reading("txFifoRecovery",  QStringLiteral("TX pacing fault (under OR overrun)"),
                r.txFifoRecovery);
        reading("ptt",             QStringLiteral("PTT (radio)"),              r.ptt);
        const bool streamIsOurs = d->state == Hl2LinkState::Streaming
                               || d->state == Hl2LinkState::StreamStalled;
        put("radioInUse", QStringLiteral("In use by another client"),
            streamIsOurs ? QVariant() : QVariant(r.streaming));
        reading("pttHangTimeMs", QStringLiteral("PTT hang time (ms), 31 = auto-unkey DISABLED"),
                r.pttHangTimeMs);
    }

    return h;
}

}
