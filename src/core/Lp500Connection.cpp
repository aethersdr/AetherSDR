#include "Lp500Connection.h"

#include "LogManager.h"

#include <QSignalBlocker>
#include <QThread>

#include <algorithm>
#include <array>
#include <utility>

#ifdef HAVE_HIDAPI
#include "HidDiscovery.h"
#endif

namespace AetherSDR {

#ifdef HAVE_HIDAPI
namespace {

// Lives on the shared I/O thread: every hidapi call on the handle is made there.
class Lp500HidWorker final : public QObject {
    Q_OBJECT
public:
    void open(const QString& path)
    {
        if (HidDiscovery::init() != 0) {
            fail(QStringLiteral("HID initialization failed"));
            return;
        }
        std::wstring openError;
        m_handle = HidDiscovery::openPath(path.toUtf8().constData(), &openError);
        if (!m_handle) {
            // Windows grants the meter to one program at a time.
            fail(QStringLiteral("Cannot open the meter; close any other program using it, "
                                "such as LP 500 VM (%1)").arg(QString::fromStdWString(openError)));
            return;
        }
        if (hid_set_nonblocking(m_handle, 1) != 0) {
            fail(QStringLiteral("Cannot enable nonblocking HID reads"));
            return;
        }
        m_readTimer = new QTimer(this);
        m_readTimer->setInterval(10);
        connect(m_readTimer, &QTimer::timeout, this, &Lp500HidWorker::read);
        m_readTimer->start();
        emit opened();
    }

    void write(const QByteArray& report)
    {
        if (!m_handle) {
            return;
        }
        const int n = hid_write(m_handle, reinterpret_cast<const unsigned char*>(report.constData()),
                                static_cast<size_t>(report.size()));
        if (n < 0) {
            fail(QStringLiteral("HID write failed: %1").arg(error()));
        }
    }

    void close()
    {
        if (m_closed) {
            return;
        }
        m_closed = true;
        if (m_readTimer) {
            m_readTimer->stop();
        }
        if (m_handle) {
            hid_close(m_handle);
            m_handle = nullptr;
        }
        emit closed();
    }

signals:
    void opened();
    void reportReceived(const QByteArray& report);
    void failed(const QString& error);
    void closed();

private:
    QString error() const
    {
        const wchar_t* message = hid_error(m_handle);
        return message ? QString::fromWCharArray(message) : QStringLiteral("HID I/O error");
    }

    void read()
    {
        if (!m_handle) {
            return;
        }
        // One report per poll; a few spare reads drain any backlog.
        std::array<unsigned char, Lp500::kReportSize + 1> buffer{};
        for (int i = 0; i < 4; ++i) {
            const int n = hid_read(m_handle, buffer.data(), buffer.size());
            if (n == 0) {
                return;
            }
            if (n < 0) {
                fail(QStringLiteral("HID read failed: %1").arg(error()));
                return;
            }
            emit reportReceived(QByteArray(reinterpret_cast<const char*>(buffer.data()), n));
        }
    }

    void fail(const QString& message)
    {
        if (m_failed) {
            return;
        }
        m_failed = true;
        emit failed(message);
        close();
    }

    hid_device* m_handle{nullptr};
    QTimer* m_readTimer{nullptr};
    bool m_closed{false};
    bool m_failed{false};
};

// Runs its worker on the shared I/O thread it is given (MainWindow's
// ExtControllers thread, with the other HID controllers): the port starts no
// thread of its own. Every hidapi call on the handle is made on that thread.
class HidapiLp500Port final : public Lp500HidPort {
    Q_OBJECT
public:
    HidapiLp500Port(QThread* ioThread, QObject* parent)
        : Lp500HidPort(parent)
        , m_ioThread(ioThread)
    {
    }

    ~HidapiLp500Port() override { close(); }

    void open(const QString& path) override
    {
        if (m_started) {
            return;
        }
        m_started = true;
        if (!m_ioThread || m_ioThread->isFinished()) {
            m_closing = true;
            emit failed(QStringLiteral("The USB I/O thread is not running"));
            return;
        }
        auto* worker = new Lp500HidWorker;
        worker->moveToThread(m_ioThread);
        m_worker = worker;
        connect(worker, &Lp500HidWorker::opened, this, &Lp500HidPort::opened);
        connect(worker, &Lp500HidWorker::reportReceived, this, &Lp500HidPort::reportReceived);
        connect(worker, &Lp500HidWorker::failed, this, [this](const QString& error) {
            m_closing = true;
            emit failed(error);
        });
        connect(worker, &Lp500HidWorker::closed, this, [this] {
            m_closing = true;
            emit closed();
        });
        // Delivered once the thread's event loop runs, so a saved meter can be
        // opened before the thread has started.
        QMetaObject::invokeMethod(worker, [worker, path] { worker->open(path); },
                                  Qt::QueuedConnection);
    }

    void write(const QByteArray& report) override
    {
        if (m_worker && !m_closing) {
            Lp500HidWorker* worker = m_worker;
            QMetaObject::invokeMethod(worker, [worker, report] { worker->write(report); },
                                      Qt::QueuedConnection);
        }
    }

    // Closes the handle and deletes the worker on the I/O thread, behind any
    // write already queued. The shared thread keeps running.
    void close() override
    {
        Lp500HidWorker* worker = std::exchange(m_worker, nullptr);
        if (!worker) {
            return;
        }
        m_closing = true;
        if (m_ioThread && !m_ioThread->isFinished()) {
            QMetaObject::invokeMethod(worker, [worker] {
                worker->close();
                worker->deleteLater();
            }, Qt::QueuedConnection);
            return;
        }
        // The thread has stopped, so nothing else can touch the worker.
        QObject::disconnect(worker, nullptr, this, nullptr);
        worker->close();
        delete worker;
    }

private:
    QPointer<QThread> m_ioThread;
    Lp500HidWorker* m_worker{nullptr};
    bool m_started{false};
    bool m_closing{false};
};

}  // namespace
#endif

bool Lp500Connection::hidAvailable()
{
#ifdef HAVE_HIDAPI
    return true;
#else
    return false;
#endif
}

QList<Lp500UsbDevice> Lp500Connection::enumerateUsb()
{
    QList<Lp500UsbDevice> devices;
#ifdef HAVE_HIDAPI
    if (HidDiscovery::init() != 0) {
        return devices;
    }
    hid_device_info* list = HidDiscovery::enumerate(Lp500::kVendorId, Lp500::kProductId);
    for (const hid_device_info* d = list; d; d = d->next) {
        const QString manufacturer = d->manufacturer_string
            ? QString::fromWCharArray(d->manufacturer_string) : QString();
        const QString product = d->product_string ? QString::fromWCharArray(d->product_string) : QString();
        if (!Lp500::isTelePostMeter(manufacturer, product)) {
            continue;
        }
        devices.append({QString::fromUtf8(d->path),
                        d->serial_number ? QString::fromWCharArray(d->serial_number) : QString(),
                        product.isEmpty() ? QStringLiteral("LP-500") : product});
    }
    hid_free_enumeration(list);
#endif
    return devices;
}

Lp500Connection::Lp500Connection(QObject* parent)
    : QObject(parent)
    , m_source(&Lp500Connection::enumerateUsb)
{
#ifdef HAVE_HIDAPI
    m_factory = [this](QObject* owner) -> Lp500HidPort* {
        return new HidapiLp500Port(m_ioThread, owner);
    };
#endif
    m_pollTimer.setInterval(kPollIntervalMs);
    connect(&m_pollTimer, &QTimer::timeout, this, [this] { send(Lp500::Command::Poll); });
    m_watchdog.setInterval(kStallMs / 3);
    connect(&m_watchdog, &QTimer::timeout, this, [this] {
        if (m_dataFlowing && m_sinceReading.isValid() && m_sinceReading.elapsed() >= kStallMs) {
            setDataFlowing(false);
        }
    });
    m_retryTimer.setSingleShot(true);
    m_retryTimer.setInterval(kRetryIntervalMs);
    connect(&m_retryTimer, &QTimer::timeout, this, &Lp500Connection::attempt);
}

Lp500Connection::~Lp500Connection()
{
    // Owners may already be half destroyed; nothing is reported from here.
    const QSignalBlocker blocked(this);
    m_wanted = false;
    teardownPort();
}

void Lp500Connection::setDeviceSource(DeviceSource source)
{
    m_source = std::move(source);
}

void Lp500Connection::setIoThread(QThread* thread)
{
    m_ioThread = thread;
}

void Lp500Connection::setPortFactory(PortFactory factory)
{
    m_factory = std::move(factory);
}

QList<Lp500UsbDevice> Lp500Connection::devices() const
{
    return m_source ? m_source() : QList<Lp500UsbDevice>{};
}

void Lp500Connection::connectDevice(const QString& serial)
{
    if (m_wanted && (m_connected || m_port) && serial == m_wantedSerial) {
        return;
    }
    disconnect();
    m_wanted = true;
    m_wantedSerial = serial;
    m_failureReported = false;
    m_nextRetryMs = kRetryIntervalMs;
    attempt();
}

void Lp500Connection::disconnect()
{
    m_wanted = false;
    m_retryTimer.stop();
    const bool wasConnected = m_connected;
    teardownPort();
    m_device = {};
    if (wasConnected) {
        emit disconnected();
    }
}

void Lp500Connection::setAutoReconnect(bool on)
{
    m_autoReconnect = on;
    if (!on) {
        m_retryTimer.stop();
        // A wait for an absent meter ends here, as scheduleRetry() would end it.
        if (m_wanted && !m_connected && !m_port) {
            m_wanted = false;
            m_device = {};
        }
    } else if (m_wanted && !m_connected && !m_port) {
        scheduleRetry();
    }
}

QString Lp500Connection::description() const
{
    if (!m_wanted || m_device.path.isEmpty()) {
        return {};
    }
    return m_device.serial.isEmpty()
        ? QStringLiteral("%1 · USB").arg(m_device.product)
        : QStringLiteral("%1 · USB %2").arg(m_device.product, m_device.serial);
}

void Lp500Connection::stepChannel()
{
    send(Lp500::Command::NextChannel);
}

void Lp500Connection::stepRange()
{
    send(Lp500::Command::NextRange);
}

void Lp500Connection::attempt()
{
    if (!m_wanted || m_connected || m_port) {
        return;
    }
    if (!m_factory) {
        emit connectionFailed(tr("This build has no USB HID support"));
        m_wanted = false;
        return;
    }
    const QList<Lp500UsbDevice> found = devices();
    const Lp500UsbDevice* pick = nullptr;
    for (const Lp500UsbDevice& d : found) {
        if (!m_wantedSerial.isEmpty() && d.serial == m_wantedSerial) {
            pick = &d;
            break;
        }
    }
    if (!pick && !found.isEmpty()) {
        pick = &found.first();
    }
    if (!pick) {
        if (!m_failureReported) {
            m_failureReported = true;
            emit connectionFailed(tr("No LP-500 or LP-700 found on USB"));
        }
        scheduleRetry();
        return;
    }
    m_device = *pick;
    Lp500HidPort* port = m_factory(this);
    m_port = port;
    connect(port, &Lp500HidPort::opened, this, &Lp500Connection::onOpened);
    connect(port, &Lp500HidPort::reportReceived, this, &Lp500Connection::onReport);
    connect(port, &Lp500HidPort::failed, this, &Lp500Connection::onPortFailed);
    qCInfo(lcDevices) << "Lp500Connection: opening" << m_device.product << m_device.serial;
    port->open(m_device.path);
}

void Lp500Connection::onOpened()
{
    if (!m_port || m_connected) {
        return;
    }
    m_connected = true;
    m_failureReported = false;
    m_nextRetryMs = kRetryIntervalMs;
    m_rejectedReports = 0;
    m_sinceReading.invalidate();
    m_pollTimer.start();
    m_watchdog.start();
    send(Lp500::Command::Poll);
    qCInfo(lcDevices) << "Lp500Connection: connected to" << description();
    emit connected();
}

void Lp500Connection::onReport(const QByteArray& report)
{
    if (!m_connected) {
        return;
    }
    qCDebug(lcDevices).noquote() << "Lp500Connection: report" << report.toHex();
    const std::optional<Lp500::Reading> reading = Lp500::decode(report);
    if (!reading) {
        // Logged once per connection; a steady stream of them reads as NO DATA.
        if (m_rejectedReports++ == 0) {
            qCWarning(lcDevices) << "Lp500Connection: rejected a report of" << report.size()
                                 << "bytes:" << report.left(40).toHex();
        }
        return;
    }
    m_reading = *reading;
    m_sinceReading.start();
    setDataFlowing(true);
    emit readingUpdated(m_reading);
}

void Lp500Connection::onPortFailed(const QString& error)
{
    qCWarning(lcDevices) << "Lp500Connection:" << error;
    const bool wasConnected = m_connected;
    teardownPort();
    if (wasConnected) {
        emit disconnected();
    }
    if (!m_failureReported) {
        m_failureReported = true;
        emit connectionFailed(error);
    }
    scheduleRetry();
}

void Lp500Connection::teardownPort()
{
    m_pollTimer.stop();
    m_watchdog.stop();
    m_connected = false;
    setDataFlowing(false);
    m_reading = {};
    if (Lp500HidPort* port = m_port) {
        m_port = nullptr;
        QObject::disconnect(port, nullptr, this, nullptr);
        port->close();
        port->deleteLater();
    }
}

void Lp500Connection::setDataFlowing(bool flowing)
{
    if (m_dataFlowing == flowing) {
        return;
    }
    m_dataFlowing = flowing;
    emit dataFlowingChanged(flowing);
}

// Without auto-reconnect a failed attempt ends the attempt, so the link does
// not read as connecting forever.
void Lp500Connection::scheduleRetry()
{
    if (!m_wanted) {
        return;
    }
    if (m_autoReconnect) {
        m_retryTimer.start(m_nextRetryMs);
        m_nextRetryMs = std::min(m_nextRetryMs * 2, kMaxRetryIntervalMs);
    } else {
        m_wanted = false;
        m_device = {};
    }
}

void Lp500Connection::send(Lp500::Command command)
{
    if (m_connected && m_port) {
        m_port->write(Lp500::commandReport(command));
    }
}

}  // namespace AetherSDR

#ifdef HAVE_HIDAPI
#include "Lp500Connection.moc"
#endif
