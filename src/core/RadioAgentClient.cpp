#include "RadioAgentClient.h"

#include "LogManager.h"
#include "models/RadioModel.h"

#include <QDateTime>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

#include <memory>
#include <utility>

namespace AetherSDR {

namespace {

constexpr int kTimeoutMs = 8000;
// A full day of WSPR spots, or an hour of FT8 cycles with theirs, is a few
// hundred KB; anything much larger is not the receiver.
constexpr qint64 kMaxReplyBytes = 4 * 1024 * 1024;

}  // namespace

RadioAgentClient::RadioAgentClient(const RadioAgent& agent, QObject* parent)
    : QObject(parent)
    , m_agent(agent)
{
    m_nam.setTransferTimeout(kTimeoutMs);
    // A receiver never redirects; following one would carry the admin token
    // in its Authorization header to wherever it pointed.
    m_nam.setRedirectPolicy(QNetworkRequest::ManualRedirectPolicy);
}

QString RadioAgentClient::receiverName() const
{
    return tr("The %1 receiver").arg(QString::fromLatin1(m_agent.name));
}

void RadioAgentClient::setRadioAddress(const QHostAddress& address)
{
    if (address == m_address) {
        return;
    }
    cancel();
    m_address = address;
}

void RadioAgentClient::cancel()
{
    ++m_generation;
    if (m_statusReply) {
        m_statusReply->abort();
    }
}

void RadioAgentClient::fail(const QString& operation, const QString& message, bool unauthorized)
{
    emit requestFailed(operation, message, unauthorized);
}

QNetworkReply* RadioAgentClient::send(const QByteArray& method, const QString& pathAndQuery,
                                      const QByteArray& body, const QString& adminToken)
{
    QUrl url;
    url.setScheme(QStringLiteral("http"));
    url.setHost(m_address.toString());
    url.setPort(m_agent.port);
    const qsizetype q = pathAndQuery.indexOf(QLatin1Char('?'));
    url.setPath(q < 0 ? pathAndQuery : pathAndQuery.left(q));
    if (q >= 0) {
        url.setQuery(pathAndQuery.mid(q + 1));
    }
    QNetworkRequest req(url);
    req.setTransferTimeout(kTimeoutMs);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!adminToken.isEmpty()) {
        req.setRawHeader("Authorization", "Bearer " + adminToken.toUtf8());
    }
    return method == "GET" ? m_nam.get(req) : m_nam.post(req, body);
}

void RadioAgentClient::fetchStatus(qint64 since)
{
    if (!radioAgentReachable(m_address) || m_statusReply) {
        return;
    }
    m_statusReply = send("GET", QStringLiteral("/v1/status?since=%1").arg(since), {}, {});
    handle(m_statusReply, QStringLiteral("status"));
}

void RadioAgentClient::fetchConfig()
{
    if (!radioAgentReachable(m_address)) {
        fail(QStringLiteral("config"), tr("The radio's address can't reach the %1 receiver.").arg(QString::fromLatin1(m_agent.name)));
        return;
    }
    handle(send("GET", QStringLiteral("/v1/config"), {}, {}), QStringLiteral("config"));
}

void RadioAgentClient::postConfig(const QByteArray& json, const QString& adminToken)
{
    if (!radioAgentReachable(m_address)) {
        fail(QStringLiteral("save"), tr("The radio's address can't reach the %1 receiver.").arg(QString::fromLatin1(m_agent.name)));
        return;
    }
    handle(send("POST", QStringLiteral("/v1/config"), json, adminToken), QStringLiteral("save"));
}

void RadioAgentClient::handle(QNetworkReply* reply, const QString& operation)
{
    const quint64 generation = m_generation;
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 received, qint64) {
        if (received > kMaxReplyBytes) {
            reply->abort();
        }
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, operation, generation] {
        reply->deleteLater();
        if (generation != m_generation) {
            return;   // retired by a new address or cancel()
        }
        const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();
        if (code == 0) {
            fail(operation, tr("%1 did not answer (%2). It may still be starting.")
                                .arg(receiverName(), reply->errorString()));
            return;
        }
        if (code == 401) {
            fail(operation, tr("%1 refused this computer's admin token.").arg(receiverName()), true);
            return;
        }
        if (code != 200) {
            const QString why = QString::fromUtf8(body.left(200)).simplified();
            fail(operation, tr("%1 answered %2: %3").arg(receiverName()).arg(code).arg(why));
            return;
        }
        received(operation, body);
    });
}

RadioAgentSpotFeed::RadioAgentSpotFeed(RadioAgentClient* client, QObject* parent)
    : QObject(parent)
    , m_mark(client->agent().cycleSeconds)
    , m_client(client)
    , m_timer(new QTimer(this))
{
    m_clock.start();
    m_client->setParent(this);
    m_timer->setInterval(m_client->agent().pollMs);
    connect(m_timer, &QTimer::timeout, this, &RadioAgentSpotFeed::poll);
    connect(m_client, &RadioAgentClient::requestFailed, this,
            [this](const QString&, const QString& message, bool) { emit failed(message); });
    connect(m_client, &RadioAgentClient::receiverSlice, this, [this](int sliceIndex) {
        if (m_running) {
            emit receiverSlice(sliceIndex);
        }
    });
}

void RadioAgentSpotFeed::start(const QHostAddress& radio)
{
    stop();
    if (!radioAgentReachable(radio)) {
        emit failed(tr("The radio's address can't reach the %1 receiver.")
                        .arg(QString::fromLatin1(m_client->agent().name)));
        return;
    }
    if (radio != m_client->radioAddress()) {
        forgetRecent();   // another radio's decodes
    }
    m_client->setRadioAddress(radio);
    m_since = firstCycle();
    m_mark.start(m_clock.elapsed());
    m_running = true;
    m_timer->start();
    emit started();
    poll();
}

void RadioAgentSpotFeed::stop()
{
    if (!m_running) {
        return;
    }
    m_running = false;
    m_timer->stop();
    m_client->cancel();
    emit stopped();
}

void RadioAgentSpotFeed::poll()
{
    if (m_running) {
        // The mark, or 0 when it has been found ahead of the receiver and the
        // feed is taking a new one from the receiver's own history (#7667).
        m_client->fetchStatus(m_mark.requestSince(m_since));
    }
}

bool RadioAgentSpotFeed::trackMark(bool decoding, const QList<qint64>& cycleStarts)
{
    const bool wasReseeding = m_mark.reseeding();
    const RadioAgentFeedMark::Outcome outcome =
        m_mark.onReply(decoding, cycleStarts, m_since, m_clock.elapsed());
    const char* name = m_client->agent().name;
    if (!wasReseeding && m_mark.reseeding()) {
        qCWarning(lcWaveform).noquote().nospace()
            << name << " spot feed: the receiver is running and has recorded no cycle at or after "
            << m_since << "; asking it for its newest cycle";
    }
    if (outcome.newMark) {
        qCWarning(lcWaveform).noquote().nospace()
            << name << " spot feed: the mark was ahead of the receiver, moved from " << m_since
            << " to " << *outcome.newMark;
        m_since = *outcome.newMark;
    } else if (outcome.reseeded) {
        qCWarning(lcWaveform).noquote().nospace()
            << name << " spot feed: the receiver's newest cycle is not behind the mark " << m_since
            << "; left as it is";
    }
    return outcome.takeDecodes;
}

QMetaObject::Connection reserveReceiverSlice(RadioAgentSpotFeed* feed, RadioModel* radio,
                                             const QString& label)
{
    return QObject::connect(feed, &RadioAgentSpotFeed::receiverSlice, radio,
                            [radio, label](int sliceIndex) {
        if (sliceIndex >= 0 && radio->isConnected() && !radio->isSliceReserved(sliceIndex)) {
            radio->reserveSlice(sliceIndex, label);
        }
    });
}

void armReceiverSliceRead(RadioAgentClient* client, RadioModel* radio, const QString& label,
                          std::function<void()> done, int timeoutMs)
{
    // A client of its own: reads can overlap, and each ends on its own.
    client->setParent(radio);
    const RadioControlSession session = radio->controlSession();
    auto finish = std::make_shared<std::function<void(int)>>();
    *finish = [radio, client, label, session, done = std::move(done)](int sliceIndex) {
        client->disconnect(radio);
        client->cancel();
        client->deleteLater();
        if (sliceIndex >= 0 && radio->controlSessionCurrent(session)) {
            radio->reserveSlice(sliceIndex, label);
        }
        if (done) {
            done();
        }
    };
    // Once: taken out before it runs, so it never runs while being destroyed.
    auto call = [finish](int sliceIndex) {
        if (auto run = std::exchange(*finish, nullptr)) {
            run(sliceIndex);
        }
    };
    QObject::connect(client, &RadioAgentClient::receiverSlice, radio,
                     [call](int sliceIndex) { call(sliceIndex); });
    QObject::connect(client, &RadioAgentClient::requestFailed, radio,
                     [call](const QString&, const QString&, bool) { call(-1); });
    QTimer::singleShot(timeoutMs, client, [call] { call(-1); });
}

void readReceiverSliceOnce(RadioAgentClient* client, RadioModel* radio, const QString& label,
                           const QHostAddress& address, std::function<void()> done, int timeoutMs)
{
    if (radio->isWan() || !radioAgentReachable(address)) {
        delete client;
        if (done) {
            done();
        }
        return;
    }
    client->setRadioAddress(address);
    armReceiverSliceRead(client, radio, label, std::move(done), timeoutMs);
    // Spots from now on: none, so the reply stays small.
    client->fetchStatus(QDateTime::currentSecsSinceEpoch());
}

}  // namespace AetherSDR
