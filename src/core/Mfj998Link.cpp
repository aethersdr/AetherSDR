#include "Mfj998Link.h"

#include "Mfj998Connection.h"

#include <QMetaObject>
#include <QThread>

namespace AetherSDR {

Mfj998Link::Mfj998Link(QObject* parent)
    : QObject(parent)
    , m_engine(new Mfj998Connection)  // no parent: it may move to another thread
{
    // Queued: the engine's signals come from its own thread.
    connect(m_engine, &Mfj998Connection::connected, this, [this]() {
        m_open = true;
        emit connected();
    }, Qt::QueuedConnection);
    connect(m_engine, &Mfj998Connection::disconnected, this, [this]() {
        m_open = false;
        emit disconnected();
    }, Qt::QueuedConnection);
    connect(m_engine, &Mfj998Connection::statusChanged, this, [this](const QJsonObject& s) {
        m_snapshot = s;
        m_open = s.value("connected").toBool();
        emit statusChanged(s);
    }, Qt::QueuedConnection);
    connect(m_engine, &Mfj998Connection::connectionFailed, this, &Mfj998Link::connectionFailed, Qt::QueuedConnection);
    connect(m_engine, &Mfj998Connection::refused, this, &Mfj998Link::refused, Qt::QueuedConnection);
    m_snapshot = m_engine->snapshot();
}

Mfj998Link::~Mfj998Link()
{
    shutdown();
}

void Mfj998Link::moveEngineTo(QThread* thread)
{
    if (m_engine && thread && m_engine->thread() != thread) {
        m_engine->moveToThread(thread);
    }
}

void Mfj998Link::shutdown()
{
    if (!m_engine) {
        return;
    }
    Mfj998Connection* engine = m_engine;
    m_engine = nullptr;
    QThread* t = engine->thread();
    if (t && t != QThread::currentThread() && t->isRunning()) {
        // The serial port belongs to that thread: closed and deleted there.
        QMetaObject::invokeMethod(engine, [engine]() { delete engine; }, Qt::BlockingQueuedConnection);
    } else {
        delete engine;  // same thread, or its thread has stopped
    }
    m_open = false;
}

template <typename F>
void Mfj998Link::call(F&& f)
{
    if (m_engine) {
        // Direct when the engine shares this thread (tests), else queued.
        QMetaObject::invokeMethod(m_engine, [e = m_engine, f = std::forward<F>(f)]() { f(e); });
    }
}

QString Mfj998Link::description() const
{
    const QString d = m_snapshot.value("description").toString();
    return d.isEmpty() ? (m_portName.isEmpty() ? QStringLiteral("no serial port set") : m_portName) : d;
}

void Mfj998Link::open(const QString& portName)
{
    m_portName = portName;
    call([portName](Mfj998Connection* e) { e->open(portName); });
}

void Mfj998Link::close()
{
    call([](Mfj998Connection* e) { e->close(); });
}

void Mfj998Link::setTuneAllowed(bool on)
{
    call([on](Mfj998Connection* e) { e->setTuneAllowed(on); });
}

void Mfj998Link::setReadsEnabled(bool on)
{
    call([on](Mfj998Connection* e) { e->setReadsEnabled(on); });
}

void Mfj998Link::setControlAllowed(bool on)
{
    call([on](Mfj998Connection* e) { e->setControlAllowed(on); });
}

void Mfj998Link::setTransmitting(bool on)
{
    call([on](Mfj998Connection* e) { e->setTransmitting(on); });
}

void Mfj998Link::setRadioTune(bool on)
{
    call([on](Mfj998Connection* e) { e->setRadioTune(on); });
}

void Mfj998Link::requestTune()
{
    call([](Mfj998Connection* e) {
        QString why;
        if (!e->requestTune(&why)) {
            e->reportRefusal(QStringLiteral("tune"), why);
        }
    });
}

void Mfj998Link::requestBypass()
{
    call([](Mfj998Connection* e) {
        QString why;
        if (!e->requestBypass(&why)) {
            e->reportRefusal(QStringLiteral("bypass"), why);
        }
    });
}

void Mfj998Link::requestRestore()
{
    call([](Mfj998Connection* e) {
        QString why;
        if (!e->requestRestore(&why)) {
            e->reportRefusal(QStringLiteral("restore"), why);
        }
    });
}

void Mfj998Link::requestControl(Mfj998::Control c, int value)
{
    call([c, value](Mfj998Connection* e) {
        QString why;
        if (!e->requestControl(c, value, &why)) {
            e->reportRefusal(Mfj998Connection::controlLabel(c, value), why);
        }
    });
}

}  // namespace AetherSDR
