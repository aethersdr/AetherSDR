#include "core/backends/flex/FlexWaveformProvider.h"

#include <QLoggingCategory>
#include <QPointer>
#include <QRegularExpression>
#include <QStringList>
#include <QTimer>
#include <QVector>

#include <memory>

namespace AetherSDR {

Q_LOGGING_CATEGORY(lcFlexWaveform, "aether.flex.waveform")

namespace {

// About 15 s: long enough for the radio to notice that a previous connection of
// ours is gone. How long that takes has not been measured.
constexpr int kCreateRetries = 10;
constexpr int kCreateRetryMs = 1500;

// The sink's answer when the command never left; trying again cannot help.
constexpr int kNotDispatched = -1;

// Pull "<key>=<hex>" out of a create reply. The radio emits an uppercase "0X"
// prefix on some fields and none on others, so normalise before converting
// rather than trusting a base-16 parse to cope with both.
bool takeHexField(const QStringList& tokens, const QString& key, quint32& out) {
    const QString prefix = key + QLatin1Char('=');
    for (const QString& tok : tokens) {
        if (!tok.startsWith(prefix, Qt::CaseInsensitive)) continue;
        QString value = tok.mid(prefix.size()).trimmed();
        if (value.startsWith(QLatin1String("0x"), Qt::CaseInsensitive))
            value = value.mid(2);
        bool ok = false;
        const quint32 parsed = value.toUInt(&ok, 16);
        if (!ok) return false;
        out = parsed;
        return true;
    }
    return false;
}
}  // namespace

struct FlexWaveformProvider::Private {
    FlexWaveformProvider::CommandSink commandSink;
    WaveformStreams streams;
    WaveformSpec spec;      // what was registered, for remove
    bool registered = false;
    bool created = false;   // the radio holds a registration that we made

    // Set while a create is unanswered. If we stop caring before the reply, the
    // reply handler has to clean up, and it can outlive this object.
    struct CreateTicket { bool abandoned = false; };
    std::shared_ptr<CreateTicket> createTicket;

    QString createCommand;
    QTimer* retryTimer = nullptr;
    int retries = kCreateRetries;
    int retriesLeft = 0;

    // The R1-ordered tail of the registration sequence, sent one at a time
    // AFTER `waveform create` has returned the stream ids. A queue rather than
    // nested callbacks because §7.1 R1 fixes the order and R2 forbids combining
    // fields onto one line — so the ordering is a protocol requirement, and it
    // should be visible as a list rather than buried in call nesting.
    QVector<QString> pendingSteps;
    bool inFlight = false;
};

FlexWaveformProvider::FlexWaveformProvider(QObject* parent)
    : QObject(parent), d(new Private) {
    d->retryTimer = new QTimer(this);
    d->retryTimer->setSingleShot(true);
    d->retryTimer->setInterval(kCreateRetryMs);
    connect(d->retryTimer, &QTimer::timeout, this, &FlexWaveformProvider::sendCreate);
}

FlexWaveformProvider::~FlexWaveformProvider() {
    // §7.1 N1 — the radio reverts the slice cleanly on `waveform remove`, on
    // disconnect, and even on an abrupt kill, so teardown is belt-and-braces
    // rather than load-bearing. Unlike RADE V1, nothing can be stranded here.
    removeWaveform();
    delete d;
}

void FlexWaveformProvider::setCommandSink(CommandSink sink) {
    d->commandSink = std::move(sink);
}

void FlexWaveformProvider::setCreateRetry(int retries, int intervalMs) {
    d->retries = retries;
    d->retryTimer->setInterval(intervalMs);
}

bool FlexWaveformProvider::parseCreateReply(const QString& body, WaveformStreams& out) {
    out = WaveformStreams{};
    const QStringList tokens = body.split(QRegularExpression(QStringLiteral("\\s+")),
                                          Qt::SkipEmptyParts);
    if (tokens.isEmpty()) return false;

    // §7.1 R7 — SIX ids, not four. The two *_out ids are never emitted on
    // (§7.1 E1) but are parsed anyway: they are protocol-bearing whether or not
    // we use them, and a partial parse would hide a firmware change that
    // reshaped the reply.
    const bool ok =
        takeHexField(tokens, QStringLiteral("tx_stream_in_id"),   out.txStreamIn)   &&
        takeHexField(tokens, QStringLiteral("rx_stream_in_id"),   out.rxStreamIn)   &&
        takeHexField(tokens, QStringLiteral("tx_stream_out_id"),  out.txStreamOut)  &&
        takeHexField(tokens, QStringLiteral("rx_stream_out_id"),  out.rxStreamOut)  &&
        takeHexField(tokens, QStringLiteral("byte_stream_in_id"), out.byteStreamIn) &&
        takeHexField(tokens, QStringLiteral("byte_stream_out_id"), out.byteStreamOut);

    if (!ok) {
        out = WaveformStreams{};
        return false;
    }
    out.valid = true;
    return true;
}

void FlexWaveformProvider::registerWaveform(const WaveformSpec& spec, quint16 udpPort) {
    if (!spec.valid()) {
        emit failed(QStringLiteral("invalid waveform spec"));
        return;
    }
    if (!d->commandSink) {
        emit failed(QStringLiteral("no command sink"));
        return;
    }
    if (d->inFlight) {
        emit failed(QStringLiteral("registration already in flight"));
        return;
    }
    d->inFlight = true;
    d->spec = spec;
    const QString name = spec.name;

    // §7.1 R1 — the tail, in order. udpport LAST.
    // §7.1 R2 — one field per command; these do NOT combine onto one line.
    // §7.1 R3 — rx_filter is latched at registration/mode entry, so it must be
    //           set here and never "adjusted" live; a live set returns 0 and
    //           does nothing.
    // §7.1 R4 — tx_filter is accepted and entirely ignored, so it is NOT sent.
    //           Sending it would imply a control we do not have. Band-limiting
    //           happens in our own TX chain instead (§7.1 T6).
    d->pendingSteps = {
        QStringLiteral("waveform set %1 tx=%2").arg(name).arg(spec.transmits ? 1 : 0),
        QStringLiteral("waveform set %1 rx_filter low_cut=%2").arg(name).arg(spec.rxFilterLowHz),
        QStringLiteral("waveform set %1 rx_filter high_cut=%2").arg(name).arg(spec.rxFilterHighHz),
        QStringLiteral("waveform set %1 rx_filter depth=%2").arg(name).arg(spec.rxFilterDepth),
        QStringLiteral("waveform set %1 udpport=%2").arg(name).arg(udpPort),
    };

    d->createCommand =
        QStringLiteral("waveform create name=%1 mode=%2 underlying_mode=%3 version=%4")
            .arg(name, spec.radioMode, spec.underlyingMode, spec.version);

    qCDebug(lcFlexWaveform) << "registering" << name << "udpport" << udpPort;

    d->retriesLeft = d->retries;
    sendCreate();
}

void FlexWaveformProvider::sendCreate() {
    const auto ticket = std::make_shared<Private::CreateTicket>();
    d->createTicket = ticket;
    const QPointer<FlexWaveformProvider> self(this);
    // Copied: the reply can arrive after this object is gone.
    const CommandSink sink = d->commandSink;
    const QString name = d->spec.name;
    sink(d->createCommand, [self, ticket, sink, name](int code, const QString& body) {
        if (ticket->abandoned) {
            // Closed before the radio answered. Only now is it known whether
            // the name became ours, and so whether it is ours to remove.
            if (code == 0) { sink(QStringLiteral("waveform remove %1").arg(name), nullptr); }
            return;
        }
        if (self) { self->onCreateReply(code, body); }
    });
}

void FlexWaveformProvider::onCreateReply(int code, const QString& body) {
    d->createTicket.reset();
    if (code != 0) {
        // Any refusal is retried: what the radio answers for a name in use has
        // not been measured, so it cannot be told from the others.
        if (code != kNotDispatched && d->retriesLeft > 0) {
            --d->retriesLeft;
            qCDebug(lcFlexWaveform).nospace()
                << "create refused: 0x" << Qt::hex << quint32(code) << Qt::dec
                << ", retries left " << d->retriesLeft;
            d->retryTimer->start();
            return;
        }
        fail(QStringLiteral("waveform create rejected: 0x%1")
                 .arg(quint32(code), 8, 16, QLatin1Char('0')));
        return;
    }
    d->created = true;
    if (!parseCreateReply(body, d->streams)) {
        fail(QStringLiteral("waveform create reply unparsable: %1").arg(body));
        return;
    }
    qCDebug(lcFlexWaveform).nospace()
        << "streams rx_in=0x" << Qt::hex << d->streams.rxStreamIn
        << " tx_in=0x" << d->streams.txStreamIn
        << " byte_in=0x" << d->streams.byteStreamIn;
    sendNextStep();
}

void FlexWaveformProvider::fail(const QString& reason) {
    // Nothing else would take back a registration that got only part of the way,
    // and it would refuse our own next attempt.
    removeWaveform();
    emit failed(reason);
}

void FlexWaveformProvider::sendNextStep() {
    if (d->pendingSteps.isEmpty()) {
        d->inFlight = false;
        d->registered = true;
        qCDebug(lcFlexWaveform) << "registered";
        emit registered(d->streams);
        return;
    }
    const QString step = d->pendingSteps.takeFirst();
    const QPointer<FlexWaveformProvider> self(this);
    d->commandSink(step, [self, step](int code, const QString&) {
        if (!self || !self->d->inFlight) return;
        if (code != 0) {
            self->fail(QStringLiteral("'%1' rejected: 0x%2")
                           .arg(step).arg(quint32(code), 8, 16, QLatin1Char('0')));
            return;
        }
        self->sendNextStep();
    });
}

void FlexWaveformProvider::removeWaveform() {
    if (!d->registered && !d->inFlight) return;
    d->retryTimer->stop();
    if (d->createTicket) {
        d->createTicket->abandoned = true;
        d->createTicket.reset();
    }
    // Never on a name the radio refused us: that one is somebody else's.
    if (d->created && d->commandSink)
        d->commandSink(QStringLiteral("waveform remove %1").arg(d->spec.name), nullptr);
    d->created = false;
    d->inFlight = false;
    d->pendingSteps.clear();
    d->registered = false;
    // §7.1 R6 — ids are RECYCLED across create/remove. Clearing them here means
    // a stale id can never be mistaken for a live one after teardown.
    d->streams = WaveformStreams{};
    qCDebug(lcFlexWaveform) << "removed";
    emit unregistered();
}

bool FlexWaveformProvider::isRegistered() const {
    return d->registered;
}

const WaveformStreams& FlexWaveformProvider::streams() const {
    return d->streams;
}

}  // namespace AetherSDR

