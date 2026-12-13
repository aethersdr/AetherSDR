#include "CatPort.h"
#include "LogManager.h"
#include "OtrspProtocol.h"
#include "RigctlProtocol.h"
#include "SmartCatProtocol.h"
#include "SmartCatSession.h"
#include "models/RadioModel.h"
#include "models/ReceiverSlotCount.h"

#include <utility>
#include <cerrno>

#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QSocketNotifier>

#ifndef Q_OS_WIN
#include <unistd.h>
#include <fcntl.h>
#include <termios.h>
#include <sys/stat.h>
#ifdef Q_OS_MACOS
#include <util.h>
#else
#include <pty.h>
#endif
#endif

namespace AetherSDR {

// Per-user symlink path — mirrors RigctlPty::defaultSymlinkPath() exactly
// (GHSA-qxhr-cwrc-pvrm: no /tmp cross-user collisions, no TOCTOU window).
QString CatPort::defaultSymlinkPath(int portIndex)
{
    QString leaf;
    if (portIndex >= 0 && portIndex < 8) {
        const char letter = static_cast<char>('A' + portIndex);
        leaf = QStringLiteral("cat-%1").arg(QChar(letter));
    } else {
        leaf = QStringLiteral("cat-%1").arg(portIndex);
    }

    QString base = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (base.isEmpty())
        base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (base.isEmpty())
        base = QDir::homePath() + QStringLiteral("/.cache/aethersdr");

    if (!base.contains(QStringLiteral("aethersdr"), Qt::CaseInsensitive))
        base += QStringLiteral("/aethersdr");

    return base + QChar('/') + leaf;
}

CatPort::CatPort(RadioModel* model, QObject* parent)
    : QObject(parent)
    , m_model(model)
{}

CatPort::~CatPort()
{
    stop();
}

bool CatPort::start(quint16 port)
{
    if (isRunning()) return true;

    const QString previousError = std::exchange(m_error, {});
    if (m_dialect == CatDialect::OTRSP
        && !validOtrspMapping(m_vfoA, m_vfoB, ReceiverSlotCount::catLetters(m_model))) {
        m_error = tr("OTRSP requires two distinct available VFO slice assignments.");
        if (m_error != previousError) { qCWarning(lcCat) << "CatPort:" << m_error; }
        emit stateChanged();
        return false;
    }

    m_tcpServer = new QTcpServer(this);
    if (!m_tcpServer->listen(QHostAddress::Any, port)) {
        m_error = tr("Cannot listen on TCP port %1: %2").arg(port).arg(m_tcpServer->errorString());
        if (m_error != previousError) {
            qCWarning(lcCat) << "CatPort: failed to bind port" << port << m_tcpServer->errorString();
        }
        delete m_tcpServer;
        m_tcpServer = nullptr;
        emit stateChanged();
        return false;
    }

    connect(m_tcpServer, &QTcpServer::newConnection,
            this, &CatPort::onNewConnection);

    startPty();

    qCInfo(lcCat) << "CatPort: listening on port" << port
                  << "dialect" << static_cast<int>(m_dialect);
    emit stateChanged();
    return true;
}

void CatPort::stop()
{
    stopPty();

    // Swap out the client list before iterating: abort() emits disconnected
    // synchronously, and onRigctlDisconnected calls removeAt() on m_rigctlClients,
    // which would invalidate the range-for with 2+ clients. Disconnecting signals
    // first prevents that re-entrant mutation and the double-free it causes.
    // Also fixes the original UAF: Qt parents sockets to m_tcpServer, so
    // delete m_tcpServer frees them — abort() after that is a use-after-free.
    auto clients = std::exchange(m_rigctlClients, {});
    for (auto& c : clients) {
        QObject::disconnect(c.socket, nullptr, this, nullptr);
        c.socket->abort();
        delete c.protocol;
    }
    const auto otrspClients = std::exchange(m_otrspClients, {});
    for (const OtrspClient& client : otrspClients) {
        client.protocol->close();
        QObject::disconnect(client.socket, nullptr, this, nullptr);
        client.socket->abort();
        // stop() can run inside readyRead; let Qt finish emitting before deletion.
        client.socket->setParent(nullptr);
        client.socket->deleteLater();
    }

    if (m_tcpServer) {
        m_tcpServer->close();
        delete m_tcpServer;
        m_tcpServer = nullptr;
    }

    // Close all SmartCAT sessions (sessions own their sockets)
    for (auto* s : m_catSessions)
        s->deleteLater();
    m_catSessions.clear();

    m_error.clear();
    emit clientCountChanged(0);
    emit stateChanged();
}

bool CatPort::isRunning() const
{
    return m_tcpServer && m_tcpServer->isListening();
}

quint16 CatPort::port() const
{
    return m_tcpServer ? m_tcpServer->serverPort() : 0;
}

int CatPort::clientCount() const
{
    return m_rigctlClients.size() + m_catSessions.size() + m_otrspClients.size();
}

QString CatPort::ptyPath() const
{
#ifndef Q_OS_WIN
    if (!isRunning()) return {};
    if (!m_symlinkPath.isEmpty())
        return m_symlinkPath;
    return m_ptySlavePath;
#else
    return {};
#endif
}

// ── New TCP connection ───────────────────────────────────────────────────────

void CatPort::onNewConnection()
{
    QTcpSocket* socket = m_tcpServer->nextPendingConnection();
    if (!socket) return;

    if (clientCount() >= kCatMaxClients) {
        ++m_refusedClients;
        if (!m_refusalLogClock.isValid() || m_refusalLogClock.hasExpired(10000)) {
            qCWarning(lcCat) << "CatPort: port" << port() << "already has" << kCatMaxClients
                             << "clients; refused" << m_refusedClients
                             << "connection(s), latest from" << socket->peerAddress().toString();
            m_refusedClients = 0;
            m_refusalLogClock.start();
        }
        socket->abort();
        socket->deleteLater();
        return;
    }
    // A peer that vanished without closing (a laptop leaving the network)
    // would otherwise hold its slot until the port is restarted.
    socket->setSocketOption(QAbstractSocket::KeepAliveOption, 1);

    if (m_dialect == CatDialect::Rigctld) {
        socket->setReadBufferSize(kCatMaxPendingBytes);
        RigctlClient c;
        c.socket   = socket;
        c.protocol = new RigctlProtocol(m_model);
        c.protocol->setSliceIndex(m_vfoA);
        m_rigctlClients.append(c);

        connect(socket, &QTcpSocket::readyRead,
                this, &CatPort::onRigctlData);
        connect(socket, &QTcpSocket::disconnected,
                this, &CatPort::onRigctlDisconnected);

        qCInfo(lcCat) << "CatPort: rigctld client connected on port" << port();
    } else if (m_dialect == CatDialect::OTRSP) {
        socket->setReadBufferSize(4096);
        const auto protocol = std::make_shared<OtrspProtocol>(m_model, m_vfoA, m_vfoB);
        m_otrspClients.append({socket, protocol});
        connect(protocol.get(), &OtrspProtocol::responseReady, socket,
                [socket](const QByteArray& response) { writeCatReply(socket, response); });
        connect(protocol.get(), &OtrspProtocol::transportClosed,
                socket, &QTcpSocket::abort, Qt::QueuedConnection);
        connect(socket, &QTcpSocket::readyRead, this, &CatPort::onOtrspData);
        connect(socket, &QTcpSocket::disconnected, this, &CatPort::onOtrspDisconnected);
        qCInfo(lcCat) << "CatPort: OTRSP client connected on port" << port();
    } else {
        bool flex = (m_dialect == CatDialect::FlexCAT);
        auto* session = new SmartCatSession(socket, m_model,
                                            m_vfoA, m_vfoB, flex, this);
        m_catSessions.append(session);

        connect(session, &SmartCatSession::sessionEnded,
                this, &CatPort::onCatSessionEnded);

        qCInfo(lcCat) << "CatPort: SmartCAT client connected on port" << port()
                      << "(flex=" << flex << ")";
    }

    emit clientCountChanged(clientCount());
}

// ── Rigctld TCP I/O ──────────────────────────────────────────────────────────

void CatPort::onRigctlData()
{
    auto* socket = qobject_cast<QTcpSocket*>(sender());
    if (!socket) return;

    // handleLine() or a reply write can stop the port or drop this client
    // synchronously, so the client is looked up again after each of them.
    const QPointer<QTcpSocket> alive(socket);
    const auto client = [this, &alive]() -> RigctlClient* {
        if (!alive) return nullptr;
        for (auto& c : m_rigctlClients) {
            if (c.socket == alive) return &c;
        }
        return nullptr;
    };
    RigctlClient* c = client();
    if (!c) return;
    c->buffer.append(socket->readAll());

    while (true) {
        int nlPos = c->buffer.indexOf('\n');
        if (nlPos < 0) nlPos = c->buffer.indexOf('\r');
        if (nlPos < 0) break;

        QString line = QString::fromUtf8(c->buffer.left(nlPos)).trimmed();
        c->buffer.remove(0, nlPos + 1);
        if (line.isEmpty()) continue;

        const QString resp = c->protocol->handleLine(line);
        if (!client()) return;
        if (!resp.isEmpty() && !writeCatReply(socket, resp.toUtf8()))
            return; // being dropped: run none of its remaining commands
        if (!(c = client())) return;
    }
    if (c->buffer.size() > kCatMaxPendingBytes) {
        qCWarning(lcCat) << "CatPort: rigctld client sent" << c->buffer.size()
                         << "bytes without a line end; disconnecting";
        socket->abort(); // its disconnected handler drops *c
    }
}

void CatPort::onRigctlDisconnected()
{
    auto* socket = qobject_cast<QTcpSocket*>(sender());
    if (!socket) return;

    for (int i = 0; i < m_rigctlClients.size(); ++i) {
        if (m_rigctlClients[i].socket == socket) {
            delete m_rigctlClients[i].protocol;
            m_rigctlClients.removeAt(i);
            socket->deleteLater();
            qCInfo(lcCat) << "CatPort: rigctld client disconnected";
            break;
        }
    }
    emit clientCountChanged(clientCount());
}

// ── SmartCAT session ended ───────────────────────────────────────────────────

void CatPort::onCatSessionEnded(SmartCatSession* session)
{
    m_catSessions.removeOne(session);
    session->deleteLater();
    qCInfo(lcCat) << "CatPort: SmartCAT session ended";
    emit clientCountChanged(clientCount());
}

void CatPort::onOtrspData()
{
    auto* socket = qobject_cast<QTcpSocket*>(sender());
    if (!socket) {
        return;
    }
    for (const OtrspClient& client : m_otrspClients) {
        if (client.socket != socket) {
            continue;
        }
        // A synchronous model notification can stop the port during dispatch.
        const std::shared_ptr<OtrspProtocol> protocol = client.protocol;
        const QPointer<QTcpSocket> alive(socket);
        const QByteArray response = protocol->processData(socket->readAll());
        if (alive) {
            writeCatReply(alive, response);
        }
        return;
    }
}

bool writeCatReply(QTcpSocket* socket, const QByteArray& reply)
{
    if (!socket || socket->state() != QAbstractSocket::ConnectedState) { return false; }
    if (reply.isEmpty()) { return true; }
    if (socket->bytesToWrite() + reply.size() > kCatMaxPendingBytes) {
        // Qt sends only from the event loop, so every reply to one batch of
        // commands is still queued here. Hand the kernel what it will take
        // before judging, or a reading client's burst looks like a stall.
        socket->flush();
        if (socket->state() != QAbstractSocket::ConnectedState) { return false; }
        if (socket->bytesToWrite() + reply.size() > kCatMaxPendingBytes) {
            qCWarning(lcCat) << "CatPort: disconnecting a CAT client that leaves"
                             << socket->bytesToWrite() << "bytes of replies unread";
            QMetaObject::invokeMethod(socket, &QTcpSocket::abort, Qt::QueuedConnection);
            return false;
        }
    }
    socket->write(reply);
    return true;
}

void CatPort::onOtrspDisconnected()
{
    auto* socket = qobject_cast<QTcpSocket*>(sender());
    if (!socket) {
        return;
    }
    for (int i = 0; i < m_otrspClients.size(); ++i) {
        if (m_otrspClients[i].socket == socket) {
            m_otrspClients[i].protocol->close();
            m_otrspClients.removeAt(i);
            socket->setParent(nullptr);
            socket->deleteLater();
            qCInfo(lcCat) << "CatPort: OTRSP client disconnected";
            break;
        }
    }
    emit clientCountChanged(clientCount());
}

// ── PTY ─────────────────────────────────────────────────────────────────────

void CatPort::startPty()
{
#ifndef Q_OS_WIN
    char slaveName[256] = {};
    if (openpty(&m_ptyMasterFd, &m_ptySlaveFd, slaveName, nullptr, nullptr) != 0) {
        qCWarning(lcCat) << "CatPort: openpty() failed";
        return;
    }

    m_ptySlavePath = QString::fromLocal8Bit(slaveName);

    int flags = fcntl(m_ptyMasterFd, F_GETFL);
    fcntl(m_ptyMasterFd, F_SETFL, flags | O_NONBLOCK);

    struct termios tio;
    if (tcgetattr(m_ptySlaveFd, &tio) == 0) {
        cfmakeraw(&tio);
        tio.c_cc[VMIN]  = 1;
        tio.c_cc[VTIME] = 0;
        tcsetattr(m_ptySlaveFd, TCSANOW, &tio);
    }

    if (!m_symlinkPath.isEmpty()) {
        // Atomic replace: symlink to a tmp name in the same dir, then rename().
        // rename() is atomic; avoids the TOCTOU window of unlink+symlink.
        const QFileInfo info(m_symlinkPath);
        const QString parentDir = info.absolutePath();
        if (!QDir().mkpath(parentDir))
            qCWarning(lcCat) << "CatPort: failed to mkpath" << parentDir;
        if (::chmod(parentDir.toLocal8Bit().constData(), 0700) != 0)
            qCWarning(lcCat) << "CatPort: chmod 0700 failed on" << parentDir;

        const QString tmpPath = m_symlinkPath + QStringLiteral(".tmp");
        ::unlink(tmpPath.toLocal8Bit().constData());
        if (::symlink(slaveName, tmpPath.toLocal8Bit().constData()) == 0) {
            if (::rename(tmpPath.toLocal8Bit().constData(),
                         m_symlinkPath.toLocal8Bit().constData()) != 0) {
                ::unlink(tmpPath.toLocal8Bit().constData());
                qCWarning(lcCat) << "CatPort: symlink rename failed:" << m_symlinkPath;
            }
        } else {
            qCWarning(lcCat) << "CatPort: symlink (tmp) failed:" << tmpPath;
        }
    }

    // Create the right protocol handler for this dialect
    if (m_dialect == CatDialect::Rigctld) {
        m_ptyRigctlProtocol = new RigctlProtocol(m_model);
        m_ptyRigctlProtocol->setSliceIndex(m_vfoA);
    } else if (m_dialect == CatDialect::OTRSP) {
        m_ptyOtrspProtocol = std::make_shared<OtrspProtocol>(m_model, m_vfoA, m_vfoB);
        connect(m_ptyOtrspProtocol.get(), &OtrspProtocol::responseReady,
                this, &CatPort::writeOtrspPtyResponse);
        const std::weak_ptr<OtrspProtocol> protocol = m_ptyOtrspProtocol;
        connect(m_ptyOtrspProtocol.get(), &OtrspProtocol::transportClosed, this, [this, protocol] {
            if (const auto closed = protocol.lock(); closed && closed == m_ptyOtrspProtocol) {
                stop();
            }
        }, Qt::QueuedConnection);
        m_ptyWriteNotifier = new QSocketNotifier(m_ptyMasterFd, QSocketNotifier::Write, this);
        m_ptyWriteNotifier->setEnabled(false);
        connect(m_ptyWriteNotifier, &QSocketNotifier::activated,
                this, &CatPort::flushOtrspPtyOutput);
    } else {
        bool flex = (m_dialect == CatDialect::FlexCAT);
        m_ptyCatProtocol = new SmartCatProtocol(m_model, m_vfoA, m_vfoB, flex);
    }

    m_ptyNotifier = new QSocketNotifier(m_ptyMasterFd, QSocketNotifier::Read, this);
    connect(m_ptyNotifier, &QSocketNotifier::activated,
            this, &CatPort::onPtyData);

    qCInfo(lcCat) << "CatPort: PTY started on" << m_ptySlavePath
                  << "symlink:" << m_symlinkPath;
    emit ptyPathChanged(ptyPath());
#endif
}

void CatPort::stopPty()
{
#ifndef Q_OS_WIN
    if (m_ptyMasterFd < 0) return;

    delete m_ptyNotifier;
    m_ptyNotifier = nullptr;
    delete m_ptyWriteNotifier;
    m_ptyWriteNotifier = nullptr;
    m_ptyOtrspOutput.clear();

    delete m_ptyRigctlProtocol;
    m_ptyRigctlProtocol = nullptr;
    delete m_ptyCatProtocol;
    m_ptyCatProtocol = nullptr;
    if (m_ptyOtrspProtocol) {
        m_ptyOtrspProtocol->close();
        m_ptyOtrspProtocol.reset();
    }

    ::close(m_ptyMasterFd);
    ::close(m_ptySlaveFd);
    m_ptyMasterFd = -1;
    m_ptySlaveFd  = -1;
    m_ptyBuffer.clear();

    if (!m_symlinkPath.isEmpty())
        ::unlink(m_symlinkPath.toLocal8Bit().constData());

    m_ptySlavePath.clear();
    emit ptyPathChanged({});
    qCInfo(lcCat) << "CatPort: PTY stopped";
#endif
}

void CatPort::onPtyData()
{
#ifndef Q_OS_WIN
    char buf[4096];
    ssize_t n = ::read(m_ptyMasterFd, buf, sizeof(buf));
    if (n <= 0) return;

    if (m_ptyOtrspProtocol) {
        const std::shared_ptr<OtrspProtocol> protocol = m_ptyOtrspProtocol;
        const QPointer<CatPort> alive(this);
        const QByteArray response = protocol->processData(
            QByteArray(buf, static_cast<int>(n)));
        if (!alive || alive->m_ptyOtrspProtocol != protocol) {
            return;
        }
        writeOtrspPtyResponse(response);
        return;
    }

    m_ptyBuffer.append(buf, static_cast<int>(n));

    // Rigctld framing: newline-delimited
    if (m_dialect == CatDialect::Rigctld) {
        while (true) {
            int nlPos = m_ptyBuffer.indexOf('\n');
            if (nlPos < 0) nlPos = m_ptyBuffer.indexOf('\r');
            if (nlPos < 0) break;

            QString line = QString::fromUtf8(m_ptyBuffer.left(nlPos)).trimmed();
            m_ptyBuffer.remove(0, nlPos + 1);
            if (line.isEmpty()) continue;

            if (m_ptyRigctlProtocol) {
                QString resp = m_ptyRigctlProtocol->handleLine(line);
                if (!resp.isEmpty()) {
                    QByteArray data = resp.toUtf8();
                    if (::write(m_ptyMasterFd, data.constData(), data.size()) < 0)
                        qCWarning(lcCat) << "CatPort: PTY write failed";
                }
            }
        }
    } else {
        // SmartCAT framing: semicolon-delimited
        int pos;
        while ((pos = m_ptyBuffer.indexOf(';')) >= 0) {
            QString cmd = QString::fromUtf8(m_ptyBuffer.left(pos)).trimmed();
            m_ptyBuffer.remove(0, pos + 1);
            if (cmd.isEmpty()) continue;

            if (m_ptyCatProtocol) {
                QString resp = m_ptyCatProtocol->processCommand(cmd);
                if (!resp.isEmpty()) {
                    QByteArray data = resp.toUtf8();
                    if (::write(m_ptyMasterFd, data.constData(), data.size()) < 0)
                        qCWarning(lcCat) << "CatPort: PTY write failed";
                }
            }
        }
    }
#endif
}

void CatPort::writeOtrspPtyResponse(const QByteArray& response)
{
#ifndef Q_OS_WIN
    if (!m_ptyOtrspProtocol) { return; }
    m_ptyOtrspOutput += response;
    if (m_ptyOtrspOutput.size() > 65536) {
        qCWarning(lcCat) << "CatPort: stopping OTRSP port with excessive queued PTY output";
        stop();
        return;
    }
    flushOtrspPtyOutput();
#else
    Q_UNUSED(response);
#endif
}

void CatPort::flushOtrspPtyOutput()
{
#ifndef Q_OS_WIN
    if (!m_ptyWriteNotifier) {
        return;
    }
    while (!m_ptyOtrspOutput.isEmpty()) {
        const ssize_t written = ::write(m_ptyMasterFd, m_ptyOtrspOutput.constData(),
                                        m_ptyOtrspOutput.size());
        if (written > 0) {
            m_ptyOtrspOutput.remove(0, written);
        } else if (written < 0 && errno == EINTR) {
            continue;
        } else if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            m_ptyWriteNotifier->setEnabled(true);
            return;
        } else {
            qCWarning(lcCat) << "CatPort: OTRSP PTY write failed";
            stopPty();
            return;
        }
    }
    m_ptyWriteNotifier->setEnabled(false);
#endif
}

} // namespace AetherSDR
