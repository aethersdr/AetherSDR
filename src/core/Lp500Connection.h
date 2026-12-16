#pragma once

#include "Lp500Protocol.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>

#include <functional>

class QThread;

namespace AetherSDR {

struct Lp500UsbDevice {
    QString path;
    QString serial;
    QString product;  // "LP-500" as reported over USB
};

// Injection boundary: one opened HID device. The production port does its USB
// I/O on the thread given to Lp500Connection::setIoThread(); signals arrive on
// the owner's thread.
class Lp500HidPort : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    virtual void open(const QString& path) = 0;
    // An Lp500::commandReport(), report ID included.
    virtual void write(const QByteArray& report) = 0;
    virtual void close() = 0;

signals:
    void opened();
    void reportReceived(const QByteArray& report);
    void failed(const QString& error);
    void closed();
};

// Client for a TelePost LP-500 / LP-700 station monitor on USB HID, a
// standalone instrument rather than an IRadioBackend
// (docs/architecture/lp-500-wattmeter-design.md). The meter only answers
// polls, so this class polls it at kPollIntervalMs. Link up with no valid
// report for kStallMs is reported by dataFlowingChanged(), never by dropping
// the link or substituting another meter's reading.
class Lp500Connection : public QObject {
    Q_OBJECT

public:
    static constexpr int kPollIntervalMs = 100;
    static constexpr int kStallMs = 1500;
    // Retries while the meter is absent start at 2 s (a replug is found fast)
    // and double up to 30 s, so a meter left off does not cost a whole-bus HID
    // enumeration every 2 s for the rest of the session. Reset once it opens.
    static constexpr int kRetryIntervalMs = 2000;
    static constexpr int kMaxRetryIntervalMs = 30000;

    using DeviceSource = std::function<QList<Lp500UsbDevice>()>;
    using PortFactory = std::function<Lp500HidPort*(QObject* parent)>;

    explicit Lp500Connection(QObject* parent = nullptr);
    ~Lp500Connection() override;

    // False when the build has no hidapi; the device then cannot be used.
    static bool hidAvailable();
    // Meters on USB now, by VID/PID and TelePost's product string.
    static QList<Lp500UsbDevice> enumerateUsb();

    // The thread the hidapi port does its USB I/O on: MainWindow's shared
    // ExtControllers thread. Set before the first connectDevice(); the port
    // starts no thread of its own.
    void setIoThread(QThread* thread);

    // Test seams. The defaults are enumerateUsb() and the hidapi port.
    void setDeviceSource(DeviceSource source);
    void setPortFactory(PortFactory factory);

    QList<Lp500UsbDevice> devices() const;

    // Connects to the meter with this USB serial number, or to the first one
    // found when serial is empty or no meter has it. Keeps retrying while
    // auto-reconnect is on and no meter is present.
    void connectDevice(const QString& serial = {});
    void disconnect();
    void setAutoReconnect(bool on);

    bool isConnected() const { return m_connected; }
    bool isConnecting() const { return m_wanted && !m_connected; }
    bool isDataFlowing() const { return m_dataFlowing; }
    bool reconnectPending() const { return m_retryTimer.isActive(); }
    // Delay of the pending (or last) retry while the meter is absent.
    int retryIntervalMs() const { return m_retryTimer.interval(); }
    // "LP-500 · USB 0x00000001" while connected or connecting, else empty.
    QString description() const;
    const Lp500::Reading& lastReading() const { return m_reading; }

    // Steps the meter's channel or range. Ignored unless connected.
    void stepChannel();
    void stepRange();

signals:
    void connected();
    void disconnected();
    void connectionFailed(const QString& error);
    void readingUpdated(const AetherSDR::Lp500::Reading& reading);
    void dataFlowingChanged(bool flowing);

private:
    void attempt();
    void onOpened();
    void onReport(const QByteArray& report);
    void onPortFailed(const QString& error);
    void teardownPort();
    void setDataFlowing(bool flowing);
    void scheduleRetry();
    void send(Lp500::Command command);

    DeviceSource m_source;
    PortFactory m_factory;
    QPointer<QThread> m_ioThread;
    QPointer<Lp500HidPort> m_port;
    QTimer m_pollTimer;
    QTimer m_watchdog;
    QTimer m_retryTimer;
    int m_nextRetryMs{kRetryIntervalMs};
    QElapsedTimer m_sinceReading;

    QString m_wantedSerial;
    Lp500UsbDevice m_device;
    Lp500::Reading m_reading;
    bool m_wanted{false};
    bool m_autoReconnect{true};
    bool m_connected{false};
    bool m_dataFlowing{false};
    bool m_failureReported{false};
    int m_rejectedReports{0};
};

}  // namespace AetherSDR
