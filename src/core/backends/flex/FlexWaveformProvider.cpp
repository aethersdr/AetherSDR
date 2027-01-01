#include "core/backends/flex/FlexWaveformProvider.h"

#include <QLoggingCategory>
#include <QPointer>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QStringList>
#include <QTimer>
#include <QVector>

#include <memory>

namespace AetherSDR {

Q_LOGGING_CATEGORY(lcFlexWaveform, "aether.flex.waveform")

namespace {

// Longer than a radio takes to report every slice's mode list after a create.
constexpr int kSettleMs = 1500;
// Two clients that registered together both withdraw. Neither can tell who was
// first, so each tries again after a random wait. A third client is as likely.
constexpr int kContestRetries = 3;
constexpr int kContestRetryMinMs = 2000;
constexpr int kContestRetryMaxMs = 14000;
// Spreads clients that see the same provider leave.
constexpr int kVacancyMaxMs = 2000;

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

    quint16 udpPort = 0;
    int attempt = 0;          // replies to an earlier one are ignored

    // Who provides the mode; see onModeOffers().
    enum class Tenure {
        Open,     // created, and no other offer of the mode seen yet
        Sole,     // ours was the only offer: whoever comes later withdraws
        Waiting,  // another client provides it; ours is withdrawn
    };
    Tenure tenure = Tenure::Open;
    bool announced = false;   // registered() has been sent for this registration
    bool provisional = false; // a further attempt: announce it only once Sole
    int contestRetriesLeft = 0;
    int offersBeforeReply = 0;  // the last count seen while the create was unanswered
    QTimer* settleTimer = nullptr;
    QTimer* attemptTimer = nullptr;
    int settleMs = kSettleMs;
    int attemptScalePercent = 100;
    bool vacancy = false;     // attemptTimer runs because the mode became free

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
    d->settleTimer = new QTimer(this);
    d->settleTimer->setSingleShot(true);
    connect(d->settleTimer, &QTimer::timeout, this, &FlexWaveformProvider::onSettled);
    d->attemptTimer = new QTimer(this);
    d->attemptTimer->setSingleShot(true);
    connect(d->attemptTimer, &QTimer::timeout, this, [this] {
        d->provisional = true;
        beginAttempt();
    });
}

FlexWaveformProvider::~FlexWaveformProvider() {
    // §7.1 N1 — the radio reverts the slice cleanly on `waveform remove`, on
    // disconnect, and even on an abrupt kill, so teardown is belt-and-braces
    // rather than load-bearing. Nothing can be stranded here.
    removeWaveform();
    delete d;
}

void FlexWaveformProvider::setCommandSink(CommandSink sink) {
    d->commandSink = std::move(sink);
}

void FlexWaveformProvider::setContestTimingForTest(int settleMs, int attemptScalePercent) {
    d->settleMs = settleMs;
    d->attemptScalePercent = attemptScalePercent;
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
    if (spec.name.size() > kMaxNameChars) {
        emit failed(QStringLiteral("waveform name longer than %1 characters").arg(kMaxNameChars));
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
    d->spec = spec;
    d->udpPort = udpPort;
    d->provisional = false;
    d->contestRetriesLeft = kContestRetries;
    beginAttempt();
}

void FlexWaveformProvider::beginAttempt() {
    const WaveformSpec& spec = d->spec;
    const QString name = spec.name;
    ++d->attempt;
    d->inFlight = true;
    d->vacancy = false;
    d->tenure = Private::Tenure::Open;
    d->announced = false;
    d->offersBeforeReply = 0;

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
        QStringLiteral("waveform set %1 udpport=%2").arg(name).arg(d->udpPort),
    };

    qCDebug(lcFlexWaveform) << "registering" << name << "udpport" << d->udpPort;

    const auto ticket = std::make_shared<Private::CreateTicket>();
    d->createTicket = ticket;
    const QPointer<FlexWaveformProvider> self(this);
    // Copied: the reply can arrive after this object is gone.
    const CommandSink sink = d->commandSink;
    sink(QStringLiteral("waveform create name=%1 mode=%2 underlying_mode=%3 version=%4")
             .arg(name, spec.radioMode, spec.underlyingMode, spec.version),
         [self, ticket, sink, name](int code, const QString& body) {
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
    const int attempt = d->attempt;
    judgeOffers(d->offersBeforeReply);
    if (d->attempt == attempt && d->created) sendNextStep();
}

void FlexWaveformProvider::fail(const QString& reason) {
    // Nothing else would take back a registration that got only part of the way,
    // and it would go on being offered with nobody behind it.
    removeWaveform();
    emit failed(reason);
}

void FlexWaveformProvider::sendNextStep() {
    if (d->pendingSteps.isEmpty()) {
        d->inFlight = false;
        d->registered = true;
        qCDebug(lcFlexWaveform) << "registered";
        if (!d->provisional || d->tenure == Private::Tenure::Sole) { announce(); }
        return;
    }
    const QString step = d->pendingSteps.takeFirst();
    const QPointer<FlexWaveformProvider> self(this);
    d->commandSink(step, [self, step, attempt = d->attempt](int code, const QString&) {
        if (!self || !self->d->inFlight || self->d->attempt != attempt) return;
        if (code != 0) {
            self->fail(QStringLiteral("'%1' rejected: 0x%2")
                           .arg(step).arg(quint32(code), 8, 16, QLatin1Char('0')));
            return;
        }
        self->sendNextStep();
    });
}

void FlexWaveformProvider::announce() {
    if (d->announced) return;
    d->announced = true;
    emit registered(d->streams);
}

void FlexWaveformProvider::onModeOffers(const QStringList& modeList) {
    const int offers = int(modeList.count(d->spec.radioMode));
    if (d->tenure == Private::Tenure::Waiting) {
        // Only an empty list says anything here. After our own remove the radio goes
        // on reporting the old count until a waveform is created or a client leaves.
        if (offers == 0 && !d->vacancy) {
            d->vacancy = true;
            d->contestRetriesLeft = kContestRetries;
            scheduleAttempt(0, kVacancyMaxMs);
        } else if (offers > 0 && d->vacancy) {
            d->vacancy = false;  // another waiting client was quicker
            d->attemptTimer->stop();
        }
        return;
    }
    if (d->createTicket) {
        // The radio sends the lists that count ours just before it answers.
        d->offersBeforeReply = offers;
        return;
    }
    judgeOffers(offers);
}

void FlexWaveformProvider::judgeOffers(int offers) {
    if (!d->created || d->tenure == Private::Tenure::Sole) return;
    if (offers > 1) {
        yieldMode();
    } else if (offers == 1 && !d->settleTimer->isActive()) {
        d->settleTimer->start(d->settleMs);
    }
}

void FlexWaveformProvider::onSettled() {
    if (!d->created || d->tenure != Private::Tenure::Open) return;
    d->tenure = Private::Tenure::Sole;
    qCDebug(lcFlexWaveform) << "sole provider of" << d->spec.radioMode;
    if (d->registered) announce();
}

void FlexWaveformProvider::yieldMode() {
    const bool first = !d->provisional;
    withdraw();
    d->tenure = Private::Tenure::Waiting;
    qCInfo(lcFlexWaveform) << "another client already provides" << d->spec.radioMode
                           << "— withdrawn, attempts left" << d->contestRetriesLeft;
    if (d->contestRetriesLeft > 0) {
        --d->contestRetriesLeft;
        scheduleAttempt(kContestRetryMinMs, kContestRetryMaxMs);
    }
    if (first) emit yielded();
}

void FlexWaveformProvider::scheduleAttempt(int minMs, int maxMs) {
    d->attemptTimer->start(QRandomGenerator::global()->bounded(minMs, maxMs + 1)
                           * d->attemptScalePercent / 100);
}

void FlexWaveformProvider::removeWaveform() {
    d->attemptTimer->stop();
    d->tenure = Private::Tenure::Open;
    if (!d->registered && !d->inFlight) return;
    withdraw();
    emit unregistered();
}

void FlexWaveformProvider::withdraw() {
    d->settleTimer->stop();
    d->attemptTimer->stop();
    d->vacancy = false;
    if (d->createTicket) {
        d->createTicket->abandoned = true;
        d->createTicket.reset();
    }
    // The radio removes by name, so never one that it refused us.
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
}

bool FlexWaveformProvider::isRegistered() const {
    return d->registered;
}

const WaveformStreams& FlexWaveformProvider::streams() const {
    return d->streams;
}

}  // namespace AetherSDR

